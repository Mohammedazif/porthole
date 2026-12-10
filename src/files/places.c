#include "files/places.h"

#include "core/config.h"
#include "core/log.h"
#include "core/metrics.h"
#include "core/sock.h"
#include "core/upath.h"

#include <errno.h>
#include <openssl/hmac.h>
#include <openssl/rand.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#ifdef _WIN32
#include <wincrypt.h>
#else
#include <fcntl.h>
#include <unistd.h>
#include <sys/wait.h>
#endif

static bool stage_copy(const char *source, const char *folder, char *temporary, size_t capacity)
{
    unsigned char nonce[8];
    if (RAND_bytes(nonce, sizeof nonce) != 1)
        return false;
    int len = snprintf(temporary, capacity,
                       "%s/.porthole-%02x%02x%02x%02x%02x%02x%02x%02x.download", folder,
                       nonce[0], nonce[1], nonce[2], nonce[3], nonce[4], nonce[5], nonce[6], nonce[7]);
    if (len < 0 || (size_t)len >= capacity)
        return false;
    FILE *in = ph_fopen(source, "rb");
    if (!in)
        return false;
    FILE *file = ph_fopen(temporary, "wbx");
    if (!file) {
        fclose(in);
        return false;
    }
    char buffer[65536];
    size_t count;
    bool ok = true;
    while (ok && (count = fread(buffer, 1, sizeof buffer, in)))
        ok = fwrite(buffer, 1, count, file) == count;
    ok = ok && !ferror(in) && ph_flush_file(file);
    fclose(in);
    if (fclose(file) != 0)
        ok = false;
    if (!ok)
        ph_remove(temporary);
    return ok;
}

bool ph_place_copy_unique(const char *source, const char *folder, const char *name, char *out,
                          size_t capacity)
{
    if (!source || !folder || !name || !*name || !out || !capacity ||
        strcmp(name, ph_path_base(name)) || !strcmp(name, ".") || !strcmp(name, ".."))
        return false;
    out[0] = 0;
    char temporary[1100];
    if (!stage_copy(source, folder, temporary, sizeof temporary))
        return false;
    for (unsigned suffix = 1; suffix < 1000; suffix++) {
        int len = suffix == 1 ? snprintf(out, capacity, "%s/%s", folder, name)
                          : snprintf(out, capacity, "%s/%u-%s", folder, suffix, name);
        if (len < 0 || (size_t)len >= capacity)
            break;
        if (ph_publish_new(temporary, out))
            return true;
        if (!ph_path_exists(out))
            break;
    }
    ph_remove(temporary);
    out[0] = 0;
    return false;
}

#ifdef _WIN32

#define COBJMACROS
#include <objbase.h>
#include <shlobj.h>
#include <shellapi.h>
#include <knownfolders.h>
#include <shobjidl.h>

bool ph_place_move_file(const char *source, const char *folder, const char *target, bool replace)
{
    wchar_t *from = ph_wide(source), *to = ph_wide(target);
    DWORD flags = replace ? MOVEFILE_REPLACE_EXISTING : 0;
    bool moved = from && to && MoveFileExW(from, to, flags);
    if (from && to && !moved && GetLastError() == ERROR_NOT_SAME_DEVICE) {
        char staged[1100];
        if (stage_copy(source, folder, staged, sizeof staged)) {
            wchar_t *copy = ph_wide(staged);
            moved = copy && MoveFileExW(copy, to, flags);
            free(copy);
            if (moved) {
                if (ph_remove(source) != 0)
                    PH_LOGW("photo pull: could not remove the staged original at %s", ph_log_private(source));
            } else {
                ph_remove(staged);
            }
        }
    }
    free(from);
    free(to);
    return moved;
}

static bool known_folder(const KNOWNFOLDERID *id, char *out, size_t cap)
{
    PWSTR wide = NULL;
    bool ok = SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_CREATE, NULL, &wide)) && wide
              && ph_narrow(wide, out, cap);

    CoTaskMemFree(wide);
    return ok;
}

bool ph_place_dir(ph_place place, char *out, size_t cap)
{
    if (!out || cap < 4)
        return false;
    return known_folder(place == PH_PLACE_DOWNLOADS ? &FOLDERID_Downloads : &FOLDERID_Desktop, out,
                        cap);
}

