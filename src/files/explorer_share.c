#include "files/explorer_share.h"
#include "files/explorer_menu.h"

#include <commctrl.h>
#include <shellapi.h>
#include <shlobj.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#include "session/devices.h"

#define EXPLORER_WINDOW L"Porthole.Explorer.Send.1"
#define EXPLORER_MESSAGE 0x50485331u

struct explorer_watch {
    ph_explorer_send_result (*send)(void *, const wchar_t *, const wchar_t *, size_t);
    void *user;
};

static LRESULT CALLBACK receive_request(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                        UINT_PTR subclass, DWORD_PTR data)
{
    struct explorer_watch *watch = (struct explorer_watch *)data;
    if (message == WM_NCDESTROY) {
        RemovePropW(window, EXPLORER_WINDOW);
        RemoveWindowSubclass(window, receive_request, subclass);
        free(watch);
    } else if (message == WM_COPYDATA) {
        const COPYDATASTRUCT *request = (const COPYDATASTRUCT *)lp;
        if (request && request->dwData == EXPLORER_MESSAGE) {
            size_t length = request->cbData / sizeof(wchar_t);
            const wchar_t *body = request->lpData;
            if (!body || request->cbData % sizeof(wchar_t) || length < 67 ||
                length > PH_EXPLORER_MAX_REQUEST || body[64] || body[length - 1] || !ph_explorer_valid_id(body))
                return PH_EXPLORER_SEND_REJECTED;
            return watch->send(watch->user, body, body + 65, length - 65);
        }
    }
    return DefSubclassProc(window, message, wp, lp);
}

bool ph_explorer_watch(HWND window,
                       ph_explorer_send_result (*send)(void *, const wchar_t *, const wchar_t *, size_t),
                       void *user)
{
    struct explorer_watch *watch = malloc(sizeof *watch);
    if (!watch)
        return false;
    *watch = (struct explorer_watch){send, user};
    if (!SetWindowSubclass(window, receive_request, EXPLORER_MESSAGE, (DWORD_PTR)watch)) {
        free(watch);
        return false;
    }
    if (!SetPropW(window, EXPLORER_WINDOW, (HANDLE)(UINT_PTR)1)) {
        RemoveWindowSubclass(window, receive_request, EXPLORER_MESSAGE);
        free(watch);
        return false;
    }
    return true;
}

static bool set_text(HKEY key, const wchar_t *name, const wchar_t *text)
{
    return RegSetValueExW(key, name, 0, REG_SZ, (const BYTE *)text,
                          (DWORD)((wcslen(text) + 1) * sizeof *text)) == ERROR_SUCCESS;
}

static bool create_key(HKEY parent, const wchar_t *name, HKEY *key)
{
    return RegCreateKeyExW(parent, name, 0, NULL, 0, KEY_WRITE, NULL, key, NULL) == ERROR_SUCCESS;
}

static bool publish_recipient(HKEY recipients, int order, const wchar_t *id, const wchar_t *name,
                              const wchar_t *exe)
{
    HKEY verb, command_key;
    wchar_t label[16], command[2 * MAX_PATH + 100];
    swprintf(label, ARRAYSIZE(label), L"%02d", order);
    int length = swprintf(command, ARRAYSIZE(command), L"\"%ls\" " PH_EXPLORER_SWITCH L" %ls \"%%1\"", exe, id);
    if (length < 0 || !create_key(recipients, label, &verb))
        return false;
    /* The classic shell invokes a document verb once per file. Open the picker
     * only for a single selection; the packaged command can pass the whole batch. */
    const wchar_t *selection = !wcscmp(id, PH_EXPLORER_PICK) ? L"Single" : L"Document";
    bool ok = set_text(verb, L"MUIVerb", name) && set_text(verb, L"MultiSelectModel", selection) &&
              set_text(verb, L"PortholeDeviceName", name) &&
              set_text(verb, PH_EXPLORER_RECIPIENT_ID, id) && create_key(verb, L"command", &command_key);
    if (ok) {
        ok = set_text(command_key, NULL, command);
        RegCloseKey(command_key);
    }
    RegCloseKey(verb);
    return ok;
}

