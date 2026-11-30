#include "files/xdnd.h"

#include "core/log.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(PH_HAVE_X11)

#include <SDL_syswm.h>
#include <X11/Xatom.h>
#include <X11/Xlib.h>
#include <X11/Xutil.h>

static Display *display;
static Window source;
static Window target;
static Atom atom_aware, atom_enter, atom_position, atom_status, atom_leave, atom_drop;
static Atom atom_finished, atom_selection, atom_action, atom_uri, atom_types, atom_targets;
static char uri[1 << 17];
static unsigned long x_time;
static bool active;
static bool settling;
static bool accepted;
static int xdnd_error_flag;
static Atom atom_utf8, atom_wm_name;
static SDL_Window *skip_sdl;
static Window skip_xid;

static int xdnd_error(Display *d, XErrorEvent *event)
{
    (void)d;
    (void)event;
    xdnd_error_flag = 1;
    return 0;
}

static void send_client(Window window, Atom type, long a, long b, long c, long d, long e)
{
    XEvent ev;
    XErrorHandler old;

    if (!display || !window)
        return;
    memset(&ev, 0, sizeof ev);
    ev.xclient.type = ClientMessage;
    ev.xclient.display = display;
    ev.xclient.window = window;
    ev.xclient.message_type = type;
    ev.xclient.format = 32;
    ev.xclient.data.l[0] = a;
    ev.xclient.data.l[1] = b;
    ev.xclient.data.l[2] = c;
    ev.xclient.data.l[3] = d;
    ev.xclient.data.l[4] = e;
    xdnd_error_flag = 0;
    old = XSetErrorHandler(xdnd_error);
    XSendEvent(display, window, False, NoEventMask, &ev);
    XFlush(display);
    XSetErrorHandler(old);
}

/* path may hold several files, one per line; text/uri-list carries each on its own
 * CRLF-ended line, so a whole batch from the phone drops in one go. */
static void set_uri(const char *path)
{
    size_t i, o = 0;
    const char *prefix = "file://";
    bool line_start = true;

    if (!path)
        return;
    for (i = 0; path[i] && o + 16 < sizeof uri; i++) {
        unsigned char c = (unsigned char)path[i];

        if (c == '\n') {
            if (!line_start) {
                uri[o++] = '\r';
                uri[o++] = '\n';
            }
            line_start = true;
            continue;
        }
        if (line_start) {
            for (size_t k = 0; prefix[k]; k++)
                uri[o++] = prefix[k];
            line_start = false;
        }
        if ((c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')
            || c == '/' || c == '.' || c == '_' || c == '-') {
            uri[o++] = (char)c;
        } else {
            snprintf(uri + o, sizeof uri - o, "%%%02X", c);
            o += 3;
        }
    }
    if (!line_start && o + 2 < sizeof uri) {
        uri[o++] = '\r';
        uri[o++] = '\n';
    }
    uri[o] = 0;
}

static Window ignored(void)
{
    SDL_SysWMinfo info;

    if (skip_xid || !skip_sdl || !display)
        return skip_xid;
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(skip_sdl, &info) && info.subsystem == SDL_SYSWM_X11)
        skip_xid = info.info.x11.window;
    return skip_xid;
}

static void copy_title(const char *text, int len, char *buf, size_t n)
{
    size_t o = 0;
    int i;

    buf[0] = 0;
    if (!text || n < 2)
        return;
    if (len < 0)
        len = (int)strlen(text);
    for (i = 0; i < len && o + 1 < n && o < 72; i++) {
        unsigned char c = (unsigned char)text[i];

        if (c == '\n' || c == '\r' || c == '\t')
            c = ' ';
        if (c < 32 || c > 126)
            continue;
        if (c == ' ' && (o == 0 || buf[o - 1] == ' '))
            continue;
        buf[o++] = (char)c;
    }
    while (o > 0 && buf[o - 1] == ' ')
        o--;
    buf[o] = 0;
}

static bool read_title(Window w, char *buf, size_t n)
{
    Atom type = None;
    int format = 0;
    unsigned long count = 0, left = 0;
    unsigned char *data = NULL;
    XErrorHandler old;
    bool ok = false;

    buf[0] = 0;
    if (!display || !w || !atom_utf8 || !atom_wm_name)
        return false;
    xdnd_error_flag = 0;
    old = XSetErrorHandler(xdnd_error);
    if (XGetWindowProperty(display, w, atom_wm_name, 0, 128, False, atom_utf8, &type, &format,
                           &count, &left, &data)
            == Success
        && !xdnd_error_flag && data && type == atom_utf8 && format == 8 && count > 0) {
        copy_title((const char *)data, (int)count, buf, n);
        ok = buf[0] != 0;
    }
    if (data)
        XFree(data);
    if (!ok) {
        XTextProperty prop;
        char **list = NULL;
        int nlist = 0;

        memset(&prop, 0, sizeof prop);
        xdnd_error_flag = 0;
        if (XGetWMName(display, w, &prop) && !xdnd_error_flag && prop.value) {
            if (XmbTextPropertyToTextList(display, &prop, &list, &nlist) == Success && nlist > 0
                && list && list[0]) {
                copy_title(list[0], -1, buf, n);
                ok = buf[0] != 0;
            }
            if (list)
                XFreeStringList(list);
            XFree(prop.value);
        }
    }
    XSetErrorHandler(old);
    return ok;
}