bool ph_place_clipboard_file(char *out, size_t cap)
{
    HANDLE data;
    bool ok = false;

    if (!out || cap < 4 || !IsClipboardFormatAvailable(CF_HDROP) || !OpenClipboard(NULL))
        return false;
    data = GetClipboardData(CF_HDROP);
    if (data) {
        HDROP drop = (HDROP)GlobalLock(data);
        if (drop) {
            wchar_t path[MAX_PATH * 4];
            if (DragQueryFileW(drop, 0xFFFFFFFF, NULL, 0) == 1
                && DragQueryFileW(drop, 0, path, (UINT)(sizeof path / sizeof path[0])) > 0
                && ph_narrow(path, out, cap))
                ok = ph_file_size(out) > 0;
            GlobalUnlock(data);
        }
    }
    CloseClipboard();
    return ok;
}

void ph_place_install_send_to(void)
{
    wchar_t exe[MAX_PATH * 2];
    PWSTR folder = NULL;
    wchar_t link[MAX_PATH * 2];
    IShellLinkW *shell = NULL;
    IPersistFile *file = NULL;
    HRESULT init;
    DWORD n = GetModuleFileNameW(NULL, exe, (DWORD)(sizeof exe / sizeof exe[0]));

    if (!n || n >= sizeof exe / sizeof exe[0])
        return;
    if (FAILED(SHGetKnownFolderPath(&FOLDERID_SendTo, KF_FLAG_CREATE, NULL, &folder)) || !folder)
        return;
    _snwprintf(link, sizeof link / sizeof link[0], L"%ls\\iPhone (Porthole).lnk", folder);
    link[sizeof link / sizeof link[0] - 1] = 0;
    CoTaskMemFree(folder);
    init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    /* Rewritten each start, so a moved Porthole folder still gets the files. */
    if (SUCCEEDED(CoCreateInstance(&CLSID_ShellLink, NULL, CLSCTX_INPROC_SERVER, &IID_IShellLinkW,
                                   (void **)&shell))) {
        IShellLinkW_SetPath(shell, exe);
        IShellLinkW_SetArguments(shell, L"--send");
        IShellLinkW_SetDescription(shell, L"Send to the iPhone connected to Porthole");
        IShellLinkW_SetIconLocation(shell, exe, 0);
        if (SUCCEEDED(IShellLinkW_QueryInterface(shell, &IID_IPersistFile, (void **)&file))) {
            if (FAILED(IPersistFile_Save(file, link, TRUE)))
                PH_LOGW("send: could not add Porthole to Send to");
            IPersistFile_Release(file);
        }
        IShellLinkW_Release(shell);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
}

#else

static bool home_dir(const char *leaf, char *out, size_t cap)
{
    const char *home = getenv("HOME");

    if (!home || !home[0] || snprintf(out, cap, "%s/%s", home, leaf) >= (int)cap)
        return false;
    if (ph_mkdir(out) != 0 && errno != EEXIST)
        return false;
    return true;
}

bool ph_place_dir(ph_place place, char *out, size_t cap)
{
    if (!out || cap < 4)
        return false;
    return home_dir(place == PH_PLACE_DOWNLOADS ? "Downloads" : "Desktop", out, cap);
}

bool ph_place_clipboard_file(char *out, size_t cap)
{
    (void)out;
    (void)cap;
    return false; /* the app reads file:// text from the SDL clipboard instead */
}

void ph_place_install_send_to(void)
{
}

#endif

bool ph_place_is_directory(const char *path)
{
    if (!path || !path[0])
        return false;
#ifdef _WIN32
    wchar_t *wide = ph_wide(path);
    DWORD attr = wide ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
    free(wide);
    return attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat st;
    return stat(path, &st) == 0 && S_ISDIR(st.st_mode);
#endif
}

static bool same_dir(const char *a, const char *b)
{
#ifdef _WIN32
    return _stricmp(a, b) == 0;
#else
    return strcmp(a, b) == 0;
#endif
}

static void trim_slash(char *path)
{
    size_t n = strlen(path);

    while (n > 1 && (path[n - 1] == '/' || path[n - 1] == '\\')) {
        if (n == 3 && path[1] == ':')
            break; /* keep C:\ */
        path[--n] = 0;
    }
}

static bool read_save(char *out, size_t cap)
{
    char path[1100], data[1026];
    if (!ph_config_path("save-dir", path, sizeof path))
        return false;
    FILE *file = ph_fopen(path, "rb");
    if (!file) {
        int fallback = errno == ENOENT ? snprintf(out, cap, "downloads") : -1;
        return fallback > 0 && (size_t)fallback < cap;
    }
    size_t length = fread(data, 1, sizeof data, file);
    bool complete = feof(file) && !ferror(file);
    fclose(file);
    if (!complete)
        return false;
    if (length && data[length - 1] == '\n')
        length--;
    if (length && data[length - 1] == '\r')
        length--;
    if (!length || length >= cap || memchr(data, 0, length) ||
        memchr(data, '\r', length) || memchr(data, '\n', length))
        return false;
    memcpy(out, data, length);
    out[length] = 0;
    return true;
}

bool ph_place_save_dir(char *out, size_t cap)
{
    char line[1024];

    if (!out || cap < 4 || !read_save(line, sizeof line))
        return false;
    if (!strcmp(line, "downloads"))
        return ph_place_dir(PH_PLACE_DOWNLOADS, out, cap);
    if (!strcmp(line, "desktop"))
        return ph_place_dir(PH_PLACE_DESKTOP, out, cap);
    if (!ph_path_absolute(line) || !ph_place_is_directory(line) || strlen(line) >= cap)
        return false;
    snprintf(out, cap, "%s", line);
    return true;
}

bool ph_place_save_label(char *out, size_t cap)
{
    char dir[1024], known[1024];
    const char *base;

    if (!out || cap < 12 || !ph_place_save_dir(dir, sizeof dir))
        return false;
    if (ph_place_dir(PH_PLACE_DOWNLOADS, known, sizeof known) && same_dir(dir, known)) {
        snprintf(out, cap, "Downloads");
        return true;
    }
    if (ph_place_dir(PH_PLACE_DESKTOP, known, sizeof known) && same_dir(dir, known)) {
        snprintf(out, cap, "Desktop");
        return true;
    }
    base = ph_path_base(dir);
    snprintf(out, cap, "%s", base[0] ? base : dir);
    return out[0] != 0;
}

bool ph_place_save_is_custom(void)
{
    char label[64];
    return ph_place_save_label(label, sizeof label) && strcmp(label, "Downloads") != 0;
}

bool ph_place_set_save_dir(const char *dir)
{
    char clean[1024], known[1024];

    if (!dir || !dir[0])
        return ph_config_write_line("save-dir", "downloads");
    if (strlen(dir) >= sizeof clean || strchr(dir, '\n') || strchr(dir, '\r'))
        return false;
    snprintf(clean, sizeof clean, "%s", dir);
    trim_slash(clean);
    if (ph_place_dir(PH_PLACE_DOWNLOADS, known, sizeof known) && same_dir(clean, known))
        return ph_config_write_line("save-dir", "downloads");
    if (ph_place_dir(PH_PLACE_DESKTOP, known, sizeof known) && same_dir(clean, known))
        return ph_config_write_line("save-dir", "desktop");
    if (!ph_path_absolute(clean) || !ph_place_is_directory(clean))
        return false;
    return ph_config_write_line("save-dir", clean);
}

static bool pick_path(char *out, size_t cap, bool folder)
{
    if (!out || cap < 4)
        return false;
#ifdef _WIN32
    {
        IFileOpenDialog *dialog = NULL;
        IShellItem *item = NULL;
        PWSTR wide = NULL;
        DWORD options = 0;
        HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
        bool ok = false;

        if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                       &IID_IFileOpenDialog, (void **)&dialog))) {
            IFileOpenDialog_GetOptions(dialog, &options);
            IFileOpenDialog_SetOptions(dialog, options |
                                                   (folder ? FOS_PICKFOLDERS : FOS_FILEMUSTEXIST) |
                                                   FOS_FORCEFILESYSTEM | FOS_PATHMUSTEXIST);
            IFileOpenDialog_SetTitle(dialog, folder ? L"Receive folder" : L"Select file");
            if (SUCCEEDED(IFileOpenDialog_Show(dialog, NULL)) &&
                SUCCEEDED(IFileOpenDialog_GetResult(dialog, &item)) &&
                SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &wide)) && wide &&
                ph_narrow(wide, out, cap) && (folder ? ph_place_is_directory(out) : ph_file_size(out) >= 0))
                ok = true;
        }
        CoTaskMemFree(wide);
        if (item)
            IShellItem_Release(item);
        if (dialog)
            IFileOpenDialog_Release(dialog);
        if (SUCCEEDED(init))
            CoUninitialize();
        return ok;
    }