bool ph_explorer_publish(const ph_session_state *sessions)
{
    static ph_explorer_recipient published[PH_EXPLORER_MAX_RECIPIENTS];
    static bool initialized;
    ph_explorer_recipient recipients[PH_EXPLORER_MAX_RECIPIENTS] = {0};
    int count = 0;
    for (int i = 0; i < sessions->count; i++) {
        const ph_session_device *device = &sessions->devices[i];
        if (!device->companion)
            continue;
        ph_explorer_recipient *row = &recipients[count];
        if (!MultiByteToWideChar(CP_UTF8, 0, device->id + 6, -1, row->id, ARRAYSIZE(row->id)) ||
            !ph_explorer_valid_id(row->id))
            continue;
        wchar_t name[129] = L"iPhone";
        MultiByteToWideChar(CP_UTF8, 0, device->name, -1, name, ARRAYSIZE(name));
        unsigned same = 0;
        for (int j = 0; j < sessions->count; j++)
            if (sessions->devices[j].companion && !strcmp(sessions->devices[j].name, device->name))
                same++;
        if (same > 1)
            swprintf(row->name, ARRAYSIZE(row->name), L"%ls (%d)", name, count + 1);
        else
            wcscpy(row->name, name);
        count++;
    }
    if (initialized && !memcmp(recipients, published, sizeof recipients))
        return true;

    LONG removed = RegDeleteTreeW(HKEY_CURRENT_USER, PH_EXPLORER_KEY);
    if (removed != ERROR_SUCCESS && removed != ERROR_FILE_NOT_FOUND && removed != ERROR_PATH_NOT_FOUND)
        return false;
    if (count) {
        wchar_t exe[2 * MAX_PATH], icon[2 * MAX_PATH + 8];
        DWORD length = GetModuleFileNameW(NULL, exe, ARRAYSIZE(exe));
        HKEY menu, verbs;
        if (!length || length >= ARRAYSIZE(exe) || !create_key(HKEY_CURRENT_USER, PH_EXPLORER_KEY, &menu))
            return false;
        swprintf(icon, ARRAYSIZE(icon), L"\"%ls\",0", exe);
        bool ok = set_text(menu, L"MUIVerb", L"Porthole") && set_text(menu, L"Icon", icon) &&
                  set_text(menu, PH_EXPLORER_SUBMENU, PH_EXPLORER_VERB L"\\" PH_EXPLORER_SUBMENU) &&
                  set_text(menu, PH_EXPLORER_APP_PATH, exe) &&
                  create_key(menu, PH_EXPLORER_RECIPIENTS, &verbs);
        if (ok) {
            for (int i = 0; ok && i < count; i++)
                ok = publish_recipient(verbs, i, recipients[i].id, recipients[i].name, exe);
            if (ok)
                ok = publish_recipient(verbs, count, PH_EXPLORER_PICK, L"Choose a recipient…", exe);
            RegCloseKey(verbs);
        }
        RegCloseKey(menu);
        if (!ok)
            return false;
    }
    memcpy(published, recipients, sizeof published);
    initialized = true;
    SHChangeNotify(SHCNE_ASSOCCHANGED, SHCNF_IDLIST, NULL, NULL);
    return true;
}

static BOOL CALLBACK find_window(HWND window, LPARAM found)
{
    if (!GetPropW(window, EXPLORER_WINDOW))
        return TRUE;
    *(HWND *)found = window;
    return FALSE;
}