static bool ensure_display(SDL_Window *window)
{
    SDL_SysWMinfo info;

    if ((!display || !source) && window) {
        SDL_VERSION(&info.version);
        if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_X11)
            return false;
        display = info.info.x11.display;
        source = info.info.x11.window;
    }
    if (!display || !source)
        return false;
    if (!atom_aware)
        atom_aware = XInternAtom(display, "XdndAware", False);
    if (!atom_utf8)
        atom_utf8 = XInternAtom(display, "UTF8_STRING", False);
    if (!atom_wm_name)
        atom_wm_name = XInternAtom(display, "_NET_WM_NAME", False);
    return atom_aware != None;
}

static Window find_aware(int root_x, int root_y)
{
    Window root = DefaultRootWindow(display);
    Window found = 0;
    Window win = root;
    Window skip = ignored();
    int guard;
    bool lowered = false;

    for (guard = 0; guard < 32; guard++) {
        Window child = 0;
        int wx, wy;
        XErrorHandler old = XSetErrorHandler(xdnd_error);

        xdnd_error_flag = 0;
        if (!XTranslateCoordinates(display, root, win, root_x, root_y, &wx, &wy, &child)
            || xdnd_error_flag) {
            XSetErrorHandler(old);
            break;
        }
        XSetErrorHandler(old);
        if (!child || child == win)
            break;
        if (skip && child == skip) {
            if (lowered)
                break;
            /* The photo follows the cursor. Look through it once, then put it back. */
            XLowerWindow(display, skip);
            XFlush(display);
            lowered = true;
            continue;
        }
        win = child;
    }
    if (lowered) {
        XRaiseWindow(display, skip);
        XFlush(display);
    }
    for (guard = 0; win && win != root && guard < 32; guard++) {
        Atom type = None;
        int format = 0;
        unsigned long count = 0, left = 0;
        unsigned char *data = NULL;
        Window parent = 0, *kids = NULL;
        unsigned int nkids = 0;
        XErrorHandler old = XSetErrorHandler(xdnd_error);

        xdnd_error_flag = 0;
        if (XGetWindowProperty(display, win, atom_aware, 0, 1, False, AnyPropertyType, &type,
                               &format, &count, &left, &data) == Success
            && data && type != None)
            found = win;
        if (data)
            XFree(data);
        if (found) {
            XSetErrorHandler(old);
            break;
        }
        if (!XQueryTree(display, win, &root, &parent, &kids, &nkids) || xdnd_error_flag)
            parent = 0;
        if (kids)
            XFree(kids);
        XSetErrorHandler(old);
        win = parent;
    }
    if (found == source)
        return 0;
    return found;
}

static void answer_selection(const XSelectionRequestEvent *req)
{
    XEvent reply;
    Atom utf8 = XInternAtom(display, "UTF8_STRING", False);

    memset(&reply, 0, sizeof reply);
    reply.xselection.type = SelectionNotify;
    reply.xselection.display = display;
    reply.xselection.requestor = req->requestor;
    reply.xselection.selection = req->selection;
    reply.xselection.target = req->target;
    reply.xselection.property = None;
    reply.xselection.time = req->time;
    if (req->property != None && (req->target == atom_targets || req->target == atom_uri
                                  || req->target == utf8 || req->target == XA_STRING)) {
        if (req->target == atom_targets) {
            Atom list[3] = {atom_targets, atom_uri, utf8};
            XChangeProperty(display, req->requestor, req->property, XA_ATOM, 32, PropModeReplace,
                            (unsigned char *)list, 3);
        } else {
            XChangeProperty(display, req->requestor, req->property,
                            req->target == atom_uri ? atom_uri : utf8, 8, PropModeReplace,
                            (unsigned char *)uri, (int)strlen(uri));
        }
        reply.xselection.property = req->property;
    }
    XSendEvent(display, req->requestor, False, 0, &reply);
    XFlush(display);
}