#else
    {
        const char *cmd = NULL;
        FILE *pipe;
        char buf[1024];

        if (access("/usr/bin/zenity", X_OK) == 0)
            cmd = !folder ? "zenity --file-selection"
                          : "zenity --file-selection --directory --title=\"Save files from the "
                            "iPhone\" 2>/dev/null";
        else if (access("/usr/bin/kdialog", X_OK) == 0)
            cmd = !folder ? "kdialog --getopenfilename"
                          : "kdialog --getexistingdirectory \"$HOME\" --title \"Save files from "
                            "the iPhone\" 2>/dev/null";
        if (!cmd)
            return false;
        pipe = popen(cmd, "r");
        if (!pipe)
            return false;
        if (!fgets(buf, sizeof buf, pipe)) {
            pclose(pipe);
            return false;
        }
        pclose(pipe);
        buf[strcspn(buf, "\r\n")] = 0;
        if (!buf[0] || strlen(buf) >= cap || (folder ? !ph_place_is_directory(buf) : ph_file_size(buf) < 0))
            return false;
        snprintf(out, cap, "%s", buf);
        return true;
    }
#endif
}

static const char send_key_file[] = "local-send-key";

#ifndef _WIN32
static bool save_send_key(const char *encoded)
{
    char path[1100], temporary[1120];
    if (!ph_config_path(send_key_file, path, sizeof path))
        return false;
    snprintf(temporary, sizeof temporary, "%s.XXXXXX", path);
    /* Set owner-only access at creation so the key is private even during the write. */
    int fd = mkstemp(temporary);
    if (fd < 0)
        return false;
    FILE *file = fdopen(fd, "wb");
    bool ok = file && fprintf(file, "%s\n", encoded) == 45 && ph_flush_file(file);
    if (file)
        ok = fclose(file) == 0 && ok;
    else
        close(fd);
    if (ok && ph_rename(temporary, path) == 0)
        return true;
    ph_remove(temporary);
    return false;
}

