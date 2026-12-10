#include "files/hostclip.h"
#include "files/winclip.h"

#include "core/log.h"
#include "files/clip.h"

#include <stdlib.h>
#include <string.h>

#define SDL_MAIN_HANDLED
#include <SDL.h>

#ifndef _WIN32
#include <errno.h>
#include <fcntl.h>
#include <pthread.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>
extern char **environ;

/* Wayland sessions: an image goes through wl-copy (wl-clipboard), which keeps
 * serving it from its own process once Porthole has handed it the PNG. False
 * outside Wayland, without wl-copy, or when it fails. */
static bool wl_copy_png(const void *data, size_t len)
{
    const char *display = getenv("WAYLAND_DISPLAY"), *path = getenv("PATH");
    char exe[1024] = "", dirs[4096];
    if (!display || !*display)
        return false;
    snprintf(dirs, sizeof dirs, "%s", path && *path ? path : "/usr/local/bin:/usr/bin:/bin");
    for (char *save = NULL, *dir = strtok_r(dirs, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        struct stat info;
        if (snprintf(exe, sizeof exe, "%s/wl-copy", dir) < (int)sizeof exe &&
            stat(exe, &info) == 0 && S_ISREG(info.st_mode) && access(exe, X_OK) == 0)
            break;
        exe[0] = 0;
    }
    if (!exe[0])
        return false;
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &blocked, NULL);
    int feed[2];
    if (pipe(feed) != 0)
        return false;
    posix_spawn_file_actions_t actions;
    posix_spawn_file_actions_init(&actions);
    posix_spawn_file_actions_adddup2(&actions, feed[0], STDIN_FILENO);
    posix_spawn_file_actions_addclose(&actions, feed[1]);
    posix_spawn_file_actions_addopen(&actions, STDOUT_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    char *argv[] = {exe, "--type", "image/png", NULL};
    pid_t pid;
    int spawned = posix_spawn(&pid, exe, &actions, NULL, argv, environ);
    posix_spawn_file_actions_destroy(&actions);
    close(feed[0]);
    if (spawned != 0) {
        close(feed[1]);
        return false;
    }
    const uint8_t *bytes = data;
    size_t sent = 0;
    while (sent < len) {
        ssize_t n = write(feed[1], bytes + sent, len - sent);
        if (n < 0 && errno == EINTR)
            continue;
        if (n <= 0)
            break;
        sent += (size_t)n;
    }
    close(feed[1]);
    /* wl-copy reads everything, then leaves a background copy serving the clipboard. */
    int status = 0;
    for (int waited = 0; waited < 300; waited++) {
        pid_t done = waitpid(pid, &status, WNOHANG);
        if (done == pid)
            return sent == len && WIFEXITED(status) && WEXITSTATUS(status) == 0;
        if (done < 0 && errno != EINTR)
            return false;
        SDL_Delay(10);
    }
    kill(pid, SIGKILL);
    waitpid(pid, &status, 0);
    PH_LOGW("clipboard: wl-copy did not finish");
    return false;
}
#endif

#if defined(PH_HAVE_X11)

#include <X11/Xatom.h>
#include <X11/Xlib.h>

#undef None

static Display *dpy;
static Window win;
static Atom atom_clipboard, atom_png, atom_targets, atom_incr, atom_prop;
static uint8_t *owned_png, *incr_png;
static size_t owned_len, incr_len;
static bool we_own;
static bool incr_on;
static Window incr_window;
static Atom incr_prop;
static size_t incr_off;
static Uint64 incr_deadline;
static Window last_owner, baseline_owner;
static bool baseline_pending;
static Uint64 last_fetch;
static struct {
    Window request, owner;
    Uint64 deadline;
    uint8_t *data;
    size_t used, capacity;
    bool incremental, ready, report;
} incoming;
static int xerr;

static int on_xerr(Display *display, XErrorEvent *event)
{
    (void)display;
    xerr = event->error_code;
    return 0;
}

static void note_xerr(void)
{
    if (xerr)
        PH_LOGD("clipboard x11 error %d", xerr);
    xerr = 0;
}

static bool is_png(const void *data, size_t len)
{
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};

    return data && len >= sizeof sig && memcmp(data, sig, sizeof sig) == 0;
}