bool ph_xdnd_begin(SDL_Window *window, const char *path)
{
    SDL_SysWMinfo info;

    if (!window || !path || !path[0])
        return false;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_X11)
        return false;
    display = info.info.x11.display;
    source = info.info.x11.window;
    if (!display || !source)
        return false;
    atom_aware = XInternAtom(display, "XdndAware", False);
    atom_enter = XInternAtom(display, "XdndEnter", False);
    atom_position = XInternAtom(display, "XdndPosition", False);
    atom_status = XInternAtom(display, "XdndStatus", False);
    atom_leave = XInternAtom(display, "XdndLeave", False);
    atom_drop = XInternAtom(display, "XdndDrop", False);
    atom_finished = XInternAtom(display, "XdndFinished", False);
    atom_selection = XInternAtom(display, "XdndSelection", False);
    atom_action = XInternAtom(display, "XdndActionCopy", False);
    atom_uri = XInternAtom(display, "text/uri-list", False);
    atom_types = XInternAtom(display, "XdndTypeList", False);
    atom_targets = XInternAtom(display, "TARGETS", False);
    atom_utf8 = XInternAtom(display, "UTF8_STRING", False);
    atom_wm_name = XInternAtom(display, "_NET_WM_NAME", False);
    set_uri(path);
    XChangeProperty(display, source, atom_types, XA_ATOM, 32, PropModeReplace,
                    (unsigned char *)&atom_uri, 1);
    XSetSelectionOwner(display, atom_selection, source, CurrentTime);
    XFlush(display);
    target = 0;
    accepted = false;
    settling = false;
    active = true;
    SDL_EventState(SDL_SYSWMEVENT, SDL_ENABLE);
    return true;
}

void ph_xdnd_set_path(const char *path)
{
    if (active && path)
        set_uri(path);
}

void ph_xdnd_motion(int root_x, int root_y)
{
    Window next;
    long packed;

    if (!active || settling || !display)
        return;
    next = find_aware(root_x, root_y);
    if (next != target) {
        if (target)
            send_client(target, atom_leave, (long)source, 0, 0, 0, 0);
        target = next;
        accepted = false;
        if (target)
            send_client(target, atom_enter, (long)source, (long)5 << 24, (long)atom_uri, 0, 0);
    }
    if (!target)
        return;
    packed = ((long)(root_x & 0xffff) << 16) | (long)(root_y & 0xffff);
    send_client(target, atom_position, (long)source, 0, packed, (long)x_time, (long)atom_action);
}

ph_drop_result ph_xdnd_drop(int root_x, int root_y, char *folder, size_t capacity)
{
    (void)root_x;
    (void)root_y;
    (void)folder;
    (void)capacity;
    bool placed = false;

    if (!active)
        return PH_DROP_UNACCEPTED;
    if (target && accepted) {
        send_client(target, atom_drop, (long)source, 0, (long)x_time, 0, 0);
        placed = true;
    } else if (target) {
        send_client(target, atom_leave, (long)source, 0, 0, 0, 0);
    }
    settling = true;
    if (!placed) {
        XSetSelectionOwner(display, atom_selection, None, CurrentTime);
        active = false;
        settling = false;
        target = 0;
    }
    return placed ? PH_DROP_ACCEPTED : PH_DROP_UNACCEPTED;
}

void ph_xdnd_cancel(void)
{
    if (!active)
        return;
    if (target)
        send_client(target, atom_leave, (long)source, 0, 0, 0, 0);
    if (display)
        XSetSelectionOwner(display, atom_selection, None, CurrentTime);
    active = false;
    settling = false;
    target = 0;
    accepted = false;
}

bool ph_xdnd_busy(void)
{
    return active;
}

bool ph_xdnd_place(SDL_Window *window, int root_x, int root_y, char *buf, size_t n)
{
    Window hit;

    if (!buf || n < 16)
        return false;
    buf[0] = 0;
    if (!ensure_display(window))
        return false;
    hit = active ? target : find_aware(root_x, root_y);
    if (!hit)
        return false;
    if (!read_title(hit, buf, n) || !buf[0])
        snprintf(buf, n, "Desktop");
    return true;
}

void ph_xdnd_skip(SDL_Window *window)
{
    skip_sdl = window;
    skip_xid = 0;
}