static bool load_send_key(char encoded[1024])
{
    char path[1100];
    if (!ph_config_path(send_key_file, path, sizeof path))
        return false;
    int fd = open(path, O_RDONLY | O_CLOEXEC | O_NOFOLLOW | O_NONBLOCK);
    if (fd < 0)
        return false;
    struct stat st;
    bool ok = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() &&
              (st.st_mode & (S_IRWXG | S_IRWXO)) == 0 && st.st_size == 45 &&
              read(fd, encoded, 45) == 45 && encoded[44] == '\n';
    close(fd);
    encoded[44] = 0;
    return ok;
}
#endif

bool ph_place_create_send_key(uint8_t key[PH_PLACE_SEND_KEY_BYTES])
{
    if (RAND_bytes(key, PH_PLACE_SEND_KEY_BYTES) != 1)
        return false;
    char encoded[1024];
#ifdef _WIN32
    DATA_BLOB raw = {PH_PLACE_SEND_KEY_BYTES, key}, wrapped;
    if (!CryptProtectData(&raw, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &wrapped))
        return false;
    DWORD len = sizeof encoded;
    bool ok = CryptBinaryToStringA(wrapped.pbData, wrapped.cbData,
                                   CRYPT_STRING_BASE64 | CRYPT_STRING_NOCRLF, encoded, &len);
    LocalFree(wrapped.pbData);
    if (!ok)
        return false;
    bool saved = ph_config_write_line(send_key_file, encoded);
#else
    EVP_EncodeBlock((unsigned char *)encoded, key, PH_PLACE_SEND_KEY_BYTES);
    bool saved = save_send_key(encoded);
#endif
    OPENSSL_cleanse(encoded, sizeof encoded);
    return saved;
}