static void reply_selection(const XSelectionRequestEvent *req, Atom property)
{
    XEvent ev;

    memset(&ev, 0, sizeof ev);
    ev.xselection.type = SelectionNotify;
    ev.xselection.display = req->display;
    ev.xselection.requestor = req->requestor;
    ev.xselection.selection = req->selection;
    ev.xselection.target = req->target;
    ev.xselection.property = property;
    ev.xselection.time = req->time;
    XSendEvent(dpy, req->requestor, False, 0, &ev);
    XFlush(dpy);
}

static size_t max_prop_bytes(void)
{
    unsigned long units = XExtendedMaxRequestSize(dpy);

    if (!units)
        units = XMaxRequestSize(dpy);
    if (units < 64)
        units = 64;
    return (units - 64) * 4;
}

static void end_incr(void)
{
    if (incr_png != owned_png)
        free(incr_png);
    incr_png = NULL;
    incr_on = false;
}

static void incr_chunk(void)
{
    size_t left = incr_len > incr_off ? incr_len - incr_off : 0;
    size_t n = left > 65536 ? 65536 : left;
    const unsigned char *bytes = n ? incr_png + incr_off : (const unsigned char *)"";

    XChangeProperty(dpy, incr_window, incr_prop, atom_png, 8, PropModeReplace, bytes, (int)n);
    incr_off += n;
    if (n == 0)
        end_incr();
    XFlush(dpy);
}

static void serve_request(const XSelectionRequestEvent *req)
{
    Atom prop = req->property ? req->property : req->target;

    if (req->selection != atom_clipboard || !we_own || !owned_png) {
        reply_selection(req, 0);
        return;
    }
    if (req->target == atom_targets) {
        long list[2];

        list[0] = (long)atom_targets;
        list[1] = (long)atom_png;
        XChangeProperty(dpy, req->requestor, prop, XA_ATOM, 32, PropModeReplace,
                        (unsigned char *)list, 2);
        reply_selection(req, prop);
        return;
    }
    if (req->target != atom_png) {
        reply_selection(req, 0);
        return;
    }
    if (owned_len <= max_prop_bytes()) {
        XChangeProperty(dpy, req->requestor, prop, atom_png, 8, PropModeReplace, owned_png,
                        (int)owned_len);
        reply_selection(req, prop);
        return;
    }
    if (incr_on) {
        reply_selection(req, 0);
        return;
    }
    {
        long size = (long)owned_len;

        XSelectInput(dpy, req->requestor, PropertyChangeMask);
        XChangeProperty(dpy, req->requestor, prop, atom_incr, 32, PropModeReplace,
                        (unsigned char *)&size, 1);
        incr_on = true;
        incr_window = req->requestor;
        incr_prop = prop;
        incr_off = 0;
        incr_png = owned_png;
        incr_len = owned_len;
        incr_deadline = SDL_GetTicks64() + 5000;
        reply_selection(req, prop);
    }
}

static void handle_fetch_event(const XEvent *ev);

static void handle_event(XEvent *ev)
{
    if (ev->type == SelectionClear && ev->xselectionclear.window == win
        && ev->xselectionclear.selection == atom_clipboard) {
        if (XGetSelectionOwner(dpy, atom_clipboard) != win) {
            we_own = false;
            end_incr();
        }
        return;
    }
    if (ev->type == PropertyNotify && incr_on && ev->xproperty.window == incr_window
        && ev->xproperty.atom == incr_prop && ev->xproperty.state == PropertyDelete) {
        incr_chunk();
        return;
    }
    if (ev->type == SelectionRequest)
        serve_request(&ev->xselectionrequest);
    handle_fetch_event(ev);
}