void ph_xdnd_syswm(const void *msg_ptr)
{
    const SDL_SysWMmsg *msg = msg_ptr;
    const XEvent *ev;

    if (!msg || msg->subsystem != SDL_SYSWM_X11)
        return;
    ev = &msg->msg.x11.event;
    if (ev->type == MotionNotify)
        x_time = ev->xmotion.time;
    else if (ev->type == ButtonPress || ev->type == ButtonRelease)
        x_time = ev->xbutton.time;
    if (!active)
        return;
    if (ev->type == SelectionRequest && ev->xselectionrequest.selection == atom_selection) {
        answer_selection(&ev->xselectionrequest);
        return;
    }
    if (ev->type != ClientMessage || ev->xclient.format != 32)
        return;
    if (ev->xclient.message_type == atom_status) {
        accepted = (ev->xclient.data.l[1] & 1) != 0;
        return;
    }
    if (ev->xclient.message_type == atom_finished) {
        XSetSelectionOwner(display, atom_selection, None, CurrentTime);
        active = false;
        settling = false;
        target = 0;
    }
}

#elif defined(_WIN32)

/* Windows: a real shell drag, so the original can be dropped into any app
 * that takes files (File Explorer, a terminal, a browser, chat apps). It
 * starts once the file is here and the pointer has left Porthole with the
 * button still held; Windows then runs the drag until the button goes up. */
#include <windows.h>
#include <ole2.h>
#include <exdisp.h>
#include <shlobj.h>
#include <shobjidl.h>
#include <wchar.h>
#include <SDL_syswm.h>

#include "files/places.h"

static const GUID ph_bhid_data_object = {0xb8c0bd9f, 0xed24, 0x455c, {0x83, 0xe6, 0xd5, 0x39, 0x0c, 0x4f, 0xe8, 0xc4}};
static const IID ph_iid_data_object = {0x0000010e, 0x0000, 0x0000, {0xc0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

static char drag_paths[1 << 15];
static bool pending, ran, dropped;
static bool cancelled, released;
static POINT release_point;
static char release_folder[1024];
static HWND owner, skip_window;
static uint32_t *card;
static int card_w, card_h;

static const CLSID ph_clsid_drag_helper = {0x4657278a, 0x411b, 0x11d2, {0x83, 0x9a, 0x00, 0xc0, 0x4f, 0xd9, 0x18, 0xd0}};
static const IID ph_iid_drag_source_helper = {0xde5bf786, 0x477a, 0x11d2, {0x83, 0x9d, 0x00, 0xc0, 0x4f, 0xd9, 0x18, 0xd0}};

void ph_xdnd_set_image(const uint32_t *pixels, int w, int h)
{
    free(card);
    card = NULL;
    card_w = card_h = 0;
    if (!pixels || w < 1 || h < 1 || w > 2000 || h > 2000)
        return;
    card = malloc((size_t)w * (size_t)h * 4);
    if (!card)
        return;
    memcpy(card, pixels, (size_t)w * (size_t)h * 4);
    card_w = w;
    card_h = h;
}

/* Porthole's card as the picture under the pointer, with the pointer at its
 * bottom middle so Windows' "+ Copy to …" sits just below it. */
static void use_card(IDataObject *data)
{
    if (!card)
        return;
    BITMAPINFO info = {.bmiHeader = {.biSize = sizeof(BITMAPINFOHEADER), .biWidth = card_w,
                                     .biHeight = -card_h, .biPlanes = 1, .biBitCount = 32,
                                     .biCompression = BI_RGB}};
    void *bits = NULL;
    HBITMAP bitmap = CreateDIBSection(NULL, &info, DIB_RGB_COLORS, &bits, NULL, 0);
    if (!bitmap || !bits)
        return;
    uint32_t *out = bits;
    for (size_t i = 0; i < (size_t)card_w * (size_t)card_h; i++)
        out[i] = card[i] | 0xff000000u; /* opaque */
    IDragSourceHelper *helper = NULL;
    SHDRAGIMAGE image = {.sizeDragImage = {card_w, card_h}, .ptOffset = {card_w / 2, card_h - 2},
                         .hbmpDragImage = bitmap, .crColorKey = CLR_NONE};
    if (FAILED(CoCreateInstance(&ph_clsid_drag_helper, NULL, CLSCTX_INPROC_SERVER, &ph_iid_drag_source_helper,
                                (void **)&helper)) || !helper ||
        FAILED(helper->lpVtbl->InitializeFromBitmap(helper, &image, data)))
        DeleteObject(bitmap); /* Windows keeps it only when it took it */
    if (helper)
        helper->lpVtbl->Release(helper);
    /* "+ Copy" where the app under the pointer says nothing itself; File
     * Explorer and the Desktop put their own "+ Copy to …" in its place. */
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPDESCRIPTION));
    if (!memory)
        return;
    DROPDESCRIPTION *text = GlobalLock(memory);
    text->type = DROPIMAGE_COPY;
    wcscpy(text->szMessage, L"Copy");
    GlobalUnlock(memory);
    FORMATETC format = {(CLIPFORMAT)RegisterClipboardFormatW(L"DropDescription"), NULL, DVASPECT_CONTENT, -1,
                        TYMED_HGLOBAL};
    STGMEDIUM medium = {.tymed = TYMED_HGLOBAL};
    medium.hGlobal = memory;
    if (FAILED(data->lpVtbl->SetData(data, &format, &medium, TRUE)))
        GlobalFree(memory);
}