static bool read_send_key(uint8_t key[PH_PLACE_SEND_KEY_BYTES])
{
    char encoded[1024];
    bool ok = false;
#ifdef _WIN32
    unsigned char wrapped[768];
    DWORD len = sizeof wrapped;
    if (ph_config_read_line(send_key_file, encoded, sizeof encoded) &&
        CryptStringToBinaryA(encoded, 0, CRYPT_STRING_BASE64, wrapped, &len, NULL, NULL)) {
        DATA_BLOB blob = {len, wrapped}, raw;
        if (CryptUnprotectData(&blob, NULL, NULL, NULL, NULL, CRYPTPROTECT_UI_FORBIDDEN, &raw)) {
            ok = raw.cbData == PH_PLACE_SEND_KEY_BYTES;
            if (ok)
                memcpy(key, raw.pbData, PH_PLACE_SEND_KEY_BYTES);
            OPENSSL_cleanse(raw.pbData, raw.cbData);
            LocalFree(raw.pbData);
        }
    }
#else
    unsigned char raw[33];
    ok = load_send_key(encoded) && strlen(encoded) == 44 && encoded[43] == '=' &&
         EVP_DecodeBlock(raw, (const unsigned char *)encoded, 44) == (int)sizeof raw;
    if (ok)
        memcpy(key, raw, PH_PLACE_SEND_KEY_BYTES);
    OPENSSL_cleanse(raw, sizeof raw);
#endif
    OPENSSL_cleanse(encoded, sizeof encoded);
    return ok;
}

static const char local_send_hello[] = "PORTHOLE-SEND 2 ";

static bool make_send_nonce(char nonce[45])
{
    unsigned char random[32];
    return RAND_bytes(random, sizeof random) == 1 &&
           EVP_EncodeBlock((unsigned char *)nonce, random, sizeof random) == 44;
}

static bool valid_send_nonce(const char *nonce)
{
    return strlen(nonce) == 44 && nonce[43] == '=' &&
           strspn(nonce, "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/") == 43;
}

/* Both proofs include both fresh nonces and use distinct roles. The client
 * authenticates the listener before disclosing the path. */
static bool send_proof(const uint8_t key[PH_PLACE_SEND_KEY_BYTES], const char *role,
                       const char *client, const char *server, const char *path, char out[45])
{
    unsigned char digest[32];
    char message[PH_PLACE_SEND_PATH_BYTES + 128];
    int n = snprintf(message, sizeof message, "Porthole Send 2 %s %s %s %s", role, client,
                     server, path);
    unsigned int len = 0;
    if (n < 0 || (size_t)n >= sizeof message ||
        !HMAC(EVP_sha256(), key, PH_PLACE_SEND_KEY_BYTES, (const unsigned char *)message,
              (size_t)n, digest, &len) || len != sizeof digest)
        return false;
    return EVP_EncodeBlock((unsigned char *)out, digest, sizeof digest) == 44;
}

static bool read_send_line(int fd, char *out, size_t capacity)
{
    uint64_t deadline = ph_metrics_now_ms() + 2000;
    for (size_t i = 0; i < capacity; i++) {
        uint64_t now = ph_metrics_now_ms();
        struct pollfd socket = {.fd = fd, .events = POLLIN};
        if (now >= deadline || ph_poll(&socket, 1, (int)(deadline - now)) <= 0 ||
            recv(fd, out + i, 1, 0) != 1 || !out[i] || out[i] == '\r')
            return false;
        if (out[i] == '\n') {
            out[i] = 0;
            return true;
        }
    }
    return false;
}

bool ph_place_read_send_request(int fd, const uint8_t key[PH_PLACE_SEND_KEY_BYTES], char *path,
                                size_t capacity)
{
    char hello[sizeof local_send_hello + 44], nonce[45], proof[45], challenge[91];
    const size_t prefix = sizeof local_send_hello - 1;
    if (!read_send_line(fd, hello, sizeof hello) ||
        strncmp(hello, local_send_hello, prefix) || !valid_send_nonce(hello + prefix) ||
        !make_send_nonce(nonce) || !send_proof(key, "server", hello + prefix, nonce, "", proof))
        return false;
    snprintf(challenge, sizeof challenge, "%s %s\n", nonce, proof);
    char line[PH_PLACE_SEND_PATH_BYTES + 45];
    if (send(fd, challenge, sizeof challenge - 1, MSG_NOSIGNAL) != sizeof challenge - 1 ||
        !read_send_line(fd, line, sizeof line) ||
        strlen(line) < 46 || line[44] != ' ')
        return false;
    size_t length = strlen(line + 45);
    if (length >= capacity || !send_proof(key, "file", hello + prefix, nonce, line + 45, proof) ||
        CRYPTO_memcmp(line, proof, 44))
        return false;
    memcpy(path, line + 45, length + 1);
    return true;
}