static bool read_prop(Atom prop, uint8_t **out, size_t *len, Atom *type_out)
{
    Atom type = 0;
    int format = 0;
    unsigned long nitems = 0, left = 0;
    unsigned char *data = NULL;
    size_t nbytes;

    *out = NULL;
    *len = 0;
    if (XGetWindowProperty(dpy, incoming.request, prop, 0, (long)(PH_CLIP_IMAGE_MAX / 4), False, AnyPropertyType,
                           &type, &format, &nitems, &left, &data) != Success
        || left)
        goto fail;
    if (!data) {
        *out = malloc(1);
        if (!*out)
            return false;
        *len = 0;
        *type_out = type;
        return true;
    }
    nbytes = format == 8 ? nitems : format == 16 ? nitems * 2 : nitems * 4;
    *out = malloc(nbytes ? nbytes : 1);
    if (!*out)
        goto fail;
    if (nbytes)
        memcpy(*out, data, nbytes);
    *len = nbytes;
    *type_out = type;
    XFree(data);
    return true;
fail:
    if (data)
        XFree(data);
    free(*out);
    *out = NULL;
    return false;
}

static void close_fetch_window(void)
{
    if (incoming.request) {
        XDestroyWindow(dpy, incoming.request);
        incoming.request = 0;
    }
}

static void cancel_fetch(void)
{
    close_fetch_window();
    free(incoming.data);
    memset(&incoming, 0, sizeof incoming);
}

static void finish_fetch(void)
{
    if (!is_png(incoming.data, incoming.used) ||
        XGetSelectionOwner(dpy, atom_clipboard) != incoming.owner) {
        cancel_fetch();
        return;
    }
    close_fetch_window();
    incoming.ready = true;
}

static void handle_fetch_event(const XEvent *ev)
{
    if (!incoming.request)
        return;
    bool first = ev->type == SelectionNotify && ev->xselection.requestor == incoming.request &&
                 ev->xselection.selection == atom_clipboard;
    bool next = ev->type == PropertyNotify && incoming.incremental &&
                ev->xproperty.window == incoming.request && ev->xproperty.atom == atom_prop &&
                ev->xproperty.state == PropertyNewValue;
    if (!first && !next)
        return;

    uint8_t *data = NULL;
    size_t len = 0;
    Atom type = 0;
    if ((first && ev->xselection.property != atom_prop) ||
        !read_prop(atom_prop, &data, &len, &type)) {
        cancel_fetch();
        return;
    }
    XDeleteProperty(dpy, incoming.request, atom_prop);
    XFlush(dpy);
    if (first && type == atom_incr) {
        free(data);
        incoming.incremental = true;
        return;
    }
    if (type != atom_png || len > PH_CLIP_IMAGE_MAX - incoming.used) {
        free(data);
        cancel_fetch();
        return;
    }
    if (first) {
        incoming.data = data;
        incoming.used = len;
        finish_fetch();
        return;
    }
    if (!len) {
        free(data);
        finish_fetch();
        return;
    }
    size_t total = incoming.used + len;
    if (total > incoming.capacity) {
        size_t cap = incoming.capacity ? incoming.capacity * 2 : 65536;
        if (cap < total)
            cap = total;
        if (cap > PH_CLIP_IMAGE_MAX)
            cap = PH_CLIP_IMAGE_MAX;
        uint8_t *grown = realloc(incoming.data, cap);
        if (!grown) {
            free(data);
            cancel_fetch();
            return;
        }
        incoming.data = grown;
        incoming.capacity = cap;
    }
    memcpy(incoming.data + incoming.used, data, len);
    incoming.used = total;
    free(data);
}

static bool fetch_png(uint8_t **out, size_t *len, bool report, bool *report_image)
{
    Window owner = XGetSelectionOwner(dpy, atom_clipboard);
    Uint64 now = SDL_GetTicks64();

    if (!report) {
        cancel_fetch();
        baseline_owner = owner;
        baseline_pending = owner && owner != win;
    } else if (owner != baseline_owner) {
        baseline_pending = false;
    }
    if (incoming.owner != owner || (incoming.request && now >= incoming.deadline))
        cancel_fetch();
    if (incoming.ready) {
        *out = incoming.data;
        *len = incoming.used;
        *report_image = incoming.report;
        incoming.data = NULL;
        cancel_fetch();
        return true;
    }
    if (incoming.request || !owner || owner == win ||
        (report && owner == last_owner && now - last_fetch < 2000))
        return false;

    incoming.request = XCreateSimpleWindow(dpy, DefaultRootWindow(dpy), 0, 0, 1, 1, 0, 0, 0);
    if (!incoming.request)
        return false;
    /* A delayed owner may still be serving the copy that existed when sync
     * started. A timeout does not prove that the selection changed. */
    incoming.report = report && !baseline_pending;
    incoming.owner = last_owner = owner;
    incoming.deadline = now + 2000;
    last_fetch = now;
    XSelectInput(dpy, incoming.request, PropertyChangeMask);
    XConvertSelection(dpy, atom_clipboard, atom_png, atom_prop, incoming.request, CurrentTime);
    XFlush(dpy);
    return false;
}