static const wchar_t *submit(const wchar_t *id, int count, wchar_t **files)
{
    if (count < 1 || !ph_explorer_valid_id(id))
        return L"Choose an iPhone and at least one file.";

    wchar_t payload[PH_EXPLORER_MAX_REQUEST];
    wcscpy(payload, id);
    size_t used = 65;
    for (int i = 0; i < count; i++) {
        size_t length = wcslen(files[i]) + 1;
        if (length > ARRAYSIZE(payload) - used)
            return L"Select fewer files, then try again.";
        memcpy(payload + used, files[i], length * sizeof *payload);
        used += length;
    }

    HWND window = NULL;
    EnumWindows(find_window, (LPARAM)&window);
    if (!window)
        return L"Open Porthole on this PC, then try again.";
    COPYDATASTRUCT data = {EXPLORER_MESSAGE, (DWORD)(used * sizeof *payload), payload};
    DWORD_PTR result = 0;
    if (!SendMessageTimeoutW(window, WM_COPYDATA, 0, (LPARAM)&data,
                            SMTO_BLOCK | SMTO_ABORTIFHUNG, 5000, &result))
        return L"Porthole didn’t respond. Check File history before trying again.";
    switch (result) {
    case PH_EXPLORER_SEND_ACCEPTED:
        return NULL;
    case PH_EXPLORER_SEND_PARTIAL:
        return L"Some files couldn’t be queued. Check File history for the files that were queued.";
    case PH_EXPLORER_SEND_UNKNOWN_PHONE:
        return L"This iPhone is unavailable. Check your saved devices in Porthole.";
    case PH_EXPLORER_SEND_BUSY:
        return L"Finish the current transfer or screen sharing session before sending to another iPhone.";
    default:
        return L"No files were queued. Open Porthole for details.";
    }
}

static const wchar_t *choose_and_submit(int count, wchar_t **files)
{
    ph_explorer_recipient recipients[PH_EXPLORER_MAX_RECIPIENTS];
    unsigned available = ph_explorer_recipients(recipients);
    if (!available)
        return L"Pair an iPhone in Porthole to send files.";
    TASKDIALOG_BUTTON buttons[PH_EXPLORER_MAX_RECIPIENTS];
    enum { first_recipient = 100 };
    for (unsigned i = 0; i < available; i++)
        buttons[i] = (TASKDIALOG_BUTTON){first_recipient + (int)i, recipients[i].name};
    TASKDIALOGCONFIG dialog = {
        .cbSize = sizeof dialog,
        .dwFlags = TDF_USE_COMMAND_LINKS | TDF_ALLOW_DIALOG_CANCELLATION,
        .dwCommonButtons = TDCBF_CANCEL_BUTTON,
        .pszWindowTitle = L"Porthole",
        .pszMainInstruction = L"Choose an iPhone",
        .cButtons = available,
        .pButtons = buttons,
    };
    int choice = 0;
    /* Task dialogs are exported by Common Controls v6. Resolve that version
     * only here so callers with an older activation context can still start. */
    HMODULE controls = LoadLibraryExW(L"comctl32.dll", NULL, LOAD_LIBRARY_SEARCH_SYSTEM32);
    if (!controls)
        return L"Open Porthole to choose an iPhone.";
    typedef HRESULT (WINAPI *task_dialog_fn)(const TASKDIALOGCONFIG *, int *, int *, BOOL *);
    FARPROC address = GetProcAddress(controls, "TaskDialogIndirect");
    task_dialog_fn show_dialog = (task_dialog_fn)(void (WINAPI *)(void))address;
    HRESULT result = show_dialog ? show_dialog(&dialog, &choice, NULL, NULL) : E_NOTIMPL;
    FreeLibrary(controls);
    if (FAILED(result))
        return L"Open Porthole to choose an iPhone.";
    if (choice < first_recipient || (unsigned)(choice - first_recipient) >= available)
        return NULL;
    return submit(recipients[choice - first_recipient].id, count, files);
}

bool ph_explorer_command_line(int *exit_code)
{
    int count = 0;
    wchar_t **arguments = CommandLineToArgvW(GetCommandLineW(), &count);
    if (!arguments)
        return false;
    bool explorer = count >= 2 && !wcscmp(arguments[1], PH_EXPLORER_SWITCH);
    if (explorer) {
        const wchar_t *error = count < 4 ? L"Choose an iPhone and at least one file."
            : !wcscmp(arguments[2], PH_EXPLORER_PICK) ? choose_and_submit(count - 3, arguments + 3)
                                                    : submit(arguments[2], count - 3, arguments + 3);
        if (error)
            MessageBoxW(NULL, error, L"Porthole", MB_OK | MB_ICONINFORMATION);
        *exit_code = error ? 1 : 0;
    }
    LocalFree(arguments);
    return explorer;
}