static HWND window_handle(SDL_Window *window)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!window || !SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_WINDOWS)
        return NULL;
    return info.info.win.window;
}

/* UTF-8 to UTF-16, with every / turned into \ (the shell refuses a path
 * that mixes them, and Porthole's own paths do). */
static bool wide(const char *utf8, wchar_t *out, int cap)
{
    if (MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, utf8, -1, out, cap) <= 0)
        return false;
    for (wchar_t *c = out; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    return true;
}

/* The files (one per line) as CF_HDROP: a DROPFILES header, each path in
 * UTF-16, and an extra 0 at the end. NULL when it can't be made. */
static HGLOBAL file_list(const char *paths)
{
    static wchar_t list[1 << 15];
    char copy[1 << 15];
    size_t chars = 0;
    snprintf(copy, sizeof copy, "%s", paths);
    for (char *line = copy, *next; line && *line; line = next) {
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        if (!wide(line, list + chars, (int)(sizeof list / sizeof list[0] - chars - 1)))
            return NULL;
        chars += wcslen(list + chars) + 1;
    }
    if (!chars)
        return NULL;
    list[chars++] = 0;
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DROPFILES) + chars * sizeof(wchar_t));
    if (!memory)
        return NULL;
    DROPFILES *drop = GlobalLock(memory);
    drop->pFiles = sizeof(DROPFILES);
    drop->fWide = TRUE;
    memcpy((char *)drop + sizeof(DROPFILES), list, chars * sizeof(wchar_t));
    GlobalUnlock(memory);
    return memory;
}

/* The files, one per line, as the shell's own data object (what File
 * Explorer itself offers when a file is dragged). */
static IDataObject *shell_data(void)
{
    PIDLIST_ABSOLUTE items[64];
    UINT count = 0;
    char copy[sizeof drag_paths];
    snprintf(copy, sizeof copy, "%s", drag_paths);
    for (char *line = copy, *next; line && *line && count < 64; line = next) {
        next = strchr(line, '\n');
        if (next)
            *next++ = 0;
        wchar_t path[MAX_PATH * 4];
        if (wide(line, path, (int)(sizeof path / sizeof path[0])) &&
            SUCCEEDED(SHParseDisplayName(path, NULL, &items[count], 0, NULL)))
            count++;
    }
    IDataObject *data = NULL;
    IShellItemArray *array = NULL;
    if (count && SUCCEEDED(SHCreateShellItemArrayFromIDLists(count, (PCIDLIST_ABSOLUTE_ARRAY)items, &array))) {
        if (FAILED(array->lpVtbl->BindToHandler(array, NULL, &ph_bhid_data_object, &ph_iid_data_object,
                                                (void **)&data)))
            data = NULL;
        array->lpVtbl->Release(array);
    }
    for (UINT i = 0; i < count; i++)
        CoTaskMemFree(items[i]);
    if (data)
        return data;
    /* The shell couldn't describe them: a plain file list, which is what
     * apps take from a drop of files anyway. */
    if (FAILED(SHCreateDataObject(NULL, 0, NULL, NULL, &ph_iid_data_object, (void **)&data)) || !data)
        return NULL;
    HGLOBAL list = file_list(drag_paths);
    FORMATETC format = {CF_HDROP, NULL, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
    STGMEDIUM medium = {.tymed = TYMED_HGLOBAL};
    medium.hGlobal = list;
    if (!list || FAILED(data->lpVtbl->SetData(data, &format, &medium, TRUE))) {
        if (list)
            GlobalFree(list);
        data->lpVtbl->Release(data);
        return NULL;
    }
    return data;
}

static bool over_porthole(int x, int y)
{
    POINT point = {x, y};
    HWND under = WindowFromPoint(point);
    HWND root = under ? GetAncestor(under, GA_ROOT) : NULL;
    return root && (root == owner || root == skip_window);
}

static bool desktop_window(HWND root)
{
    wchar_t kind[64] = L"";
    GetClassNameW(root, kind, (int)SDL_arraysize(kind));
    return !wcscmp(kind, L"Progman") || !wcscmp(kind, L"WorkerW");
}

static bool view_folder(IShellView *view, HWND hit, char *folder, size_t capacity)
{
    HWND pane = NULL;
    if (FAILED(view->lpVtbl->GetWindow(view, &pane)) || !pane || !IsWindowVisible(pane) ||
        (pane != hit && !IsChild(pane, hit)))
        return false;

    IFolderView *files = NULL;
    if (FAILED(view->lpVtbl->QueryInterface(view, &IID_IFolderView, (void **)&files)))
        return false;
    IPersistFolder2 *location = NULL;
    HRESULT hr = files->lpVtbl->GetFolder(files, &IID_IPersistFolder2, (void **)&location);
    files->lpVtbl->Release(files);
    if (FAILED(hr))
        return false;

    PIDLIST_ABSOLUTE id = NULL;
    hr = location->lpVtbl->GetCurFolder(location, &id);
    location->lpVtbl->Release(location);
    if (FAILED(hr))
        return false;
    wchar_t *path = NULL;
    hr = SHGetNameFromIDList(id, SIGDN_FILESYSPATH, &path);
    CoTaskMemFree(id);
    if (FAILED(hr) || !path)
        return false;
    DWORD attributes = GetFileAttributesW(path);
    bool found = attributes != INVALID_FILE_ATTRIBUTES && (attributes & FILE_ATTRIBUTE_DIRECTORY) &&
                 WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, path, -1, folder,
                                     (int)capacity, NULL, NULL) > 0;
    CoTaskMemFree(path);
    return found;
}