static bool own_png(const void *data, size_t len)
{
    uint8_t *copy = malloc(len);

    if (!copy)
        return false;
    memcpy(copy, data, len);
    XSetSelectionOwner(dpy, atom_clipboard, win, CurrentTime);
    XFlush(dpy);
    we_own = XGetSelectionOwner(dpy, atom_clipboard) == win;
    if (!we_own) {
        free(copy);
        PH_LOGW("clipboard image was not accepted");
        return false;
    }
    if (owned_png != incr_png)
        free(owned_png);
    owned_png = copy;
    owned_len = len;
    return true;
}

static void open_clipboard(void)
{
    int screen;

    XSetErrorHandler(on_xerr);
    dpy = XOpenDisplay(NULL);
    if (!dpy) {
        PH_LOGW("clipboard images need a desktop session");
        return;
    }
    screen = DefaultScreen(dpy);
    win = XCreateSimpleWindow(dpy, RootWindow(dpy, screen), 0, 0, 1, 1, 0, 0, 0);
    XSelectInput(dpy, win, PropertyChangeMask);
    atom_clipboard = XInternAtom(dpy, "CLIPBOARD", False);
    atom_png = XInternAtom(dpy, "image/png", False);
    atom_targets = XInternAtom(dpy, "TARGETS", False);
    atom_incr = XInternAtom(dpy, "INCR", False);
    atom_prop = XInternAtom(dpy, "PORTHOLE_CLIP", False);
    XFlush(dpy);
    note_xerr();
}

static void close_clipboard(void)
{
    if (!dpy)
        return;
    cancel_fetch();
    end_incr();
    free(owned_png);
    owned_png = NULL;
    XDestroyWindow(dpy, win);
    XCloseDisplay(dpy);
    dpy = NULL;
}

#else

static bool is_png(const void *data, size_t len)
{
    static const unsigned char sig[8] = {0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a};

    return data && len >= sizeof sig && memcmp(data, sig, sizeof sig) == 0;
}

static void open_clipboard(void) {}
static void close_clipboard(void) {}

#endif

/* One clipboard item can expose text and PNG concurrently. */
typedef struct clip_snapshot {
    char kind;
    uint8_t *data;
    size_t len;
} clip_snapshot;

static clip_snapshot seen_text, seen_png;
static char applied_kind;
static uint8_t *applied;
static size_t applied_len;

static clip_snapshot *seen_for_kind(char kind)
{
    return kind == 'P' ? &seen_png : &seen_text;
}

static void remember(char kind, const void *data, size_t len, char *slot_kind, uint8_t **slot,
                     size_t *slot_len)
{
    uint8_t *copy = malloc(len);

    if (!copy)
        return;
    memcpy(copy, data, len);
    free(*slot);
    *slot = copy;
    *slot_len = len;
    *slot_kind = kind;
}

static bool same(char kind, const void *data, size_t len, char slot_kind, const uint8_t *slot,
                 size_t slot_len)
{
    return slot_kind == kind && slot_len == len && slot && memcmp(slot, data, len) == 0;
}

static void remember_seen(char kind, const void *data, size_t len)
{
    clip_snapshot *seen = seen_for_kind(kind);
    remember(kind, data, len, &seen->kind, &seen->data, &seen->len);
}

static bool already(char kind, const void *data, size_t len)
{
    const clip_snapshot *seen = seen_for_kind(kind);
    if (same(kind, data, len, seen->kind, seen->data, seen->len))
        return true;
    if (same(kind, data, len, applied_kind, applied, applied_len)) {
        remember_seen(kind, data, len);
        return true;
    }
    return false;
}