/* One file was queued, refused, or left uncertain by a lost connection. */
static int send_request(int fd, const uint8_t key[PH_PLACE_SEND_KEY_BYTES], const char *path)
{
    char nonce[45], hello[sizeof local_send_hello + 45], challenge[90], proof[45];
    if (!make_send_nonce(nonce))
        return -1;
    int n = snprintf(hello, sizeof hello, "%s%s\n", local_send_hello, nonce);
    if (n < 0 || (size_t)n >= sizeof hello || send(fd, hello, n, MSG_NOSIGNAL) != n ||
        !read_send_line(fd, challenge, sizeof challenge) || strlen(challenge) != 89 ||
        challenge[44] != ' ')
        return -1;
    challenge[44] = 0;
    if (!valid_send_nonce(challenge) || !send_proof(key, "server", nonce, challenge, "", proof) ||
        CRYPTO_memcmp(challenge + 45, proof, 44) ||
        !send_proof(key, "file", nonce, challenge, path, proof))
        return -1;
    char line[PH_PLACE_SEND_PATH_BYTES + 46], reply[8];
    n = snprintf(line, sizeof line, "%s %s\n", proof, path);
    if (n <= 0 || (size_t)n >= sizeof line || send(fd, line, n, MSG_NOSIGNAL) != n ||
        !read_send_line(fd, reply, sizeof reply))
        return -1;
    return !strcmp(reply, "OK") ? 1 : !strcmp(reply, "NO") ? 0 : -1;
}

int ph_place_send_to_running(int count, char **paths)
{
    int taken = 0, fd = -1;
    uint8_t key[PH_PLACE_SEND_KEY_BYTES];
    if (!read_send_key(key))
        return 0;

    for (int i = 0; i < count; i++) {
        if (!paths[i] || !paths[i][0] || strlen(paths[i]) >= PH_PLACE_SEND_PATH_BYTES ||
            strpbrk(paths[i], "\r\n"))
            continue;
        if (fd < 0) {
            struct sockaddr_in addr = {0};
            fd = ph_sock_open();
            if (fd < 0)
                break;
            addr.sin_family = AF_INET;
            addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
            addr.sin_port = htons(PH_PLACE_SEND_PORT);
            if (connect(fd, (struct sockaddr *)&addr, sizeof addr) != 0)
                break; /* Porthole is not running */
            ph_sock_timeout(fd, 5);
        }
        int queued = send_request(fd, key, paths[i]);
        if (queued < 0)
            break; /* reconnecting would pick a new recipient */
        taken += queued;
    }
    ph_sock_close(fd);
    OPENSSL_cleanse(key, sizeof key);
    return taken;
}

static bool full_send_path(const char *path, char out[PH_PLACE_SEND_PATH_BYTES], bool *too_long)
{
#ifdef _WIN32
    wchar_t *wide = ph_wide(path);
    if (!wide)
        return false;
    wchar_t full[PH_PLACE_SEND_PATH_BYTES];
    DWORD n = GetFullPathNameW(wide, PH_PLACE_SEND_PATH_BYTES, full, NULL);
    free(wide);
    if (!n)
        return false;
    if (n >= PH_PLACE_SEND_PATH_BYTES) {
        *too_long = true;
        return false;
    }
    int bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, full, -1, NULL, 0, NULL, NULL);
    if (bytes > PH_PLACE_SEND_PATH_BYTES) {
        *too_long = true;
        return false;
    }
    return bytes > 0 && ph_narrow(full, out, PH_PLACE_SEND_PATH_BYTES);
#else
    char *resolved = realpath(path, NULL);
    if (!resolved) {
        if (errno == ENAMETOOLONG)
            *too_long = true;
        return false;
    }
    size_t n = strlen(resolved);
    bool ok = n < PH_PLACE_SEND_PATH_BYTES;
    if (ok)
        memcpy(out, resolved, n + 1);
    else
        *too_long = true;
    free(resolved);
    return ok;
#endif
}

