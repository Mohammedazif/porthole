#include "media/ocr.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#include "core/log.h"
#include "core/upath.h"

#ifdef _WIN32
#include <windows.h>
#include <process.h>
#else
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <spawn.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>
extern char **environ;
#endif

struct ph_ocr {
    pthread_t thread;
    uint8_t *png;
    size_t len;
    atomic_bool cancel, finished;
    ph_ocr_state state; /* written by the worker before finished */
    char *text;
};

typedef struct ocr_tool {
    char exe[1024], data[1024]; /* data empty: Tesseract's own default */
} ocr_tool;

static bool is_file(const char *path)
{
#ifdef _WIN32
    wchar_t *wide = ph_wide(path);
    DWORD attributes = wide ? GetFileAttributesW(wide) : INVALID_FILE_ATTRIBUTES;
    free(wide);
    return attributes != INVALID_FILE_ATTRIBUTES && !(attributes & FILE_ATTRIBUTE_DIRECTORY);
#else
    struct stat info;
    return stat(path, &info) == 0 && S_ISREG(info.st_mode);
#endif
}

static bool has_english(const char *dir)
{
    char path[1100];
    return dir[0] && snprintf(path, sizeof path, "%s/eng.traineddata", dir) < (int)sizeof path &&
           is_file(path);
}

static bool find_tool(ocr_tool *tool)
{
    memset(tool, 0, sizeof *tool);
    const char *exe = SDL_getenv("PORTHOLE_TESSERACT");
    if (exe && *exe) {
        if (!is_file(exe) || strlen(exe) >= sizeof tool->exe)
            return false;
        snprintf(tool->exe, sizeof tool->exe, "%s", exe);
        const char *data = SDL_getenv("PORTHOLE_TESSDATA");
        if (data && strlen(data) < sizeof tool->data)
            snprintf(tool->data, sizeof tool->data, "%s", data);
        return true;
    }
    /* Packaged beside porthole: ocr/tesseract and ocr/tessdata. */
    char *base = SDL_GetBasePath();
    if (base) {
#ifdef _WIN32
        snprintf(tool->exe, sizeof tool->exe, "%socr\\tesseract.exe", base);
        snprintf(tool->data, sizeof tool->data, "%socr\\tessdata", base);
#else
        snprintf(tool->exe, sizeof tool->exe, "%socr/tesseract", base);
        snprintf(tool->data, sizeof tool->data, "%socr/tessdata", base);
#endif
        SDL_free(base);
        if (is_file(tool->exe))
            return true;
    }
    memset(tool, 0, sizeof *tool);
#ifndef _WIN32
    /* The distribution's Tesseract, with its own language data. */
    const char *path = SDL_getenv("PATH");
    char dirs[4096];
    snprintf(dirs, sizeof dirs, "%s", path && *path ? path : "/usr/local/bin:/usr/bin:/bin");
    for (char *save = NULL, *dir = strtok_r(dirs, ":", &save); dir; dir = strtok_r(NULL, ":", &save)) {
        if (snprintf(tool->exe, sizeof tool->exe, "%s/tesseract", dir) < (int)sizeof tool->exe &&
            is_file(tool->exe) && access(tool->exe, X_OK) == 0)
            return true;
    }
    tool->exe[0] = 0;
#endif
    return false;
}

bool ph_ocr_available(void)
{
    ocr_tool tool;
    return find_tool(&tool);
}

size_t ph_ocr_tidy(char *text)
{
    size_t in = 0, out = 0, blank = 0;
    bool line_start = true;
    while (text[in]) {
        char c = text[in++];
        if (c == '\f' || c == '\r')
            continue;
        if (c == '\n') {
            while (out && (text[out - 1] == ' ' || text[out - 1] == '\t'))
                out--;
            if (line_start) {
                if (++blank > 1)
                    continue;
            } else {
                blank = 0;
            }
            text[out++] = '\n';
            line_start = true;
            continue;
        }
        if (line_start && out == 0 && (c == ' ' || c == '\t'))
            continue;
        line_start = false;
        text[out++] = c;
    }
    /* No leading or trailing blank lines. */
    while (out && (text[out - 1] == '\n' || text[out - 1] == ' ' || text[out - 1] == '\t'))
        out--;
    text[out] = 0;
    size_t lead = 0;
    while (text[lead] == '\n')
        lead++;
    if (lead)
        memmove(text, text + lead, out - lead + 1);
    return out - lead;
}