#ifdef _WIN32
typedef struct clip_image_job {
    ph_winclip_image *image;
    uint32_t clipboard_sequence;
    uint64_t generation;
    size_t len;
    uint8_t data[];
} clip_image_job;

typedef struct clip_read_job {
    ph_winclip_snapshot snapshot;
    uint8_t *png;
    size_t len;
    uint64_t generation;
} clip_read_job;

static SDL_mutex *clip_lock;
static SDL_cond *clip_wake;
static SDL_Thread *clip_worker;
static clip_image_job *clip_request, *clip_done;
static clip_read_job *clip_read_request, *clip_read_done;
static uint64_t clip_generation;
static uint64_t clip_read_generation;
static bool clip_stop, clip_pending;

static void free_image_job(clip_image_job *job)
{
    if (job) {
        ph_winclip_discard_image(job->image);
        free(job);
    }
}

static void free_read_job(clip_read_job *job)
{
    if (job) {
        free(job->snapshot.bytes);
        free(job->png);
        free(job);
    }
}

/* The worker calls these with clip_lock held. Conversion never holds the lock. */
static void process_clip_write(void)
{
    clip_image_job *job = clip_request;
    clip_request = NULL;
    SDL_UnlockMutex(clip_lock);
    job->image = ph_winclip_prepare_image(job->data, job->len);
    SDL_LockMutex(clip_lock);
    if (!clip_stop && job->generation == clip_generation) {
        clip_done = job;
    } else {
        SDL_UnlockMutex(clip_lock);
        free_image_job(job);
        SDL_LockMutex(clip_lock);
    }
}

static void process_clip_read(void)
{
    clip_read_job *job = clip_read_request;
    clip_read_request = NULL;
    SDL_UnlockMutex(clip_lock);
    job->png = ph_winclip_convert_dib(&job->snapshot, &job->len);
    free(job->snapshot.bytes);
    job->snapshot.bytes = NULL;
    SDL_LockMutex(clip_lock);
    if (job->png && !clip_stop && job->generation == clip_read_generation) {
        clip_read_done = job;
    } else {
        SDL_UnlockMutex(clip_lock);
        free_read_job(job);
        SDL_LockMutex(clip_lock);
    }
}

static int SDLCALL process_clip_images(void *unused)
{
    (void)unused;
    SDL_LockMutex(clip_lock);
    while (!clip_stop) {
        while (!clip_stop && !clip_request && !clip_read_request)
            SDL_CondWait(clip_wake, clip_lock);
        if (clip_stop)
            break;
        if (clip_request)
            process_clip_write();
        else
            process_clip_read();
    }
    SDL_UnlockMutex(clip_lock);
    return 0;
}

static void queue_clip_read(ph_winclip_snapshot snapshot)
{
    clip_read_job *job = calloc(1, sizeof *job);
    if (!job) {
        free(snapshot.bytes);
        return;
    }
    job->snapshot = snapshot;
    SDL_LockMutex(clip_lock);
    job->generation = clip_read_generation;
    clip_read_request = job;
    SDL_CondSignal(clip_wake);
    SDL_UnlockMutex(clip_lock);
}

static bool current_clip_png(const uint8_t *png, size_t len, uint32_t sequence)
{
    return ph_winclip_sequence() == sequence && !already('P', png, len) &&
           ph_winclip_sequence() == sequence;
}

static uint8_t *finish_clip_read(size_t *len)
{
    SDL_LockMutex(clip_lock);
    clip_read_job *job = clip_read_done;
    clip_read_done = NULL;
    SDL_UnlockMutex(clip_lock);
    if (!job)
        return NULL;
    uint8_t *png = NULL;
    if (current_clip_png(job->png, job->len, job->snapshot.sequence)) {
        png = job->png;
        job->png = NULL;
        *len = job->len;
    }
    free_read_job(job);
    return png;
}

static uint8_t *read_clip_png(size_t *len)
{
    if (!clip_worker)
        return NULL;
    uint8_t *png = finish_clip_read(len);
    if (png)
        return png;

    ph_winclip_snapshot snapshot;
    if (!ph_winclip_snapshot_image(&snapshot))
        return NULL;
    ph_hostclip_cancel_read();
    if (snapshot.dib) {
        queue_clip_read(snapshot);
    } else if (current_clip_png(snapshot.bytes, snapshot.size, snapshot.sequence)) {
        *len = snapshot.size;
        return snapshot.bytes;
    } else {
        free(snapshot.bytes);
    }
    return NULL;
}