int ph_place_send_command(int count, char **paths)
{
    if (count <= 0) {
        fputs("Usage: porthole --send FILE...\n", stderr);
        return 2;
    }
    int taken = 0;
    bool too_long = false;
    char **resolved = calloc((size_t)count, sizeof *resolved);
    if (resolved) {
        for (int i = 0; i < count; i++) {
            char full[PH_PLACE_SEND_PATH_BYTES];
            if (full_send_path(paths[i], full, &too_long))
                resolved[i] = strdup(full);
        }
        taken = ph_place_send_to_running(count, resolved);
        for (int i = 0; i < count; i++)
            free(resolved[i]);
        free(resolved);
    }
    if (taken < count) {
        char text[256];
        const char *hint = too_long ? "One or more file paths are too long. Choose a shorter path."
                                   : "Open Porthole on this PC, connect your iPhone, then try again.";
        if (count == 1)
            snprintf(text, sizeof text, "Porthole couldn't send this file.\n\n%s", hint);
        else
            snprintf(text, sizeof text, "Porthole queued %d of %d files.\n\n%s", taken, count, hint);
#ifdef _WIN32
        {
            wchar_t *wide = ph_wide(text);
            MessageBoxW(NULL, wide ? wide : L"Porthole couldn't send the files.", L"Porthole",
                        MB_OK | MB_ICONWARNING);
            free(wide);
        }
#else
        fprintf(stderr, "%s\n", text);
#endif
        return 1;
    }
    return 0;
}

bool ph_place_pick_folder(char *out, size_t cap)
{
    return pick_path(out, cap, true);
}
bool ph_place_pick_file(char *out, size_t cap)
{
    return pick_path(out, cap, false);
}

bool ph_place_reveal(const char *path, bool select_file)
{
    if (!path || !ph_path_absolute(path) || !ph_path_exists(path))
        return false;
#ifdef _WIN32
    wchar_t *wide = ph_wide(path);
    if (!wide)
        return false;
    for (wchar_t *p = wide; *p; p++)
        if (*p == L'/')
            *p = L'\\';
    HRESULT apartment = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    bool ok = false;
    if (select_file) {
        PIDLIST_ABSOLUTE pidl = SUCCEEDED(apartment) || apartment == RPC_E_CHANGED_MODE
                                    ? ILCreateFromPathW(wide) : NULL;
        if (pidl) {
            ok = SUCCEEDED(SHOpenFolderAndSelectItems(pidl, 0, NULL, 0));
            ILFree(pidl);
        }
        if (!ok) {
            wchar_t *separator = wcsrchr(wide, L'\\');
            if (separator) {
                /* Keep the separator for a path at a volume root. */
                separator[1] = L'\0';
                ok = (INT_PTR)ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL) > 32;
            }
        }
    } else {
        ok = (INT_PTR)ShellExecuteW(NULL, L"open", wide, NULL, NULL, SW_SHOWNORMAL) > 32;
    }
    if (SUCCEEDED(apartment))
        CoUninitialize();
    free(wide);
    return ok;
#else
    char directory[1100];
    if (snprintf(directory, sizeof directory, "%s", path) >= (int)sizeof directory)
        return false;
    if (select_file) {
        char *slash = strrchr(directory, '/');
        if (!slash)
            return false;
        if (slash == directory)
            slash[1] = 0;
        else
            *slash = 0;
    }
    pid_t pid = fork();
    if (pid == 0) {
        pid_t opener = fork();
        if (opener < 0)
            _exit(1);
        if (opener == 0) {
            if (select_file) {
                char uri[3400] = "array:string:file://";
                size_t used = strlen(uri);
                for (const unsigned char *c = (const unsigned char *)path; *c; c++) {
                    if ((*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
                        (*c >= '0' && *c <= '9') || strchr("/-._~", *c))
                        uri[used++] = (char)*c;
                    else {
                        snprintf(uri + used, 4, "%%%02X", *c);
                        used += 3;
                    }
                }
                uri[used] = 0;
                pid_t show = fork();
                if (show == 0) {
                    execlp("dbus-send", "dbus-send", "--session", "--print-reply",
                           "--dest=org.freedesktop.FileManager1", "/org/freedesktop/FileManager1",
                           "org.freedesktop.FileManager1.ShowItems", uri, "string:", (char *)NULL);
                    _exit(1);
                }
                int result;
                if (show > 0 && waitpid(show, &result, 0) == show && WIFEXITED(result) &&
                    WEXITSTATUS(result) == 0)
                    _exit(0);
            }
            execlp("xdg-open", "xdg-open", directory, (char *)NULL);
            _exit(1);
        }
        _exit(0);
    }
    int result;
    return pid > 0 && waitpid(pid, &result, 0) == pid && WIFEXITED(result) &&
           WEXITSTATUS(result) == 0;
#endif
}