static bool explorer_folder(IDispatch *entry, HWND root, HWND hit, char *folder, size_t capacity)
{
    IWebBrowserApp *window = NULL;
    if (FAILED(entry->lpVtbl->QueryInterface(entry, &IID_IWebBrowserApp, (void **)&window)))
        return false;
    SHANDLE_PTR handle = 0;
    IServiceProvider *services = NULL;
    if (SUCCEEDED(window->lpVtbl->get_HWND(window, &handle)) &&
        GetAncestor((HWND)handle, GA_ROOT) == root)
        window->lpVtbl->QueryInterface(window, &IID_IServiceProvider, (void **)&services);
    window->lpVtbl->Release(window);
    if (!services)
        return false;

    IShellBrowser *browser = NULL;
    HRESULT hr = services->lpVtbl->QueryService(services, &SID_STopLevelBrowser,
                                                &IID_IShellBrowser, (void **)&browser);
    services->lpVtbl->Release(services);
    if (FAILED(hr))
        return false;
    IShellView *view = NULL;
    hr = browser->lpVtbl->QueryActiveShellView(browser, &view);
    browser->lpVtbl->Release(browser);
    if (FAILED(hr))
        return false;
    bool found = view_folder(view, hit, folder, capacity);
    view->lpVtbl->Release(view);
    return found;
}

bool ph_xdnd_folder_at(int root_x, int root_y, char *folder, size_t capacity)
{
    if (!folder || !capacity)
        return false;
    folder[0] = 0;
    HWND hit = WindowFromPoint((POINT){root_x, root_y});
    HWND root = hit ? GetAncestor(hit, GA_ROOT) : NULL;
    if (!root || root == owner || root == skip_window)
        return false;
    if (desktop_window(root))
        return ph_place_dir(PH_PLACE_DESKTOP, folder, capacity);

    wchar_t kind[64] = L"";
    GetClassNameW(root, kind, (int)SDL_arraysize(kind));
    if (wcscmp(kind, L"CabinetWClass") && wcscmp(kind, L"ExploreWClass"))
        return false;
    HRESULT init = OleInitialize(NULL);
    if (FAILED(init) && init != RPC_E_CHANGED_MODE)
        return false;
    IShellWindows *windows = NULL;
    bool found = false;
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellWindows, NULL, CLSCTX_ALL, &IID_IShellWindows,
                                   (void **)&windows))) {
        long count = 0;
        windows->lpVtbl->get_Count(windows, &count);
        for (long i = 0; i < count && !found; i++) {
            VARIANT index = {.vt = VT_I4};
            V_I4(&index) = i;
            IDispatch *entry = NULL;
            if (windows->lpVtbl->Item(windows, index, &entry) == S_OK && entry) {
                found = explorer_folder(entry, root, hit, folder, capacity);
                entry->lpVtbl->Release(entry);
            }
        }
        windows->lpVtbl->Release(windows);
    }
    if (SUCCEEDED(init))
        OleUninitialize();
    if (!found)
        folder[0] = 0;
    return found;
}

typedef struct drag_source {
    IDropSource iface;
    ULONG refs;
} drag_source;

static ULONG STDMETHODCALLTYPE source_addref(IDropSource *iface)
{
    return ++((drag_source *)iface)->refs;
}

static ULONG STDMETHODCALLTYPE source_release(IDropSource *iface)
{
    drag_source *source = (drag_source *)iface;
    ULONG refs = --source->refs;
    if (!refs)
        free(source);
    return refs;
}