static bool queue_clip_image(const void *data, size_t len)
{
    if (!clip_worker || !ph_winclip_image_supported(data, len))
        return false;
    clip_image_job *job = calloc(1, sizeof *job + len);
    if (!job)
        return false;
    job->clipboard_sequence = ph_winclip_sequence();
    job->len = len;
    memcpy(job->data, data, len);
    ph_hostclip_cancel_pending();
    SDL_LockMutex(clip_lock);
    job->generation = clip_generation;
    clip_request = job;
    clip_pending = true;
    SDL_CondSignal(clip_wake);
    SDL_UnlockMutex(clip_lock);
    return true;
}

static int finish_clip_image(void)
{
    if (!clip_worker)
        return 0;
    SDL_LockMutex(clip_lock);
    clip_image_job *job = clip_done;
    clip_done = NULL;
    if (job)
        clip_pending = false;
    SDL_UnlockMutex(clip_lock);
    if (!job)
        return 0;
    int result = ph_winclip_publish_image(job->image, job->clipboard_sequence);
    if (result > 0) {
        remember_seen('P', job->data, job->len);
        remember('P', job->data, job->len, &applied_kind, &applied, &applied_len);
    }
    free_image_job(job);
    return result;
}
#endif

bool ph_hostclip_pending(void)
{
#ifdef _WIN32
    /* Only the UI thread sets or clears pending. */
    return clip_pending;
#else
    return false;
#endif
}

void ph_hostclip_cancel_read(void)
{
#if defined(PH_HAVE_X11)
    if (dpy && (incoming.request || incoming.ready))
        cancel_fetch();
#elif defined(_WIN32)
    if (!clip_worker)
        return;
    SDL_LockMutex(clip_lock);
    clip_read_generation++;
    clip_read_job *request = clip_read_request, *completed = clip_read_done;
    clip_read_request = clip_read_done = NULL;
    SDL_UnlockMutex(clip_lock);
    free_read_job(request);
    free_read_job(completed);
#endif
}

void ph_hostclip_cancel_pending(void)
{
#ifdef _WIN32
    if (!clip_worker)
        return;
    SDL_LockMutex(clip_lock);
    clip_generation++;
    clip_pending = false;
    clip_image_job *request = clip_request, *completed = clip_done;
    clip_request = clip_done = NULL;
    SDL_UnlockMutex(clip_lock);
    free_image_job(request);
    free_image_job(completed);
#endif
}

void ph_hostclip_init(void)
{
    open_clipboard();
#ifdef _WIN32
    ph_winclip_init();
    clip_lock = SDL_CreateMutex();
    clip_wake = SDL_CreateCond();
    clip_stop = false;
    if (clip_lock && clip_wake)
        clip_worker = SDL_CreateThread(process_clip_images, "Clipboard images", NULL);
#endif
}

void ph_hostclip_shutdown(void)
{
#ifdef _WIN32
    ph_hostclip_cancel_pending();
    ph_hostclip_cancel_read();
    if (clip_worker) {
        SDL_LockMutex(clip_lock);
        clip_stop = true;
        SDL_CondSignal(clip_wake);
        SDL_UnlockMutex(clip_lock);
        SDL_WaitThread(clip_worker, NULL);
        clip_worker = NULL;
    }
    SDL_DestroyCond(clip_wake);
    SDL_DestroyMutex(clip_lock);
    clip_wake = NULL;
    clip_lock = NULL;
    ph_winclip_shutdown();
#endif
    close_clipboard();
    free(seen_text.data);
    free(seen_png.data);
    seen_text = (clip_snapshot){0};
    seen_png = (clip_snapshot){0};
    free(applied);
    applied = NULL;
    applied_len = 0;
    applied_kind = 0;
}