int ph_place_pick_files(bool (*accept)(void *, const char *), void *user)
{
    if (!accept)
        return 0;
    int sent = 0;
#ifdef _WIN32
    HRESULT init = CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
    IFileOpenDialog *dialog = NULL;
    if (SUCCEEDED(CoCreateInstance(&CLSID_FileOpenDialog, NULL, CLSCTX_INPROC_SERVER,
                                   &IID_IFileOpenDialog, (void **)&dialog))) {
        DWORD options = 0, count = 0;
        IShellItemArray *items = NULL;
        IFileOpenDialog_GetOptions(dialog, &options);
        IFileOpenDialog_SetOptions(dialog, options | FOS_ALLOWMULTISELECT | FOS_FILEMUSTEXIST |
                                               FOS_FORCEFILESYSTEM);
        if (SUCCEEDED(IFileOpenDialog_Show(dialog, NULL)) &&
            SUCCEEDED(IFileOpenDialog_GetResults(dialog, &items))) {
            IShellItemArray_GetCount(items, &count);
            for (DWORD i = 0; i < count; i++) {
                IShellItem *item = NULL;
                PWSTR wide = NULL;
                char path[1024];
                bool ok = false;
                if (SUCCEEDED(IShellItemArray_GetItemAt(items, i, &item))) {
                    if (SUCCEEDED(IShellItem_GetDisplayName(item, SIGDN_FILESYSPATH, &wide)) &&
                        wide && ph_narrow(wide, path, sizeof path))
                        ok = accept(user, path);
                    IShellItem_Release(item);
                    CoTaskMemFree(wide);
                }
                if (!ok)
                    break;
                sent++;
            }
            IShellItemArray_Release(items);
        }
        IFileOpenDialog_Release(dialog);
    }
    if (SUCCEEDED(init))
        CoUninitialize();
#else
    const char *command = access("/usr/bin/zenity", X_OK) == 0
                              ? "zenity --file-selection --multiple --separator='\n'"
                          : access("/usr/bin/kdialog", X_OK) == 0
                              ? "kdialog --getopenfilename --multiple --separate-output"
                              : NULL;
    FILE *pipe = command ? popen(command, "r") : NULL;
    if (pipe) {
        char path[1100];
        while (fgets(path, sizeof path, pipe)) {
            size_t end = strcspn(path, "\r\n");
            if (!path[end])
                break;
            path[end] = 0;
            if (!accept(user, path))
                break;
            sent++;
        }
        pclose(pipe);
    }
#endif
    return sent;
}

bool ph_place_open(const char *path)
{
    if (!path || !path[0])
        return false;
#ifdef _WIN32
    wchar_t *wide = ph_wide(path);
    if (!wide)
        return false;
    for (wchar_t *c = wide; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    SHELLEXECUTEINFOW open = {.cbSize = sizeof open, .fMask = SEE_MASK_FLAG_NO_UI,
                              .lpVerb = L"open", .lpFile = wide, .nShow = SW_SHOWNORMAL};
    bool ok = ShellExecuteExW(&open);
    if (!ok && (GetLastError() == ERROR_NO_ASSOCIATION || (INT_PTR)open.hInstApp == SE_ERR_NOASSOC)) {
        OPENASINFO choose = {.pcszFile = wide, .oaifInFlags = OAIF_EXEC};
        HRESULT result = SHOpenWithDialog(NULL, &choose);
        ok = SUCCEEDED(result) || result == HRESULT_FROM_WIN32(ERROR_CANCELLED);
    }
    free(wide);
    return ok;
#else
    pid_t pid = fork();
    if (pid < 0)
        return false;
    if (pid == 0) {
        if (fork() == 0) {
            setsid();
            for (int fd = 3, max = (int)sysconf(_SC_OPEN_MAX); fd < max && fd < 65536; fd++)
                close(fd);
            execlp("xdg-open", "xdg-open", path, (char *)NULL);
            _exit(127);
        }
        _exit(0);
    }
    while (waitpid(pid, NULL, 0) < 0 && errno == EINTR)
        ;
    return true;
#endif
}