static HRESULT STDMETHODCALLTYPE source_query(IDropSource *iface, REFIID iid, void **out)
{
    if (!out)
        return E_POINTER;
    *out = NULL;
    if (!IsEqualIID(iid, &IID_IUnknown) && !IsEqualIID(iid, &IID_IDropSource))
        return E_NOINTERFACE;
    *out = iface;
    source_addref(iface);
    return S_OK;
}

static HRESULT STDMETHODCALLTYPE source_continue(IDropSource *iface, BOOL escape, DWORD keys)
{
    (void)iface;
    if (escape) {
        cancelled = true;
        return DRAGDROP_S_CANCEL;
    }
    if (keys & MK_LBUTTON)
        return S_OK;
    released = GetCursorPos(&release_point) != 0;
    /* Resolve an Explorer drop before it copies the staged file. Porthole
     * publishes it there and can then show the actual destination. */
    if (pending && released && ph_xdnd_folder_at(release_point.x, release_point.y,
                                                release_folder, sizeof release_folder))
        return DRAGDROP_S_CANCEL;
    return DRAGDROP_S_DROP;
}

static HRESULT STDMETHODCALLTYPE source_feedback(IDropSource *iface, DWORD effect)
{
    (void)iface;
    (void)effect;
    return DRAGDROP_S_USEDEFAULTCURSORS;
}

static IDropSourceVtbl drag_source_vtbl = {source_query, source_addref, source_release,
                                           source_continue, source_feedback};

static void run_drag(void)
{
    ran = true;
    cancelled = released = false;
    release_folder[0] = 0;
    HRESULT init = OleInitialize(NULL);
    IDataObject *data = shell_data();
    if (!data) {
        PH_LOGW("photo pull: Windows could not offer the file for dragging");
    } else {
        DWORD effect = DROPEFFECT_NONE;
        use_card(data);
        SDL_CaptureMouse(SDL_FALSE);
        ReleaseCapture();
        /* Windows draws the file under the pointer from here; Porthole's own
         * preview would stay behind, frozen, while the drag runs. */
        if (skip_window)
            ShowWindow(skip_window, SW_HIDE);
        drag_source *source = malloc(sizeof *source);
        if (source)
            *source = (drag_source){.iface = {.lpVtbl = &drag_source_vtbl}, .refs = 1};
        HRESULT hr = SHDoDragDrop(owner, data, source ? &source->iface : NULL, DROPEFFECT_COPY, &effect);
        if (source)
            source_release(&source->iface);
        dropped = hr == DRAGDROP_S_DROP && effect != DROPEFFECT_NONE;
        if (dropped && released && over_porthole(release_point.x, release_point.y))
            dropped = false;
        if (!release_folder[0])
            PH_LOGI("photo pull: dragged out of Porthole, %s", dropped ? "dropped into another app" : "not dropped");
        data->lpVtbl->Release(data);
    }
    if (SUCCEEDED(init))
        OleUninitialize();
}

bool ph_xdnd_begin(SDL_Window *window, const char *path)
{
    if (!path || !path[0] || strlen(path) >= sizeof drag_paths)
        return false;
    owner = window_handle(window);
    if (!owner)
        return false;
    snprintf(drag_paths, sizeof drag_paths, "%s", path);
    pending = true;
    ran = dropped = false;
    return true;
}

void ph_xdnd_set_path(const char *path)
{
    if (pending && path && strlen(path) < sizeof drag_paths)
        snprintf(drag_paths, sizeof drag_paths, "%s", path);
}

void ph_xdnd_motion(int root_x, int root_y)
{
    /* Only with the button still down: after it went up there is nothing
     * left to drag, and the file lands where it was let go. */
    if (!pending || ran || !(GetAsyncKeyState(VK_LBUTTON) & 0x8000) || over_porthole(root_x, root_y))
        return;
    run_drag();
}

ph_drop_result ph_xdnd_drop(int root_x, int root_y, char *folder, size_t capacity)
{
    ph_drop_result result = PH_DROP_UNACCEPTED;
    if (pending && ran) {
        if (dropped)
            result = PH_DROP_ACCEPTED;
        else if (cancelled)
            result = PH_DROP_CANCELLED;
        if (released) {
            root_x = release_point.x;
            root_y = release_point.y;
        }
    }
    if (result == PH_DROP_UNACCEPTED && folder && capacity) {
        if (pending && ran && release_folder[0]) {
            if (strlen(release_folder) < capacity)
                memcpy(folder, release_folder, strlen(release_folder) + 1);
        } else {
            ph_xdnd_folder_at(root_x, root_y, folder, capacity);
        }
    }
    pending = ran = dropped = false;
    drag_paths[0] = 0;
    return result;
}