int ph_hostclip_pump(void)
{
#if defined(PH_HAVE_X11)
    if (!dpy)
        return 0;
    if (incr_on && SDL_GetTicks64() >= incr_deadline)
        end_incr();
    if (incoming.request && SDL_GetTicks64() >= incoming.deadline)
        cancel_fetch();
    for (int i = 0; i < 64 && XPending(dpy); i++) {
        XEvent ev;

        XNextEvent(dpy, &ev);
        handle_event(&ev);
    }
#elif defined(_WIN32)
    return finish_clip_image();
#endif
    return 0;
}

bool ph_hostclip_changed(bool report, char *kind, void **data, size_t *len)
{
    char *text = NULL;
    size_t n = 0;

    if (!kind || !data || !len)
        return false;
    *data = NULL;
#if defined(PH_HAVE_X11)
    if (!report && dpy) {
        uint8_t *png = NULL;
        size_t size;
        bool report_image;
        fetch_png(&png, &size, false, &report_image);
        free(png);
    }
#elif !defined(_WIN32)
    (void)report;
#endif
#if defined(_WIN32)
    if (!report) {
        ph_hostclip_cancel_read();
        ph_winclip_baseline();
        return false;
    }
    if (!ph_winclip_read_new_text(&text, &n, PH_CLIP_TEXT_MAX)) {
        text = NULL;
        n = 0;
    }
#else
    text = SDL_GetClipboardText();
    n = text ? strlen(text) : 0;
#endif
    if (text && n > 0 && n <= PH_CLIP_TEXT_MAX && !memchr(text, 0, n) && !already('T', text, n)) {
        *data = malloc(n);
        if (!*data) {
#if defined(_WIN32)
            free(text);
#else
            SDL_free(text);
#endif
            return false;
        }
        memcpy(*data, text, n);
        *len = n;
        *kind = 'T';
        remember_seen('T', text, n);
#if defined(_WIN32)
        free(text);
#else
        SDL_free(text);
#endif
        return true;
    }
#if defined(_WIN32)
    free(text);
#else
    SDL_free(text);
#endif
#if defined(PH_HAVE_X11)
    if (dpy && report) {
        uint8_t *png = NULL;
        size_t png_len = 0;
        bool report_image;

        if (fetch_png(&png, &png_len, report, &report_image)) {
            if (!report_image) {
                free(seen_png.data);
                seen_png = (clip_snapshot){'P', png, png_len};
                baseline_pending = false;
                return false;
            }
            if (already('P', png, png_len)) {
                free(png);
                return false;
            }
            remember_seen('P', png, png_len);
            *data = png;
            *len = png_len;
            *kind = 'P';
            return true;
        }
    }
#elif defined(_WIN32)
    {
        size_t png_len = 0;
        uint8_t *png = read_clip_png(&png_len);

        if (png) {
            *data = png;
            *len = png_len;
            *kind = 'P';
            remember_seen('P', png, png_len);
            return true;
        }
    }
#endif
    return false;
}

bool ph_hostclip_apply(char kind, const void *data, size_t len)
{
    if (!data || !len)
        return false;
    ph_hostclip_cancel_read();
    if (kind == 'T') {
        if (len > PH_CLIP_TEXT_MAX || memchr(data, 0, len))
            return false;
        char *text = malloc(len + 1);
        if (!text)
            return false;
        memcpy(text, data, len);
        text[len] = 0;
#if defined(_WIN32)
        ph_hostclip_cancel_pending();
        bool ok = ph_winclip_write_text(text, len);
#else
        bool ok = SDL_SetClipboardText(text) == 0;
#if defined(PH_HAVE_X11)
        if (ok)
            we_own = false;
#endif
#endif
        if (!ok) {
            free(text);
            return false;
        }
        free(applied);
        applied = (uint8_t *)text;
        applied_kind = kind;
        applied_len = len;
        return true;
    } else if (kind == 'P' && len <= PH_CLIP_IMAGE_MAX && is_png(data, len)) {
#if defined(PH_HAVE_X11)
        if (!wl_copy_png(data, len) && (!dpy || !own_png(data, len)))
            return false;
#elif defined(_WIN32)
        return queue_clip_image(data, len);
#else
        if (!wl_copy_png(data, len))
            return false;
#endif
    } else {
        return false;
    }
    remember_seen(kind, data, len);
    remember(kind, data, len, &applied_kind, &applied, &applied_len);
    return true;
}