/* ---- running Tesseract as a filter: PNG on stdin, text on stdout */

typedef struct output {
    char *data;
    size_t len;
    bool overflow;
} output;

static bool take_output(output *o, const char *bytes, size_t n)
{
    if (o->len + n > PH_OCR_MAX_TEXT) {
        o->overflow = true;
        return false;
    }
    char *grown = realloc(o->data, o->len + n + 1);
    if (!grown)
        return false;
    o->data = grown;
    memcpy(o->data + o->len, bytes, n);
    o->len += n;
    o->data[o->len] = 0;
    return true;
}

#ifdef _WIN32
typedef struct feed {
    HANDLE pipe;
    const uint8_t *data;
    size_t len;
} feed;

static unsigned __stdcall feed_main(void *arg)
{
    feed *f = arg;
    size_t sent = 0;
    while (sent < f->len) {
        DWORD wrote = 0, chunk = (DWORD)(f->len - sent > 65536 ? 65536 : f->len - sent);
        if (!WriteFile(f->pipe, f->data + sent, chunk, &wrote, NULL) || !wrote)
            break;
        sent += wrote;
    }
    CloseHandle(f->pipe);
    return 0;
}

static int run_tool(const ocr_tool *tool, ph_ocr *ocr, output *out, int *exit_code)
{
    HANDLE child_in = NULL, parent_in = NULL, parent_out = NULL, child_out = NULL, child_err = NULL;
    SECURITY_ATTRIBUTES inherit = {sizeof inherit, NULL, TRUE};
    if (!CreatePipe(&child_in, &parent_in, &inherit, 0) || !CreatePipe(&parent_out, &child_out, &inherit, 0))
        goto fail;
    SetHandleInformation(parent_in, HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(parent_out, HANDLE_FLAG_INHERIT, 0);
    child_err = CreateFileW(L"NUL", GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, &inherit,
                            OPEN_EXISTING, 0, NULL);
    if (child_err == INVALID_HANDLE_VALUE) {
        child_err = NULL;
        goto fail;
    }
    char command[3200];
    int n = tool->data[0]
        ? snprintf(command, sizeof command, "\"%s\" stdin stdout -l eng --psm 3 --tessdata-dir \"%s\"",
                   tool->exe, tool->data)
        : snprintf(command, sizeof command, "\"%s\" stdin stdout -l eng --psm 3", tool->exe);
    if (n < 0 || n >= (int)sizeof command)
        goto fail;
    wchar_t *wide = ph_wide(command), *exe = ph_wide(tool->exe);
    STARTUPINFOW startup = {0};
    startup.cb = sizeof startup;
    startup.dwFlags = STARTF_USESTDHANDLES;
    startup.hStdInput = child_in;
    startup.hStdOutput = child_out;
    startup.hStdError = child_err;
    PROCESS_INFORMATION process = {0};
    BOOL started = wide && exe &&
                   CreateProcessW(exe, wide, NULL, NULL, TRUE, CREATE_NO_WINDOW, NULL, NULL, &startup, &process);
    free(wide);
    free(exe);
    CloseHandle(child_in);
    CloseHandle(child_out);
    CloseHandle(child_err);
    child_in = child_out = child_err = NULL;
    if (!started)
        goto fail;
    CloseHandle(process.hThread);
    feed f = {parent_in, ocr->png, ocr->len};
    parent_in = NULL; /* the feeder closes it */
    HANDLE feeder = (HANDLE)_beginthreadex(NULL, 0, feed_main, &f, 0, NULL);
    if (!feeder)
        CloseHandle(f.pipe);
    Uint64 deadline = SDL_GetTicks64() + PH_OCR_TIMEOUT_MS;
    bool stopped = false;
    for (;;) {
        DWORD ready = 0;
        if (PeekNamedPipe(parent_out, NULL, 0, NULL, &ready, NULL) && ready) {
            char chunk[4096];
            DWORD got = 0;
            if (!ReadFile(parent_out, chunk, ready < sizeof chunk ? ready : sizeof chunk, &got, NULL) ||
                !take_output(out, chunk, got)) {
                TerminateProcess(process.hProcess, 1);
                stopped = true;
                break;
            }
            continue;
        }
        if (WaitForSingleObject(process.hProcess, 15) == WAIT_OBJECT_0) {
            /* Drain what is left. */
            while (PeekNamedPipe(parent_out, NULL, 0, NULL, &ready, NULL) && ready) {
                char chunk[4096];
                DWORD got = 0;
                if (!ReadFile(parent_out, chunk, ready < sizeof chunk ? ready : sizeof chunk, &got, NULL) ||
                    !take_output(out, chunk, got))
                    break;
            }
            break;
        }
        if (atomic_load(&ocr->cancel) || SDL_GetTicks64() >= deadline) {
            TerminateProcess(process.hProcess, 1);
            stopped = true;
            break;
        }
    }
    WaitForSingleObject(process.hProcess, 5000);
    DWORD code = 1;
    GetExitCodeProcess(process.hProcess, &code);
    CloseHandle(process.hProcess);
    if (feeder) {
        WaitForSingleObject(feeder, 5000);
        CloseHandle(feeder);
    }
    CloseHandle(parent_out);
    *exit_code = stopped ? -1 : (int)code;
    return 0;
fail:
    if (child_in) CloseHandle(child_in);
    if (parent_in) CloseHandle(parent_in);
    if (parent_out) CloseHandle(parent_out);
    if (child_out) CloseHandle(child_out);
    if (child_err) CloseHandle(child_err);
    return -1;
}
#else
static int run_tool(const ocr_tool *tool, ph_ocr *ocr, output *out, int *exit_code)
{
    int to_child[2] = {-1, -1}, from_child[2] = {-1, -1};
    posix_spawn_file_actions_t actions;
    bool actions_ready = false;
    pid_t pid = -1;
    /* A child that exits early must not kill Porthole with SIGPIPE. */
    sigset_t blocked;
    sigemptyset(&blocked);
    sigaddset(&blocked, SIGPIPE);
    pthread_sigmask(SIG_BLOCK, &blocked, NULL);
    if (pipe(to_child) != 0 || pipe(from_child) != 0)
        goto fail;
    if (posix_spawn_file_actions_init(&actions) != 0)
        goto fail;
    actions_ready = true;
    posix_spawn_file_actions_adddup2(&actions, to_child[0], STDIN_FILENO);
    posix_spawn_file_actions_adddup2(&actions, from_child[1], STDOUT_FILENO);
    posix_spawn_file_actions_addopen(&actions, STDERR_FILENO, "/dev/null", O_WRONLY, 0);
    posix_spawn_file_actions_addclose(&actions, to_child[1]);
    posix_spawn_file_actions_addclose(&actions, from_child[0]);
    char *argv[10];
    int argc = 0;
    argv[argc++] = (char *)tool->exe;
    argv[argc++] = "stdin";
    argv[argc++] = "stdout";
    argv[argc++] = "-l";
    argv[argc++] = "eng";
    argv[argc++] = "--psm";
    argv[argc++] = "3";
    if (tool->data[0]) {
        argv[argc++] = "--tessdata-dir";
        argv[argc++] = (char *)tool->data;
    }
    argv[argc] = NULL;
    if (posix_spawn(&pid, tool->exe, &actions, NULL, argv, environ) != 0) {
        pid = -1;
        goto fail;
    }
    close(to_child[0]);
    close(from_child[1]);
    to_child[0] = from_child[1] = -1;
    fcntl(to_child[1], F_SETFL, fcntl(to_child[1], F_GETFL) | O_NONBLOCK);
    fcntl(from_child[0], F_SETFL, fcntl(from_child[0], F_GETFL) | O_NONBLOCK);
    size_t sent = 0;
    bool stopped = false;
    Uint64 deadline = SDL_GetTicks64() + PH_OCR_TIMEOUT_MS;
    while (from_child[0] >= 0) {
        if (atomic_load(&ocr->cancel) || SDL_GetTicks64() >= deadline || out->overflow) {
            kill(pid, SIGKILL);
            stopped = true;
            break;
        }
        struct pollfd p[2] = {{.fd = from_child[0], .events = POLLIN},
                              {.fd = to_child[1], .events = POLLOUT}};
        int count = to_child[1] >= 0 ? 2 : 1;
        if (poll(p, (nfds_t)count, 25) < 0 && errno != EINTR)
            break;
        if (count == 2 && (p[1].revents & (POLLOUT | POLLERR | POLLHUP))) {
            ssize_t wrote = write(to_child[1], ocr->png + sent, ocr->len - sent);
            if (wrote > 0)
                sent += (size_t)wrote;
            if ((wrote < 0 && errno != EAGAIN && errno != EINTR) || sent == ocr->len) {
                close(to_child[1]);
                to_child[1] = -1;
            }
        }
        if (p[0].revents & (POLLIN | POLLHUP | POLLERR)) {
            char chunk[4096];
            ssize_t got = read(from_child[0], chunk, sizeof chunk);
            if (got > 0) {
                if (!take_output(out, chunk, (size_t)got)) {
                    kill(pid, SIGKILL);
                    stopped = true;
                    break;
                }
            } else if (got == 0 || (errno != EAGAIN && errno != EINTR)) {
                close(from_child[0]);
                from_child[0] = -1;
            }
        }
    }
    int status = 0;
    while (waitpid(pid, &status, 0) < 0 && errno == EINTR) {
    }
    *exit_code = stopped ? -1 : WIFEXITED(status) ? WEXITSTATUS(status) : -1;
    posix_spawn_file_actions_destroy(&actions);
    for (int i = 0; i < 2; i++) {
        if (to_child[i] >= 0) close(to_child[i]);
        if (from_child[i] >= 0) close(from_child[i]);
    }
    return 0;
fail:
    if (actions_ready)
        posix_spawn_file_actions_destroy(&actions);
    for (int i = 0; i < 2; i++) {
        if (to_child[i] >= 0) close(to_child[i]);
        if (from_child[i] >= 0) close(from_child[i]);
    }
    return -1;
}
#endif

static void *ocr_main(void *arg)
{
    ph_ocr *ocr = arg;
    ocr_tool tool;
    output out = {0};
    int code = -1;
    ph_ocr_state state = PH_OCR_FAILED;
    if (find_tool(&tool)) {
        if (tool.data[0] && !has_english(tool.data)) {
            state = PH_OCR_NO_MODEL;
        } else if (run_tool(&tool, ocr, &out, &code) == 0 && code == 0 && !out.overflow) {
            state = PH_OCR_DONE;
            if (!out.data)
                out.data = calloc(1, 1);
            if (out.data)
                ph_ocr_tidy(out.data);
            else
                state = PH_OCR_FAILED;
        } else if (code > 0 && !atomic_load(&ocr->cancel)) {
            /* Tesseract fails at once when the language data is missing. */
            state = PH_OCR_NO_MODEL;
            PH_LOGW("snip: text recognition failed (Tesseract exit %d)", code);
        }
    }
    if (state != PH_OCR_DONE) {
        free(out.data);
        out.data = NULL;
    }
    ocr->text = out.data;
    ocr->state = state;
    /* The picture is no longer needed. */
    free(ocr->png);
    ocr->png = NULL;
    atomic_store(&ocr->finished, true);
    return NULL;
}

ph_ocr *ph_ocr_start(const uint8_t *png, size_t len)
{
    if (!png || !len || len > PH_OCR_MAX_INPUT || !ph_ocr_available())
        return NULL;
    ph_ocr *ocr = calloc(1, sizeof *ocr);
    if (!ocr || !(ocr->png = malloc(len))) {
        free(ocr);
        return NULL;
    }
    memcpy(ocr->png, png, len);
    ocr->len = len;
    ocr->state = PH_OCR_RUNNING;
    if (pthread_create(&ocr->thread, NULL, ocr_main, ocr) != 0) {
        free(ocr->png);
        free(ocr);
        return NULL;
    }
    return ocr;
}

ph_ocr_state ph_ocr_poll(ph_ocr *ocr, char **text)
{
    if (text)
        *text = NULL;
    if (!ocr)
        return PH_OCR_FAILED;
    if (!atomic_load(&ocr->finished))
        return PH_OCR_RUNNING;
    if (text && ocr->state == PH_OCR_DONE) {
        *text = ocr->text;
        ocr->text = NULL;
    }
    return ocr->state;
}

void ph_ocr_cancel(ph_ocr *ocr)
{
    if (!ocr)
        return;
    atomic_store(&ocr->cancel, true);
    pthread_join(ocr->thread, NULL);
    free(ocr->text);
    free(ocr->png);
    free(ocr);
}