void ph_xdnd_cancel(void)
{
    pending = ran = dropped = false;
    drag_paths[0] = 0;
}

bool ph_xdnd_busy(void)
{
    return pending;
}

void ph_xdnd_syswm(const void *msg)
{
    (void)msg;
}

bool ph_xdnd_place(SDL_Window *window, int root_x, int root_y, char *buf, size_t n)
{
    if (!buf || !n)
        return false;
    buf[0] = 0;
    if (!owner)
        owner = window_handle(window);
    POINT point = {root_x, root_y};
    HWND under = WindowFromPoint(point);
    HWND root = under ? GetAncestor(under, GA_ROOT) : NULL;
    if (!root || root == owner || root == skip_window)
        return false;
    wchar_t title[256] = L"";
    if (desktop_window(root)) {
        snprintf(buf, n, "Desktop");
        return true;
    }
    if (GetWindowTextW(root, title, (int)(sizeof title / sizeof title[0])) <= 0 ||
        !WideCharToMultiByte(CP_UTF8, 0, title, -1, buf, (int)n, NULL, NULL)) {
        snprintf(buf, n, "this window");
        return true;
    }
    buf[n - 1] = 0;
    return true;
}

void ph_xdnd_skip(SDL_Window *window)
{
    skip_window = window_handle(window);
}

bool ph_xdnd_drag_now(SDL_Window *window, const char *path)
{
    if (!path || !path[0] || strlen(path) >= sizeof drag_paths || !(GetAsyncKeyState(VK_LBUTTON) & 0x8000))
        return false;
    owner = window_handle(window);
    if (!owner)
        return false;
    snprintf(drag_paths, sizeof drag_paths, "%s", path);
    ph_xdnd_set_image(NULL, 0, 0); /* Windows shows the photo itself */
    pending = false;
    dropped = false;
    run_drag();
    bool result = dropped;
    pending = ran = dropped = false;
    drag_paths[0] = 0;
    return result;
}

bool ph_xdnd_copy_files(const char *paths)
{
    if (!paths || !paths[0])
        return false;
    HGLOBAL memory = file_list(paths);
    if (!memory)
        return false;
    HGLOBAL effect = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
    if (effect) {
        *(DWORD *)GlobalLock(effect) = DROPEFFECT_COPY;
        GlobalUnlock(effect);
    }
    if (!OpenClipboard(owner)) {
        GlobalFree(memory);
        if (effect)
            GlobalFree(effect);
        return false;
    }
    EmptyClipboard();
    bool ok = SetClipboardData(CF_HDROP, memory) != NULL;
    if (!ok)
        GlobalFree(memory);
    UINT preferred = RegisterClipboardFormatW(L"Preferred DropEffect");
    if (effect && (!preferred || !SetClipboardData(preferred, effect)))
        GlobalFree(effect);
    CloseClipboard();
    return ok;
}

#else

bool ph_xdnd_begin(SDL_Window *window, const char *path)
{
    (void)window;
    (void)path;
    return false;
}

void ph_xdnd_set_path(const char *path)
{
    (void)path;
}

void ph_xdnd_motion(int root_x, int root_y)
{
    (void)root_x;
    (void)root_y;
}

ph_drop_result ph_xdnd_drop(int root_x, int root_y, char *folder, size_t capacity)
{
    (void)root_x;
    (void)root_y;
    (void)folder;
    (void)capacity;
    return PH_DROP_UNACCEPTED;
}

void ph_xdnd_cancel(void)
{
}

bool ph_xdnd_busy(void)
{
    return false;
}

void ph_xdnd_syswm(const void *msg)
{
    (void)msg;
}

bool ph_xdnd_place(SDL_Window *window, int root_x, int root_y, char *buf, size_t n)
{
    (void)window;
    (void)root_x;
    (void)root_y;
    if (buf && n)
        buf[0] = 0;
    return false;
}

void ph_xdnd_skip(SDL_Window *window)
{
    (void)window;
}

#endif

#if !defined(_WIN32)
bool ph_xdnd_folder_at(int root_x, int root_y, char *folder, size_t capacity)
{
    (void)root_x;
    (void)root_y;
    if (folder && capacity)
        folder[0] = 0;
    return false;
}

bool ph_xdnd_copy_files(const char *paths)
{
    (void)paths;
    return false;
}

void ph_xdnd_set_image(const uint32_t *pixels, int w, int h)
{
    (void)pixels;
    (void)w;
    (void)h;
}

bool ph_xdnd_drag_now(SDL_Window *window, const char *path)
{
    (void)window;
    (void)path;
    return false;
}
#endif
