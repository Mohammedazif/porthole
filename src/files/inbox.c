#include "files/inbox.h"

#include "core/log.h"
#include "files/pull.h"
#include "files/digest.h"
#include "files/places.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

int ph_inbox_parse_hello(const char *line)
{
    int count = -1;
    char extra;

    if (!line || strncmp(line, "PSHR ", 5) || strlen(line) < 8 || line[5] < '1' ||
        line[5] > '4' || line[6] != ' ' || sscanf(line + 7, "%d%c", &count, &extra) != 1 ||
        count < 1 || count > PH_INBOX_MAX_FILES)
        return -1;
    return count;
}

#include "core/sock.h"
#include "core/secure_link.h"
#include "core/metrics.h"
#include "core/upath.h"

#include <errno.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#ifndef _WIN32
#include <dirent.h>
#include <sys/statvfs.h>
#endif

#include <openssl/evp.h>
#include <openssl/rand.h>

#define INBOX_FILE_MAX PH_TRANSFER_MAX_BYTES
/* Unfinished files left behind by earlier transfers may use this much; the
 * file arriving now needs only room on the disk. */
#define INBOX_STAGING_MAX (8ULL * 1024 * 1024 * 1024)
#define INBOX_PAIR_STAGING_MAX (4ULL * 1024 * 1024 * 1024)
#define INBOX_FREE_RESERVE (32ULL * 1024 * 1024)
#define INBOX_PART_MAX_AGE (6 * 60 * 60)
#define INBOX_PLAN_MAX_AGE (7 * 24 * 60 * 60)
#define INBOX_RECEIPT_MAX_AGE (30 * 24 * 60 * 60)
/* A phone that stops sending for this long has gone. */
#define INBOX_IDLE_MS 60000

struct ph_inbox {
    ph_inbox_callbacks cb;
    char dir[512];
    int listen_fd, client_fd;
    pthread_t thread;
    pthread_mutex_t client_lock;
    atomic_bool stop, disconnect;
    atomic_bool cancel; /* the person cancelled the batch arriving now */
    atomic_bool shared; /* the screen is shared: read files at a gentler pace */
    atomic_bool receiving; /* a batch is being served now */
    uint64_t next_batch, active_batch; /* access to the active identity uses client_lock */
    char active_file[33];
    ph_inbox_item item;
};

static void inbox_active_file(ph_inbox *in, const char *id)
{
    pthread_mutex_lock(&in->client_lock);
    snprintf(in->active_file, sizeof in->active_file, "%s", id);
    pthread_mutex_unlock(&in->client_lock);
}

static bool wait_readable(ph_inbox *in, int fd, uint64_t deadline)
{
    while (!atomic_load(&in->stop) && !atomic_load(&in->disconnect) && !atomic_load(&in->cancel)) {
        uint64_t now = ph_metrics_now_ms();
        if (now >= deadline || !ph_tls_authorized())
            break;
        int remaining = (int)(deadline - now);
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int n = ph_tls_pending(fd) ? 1 : ph_poll(&p, 1, remaining > 250 ? 250 : remaining);
        if (n > 0)
            return true;
        if (n < 0 && errno != EINTR)
            break;
    }
    return false;
}

static bool read_line(ph_inbox *in, int fd, char *buf, size_t len)
{
    size_t n = 0;
    uint64_t deadline = ph_metrics_now_ms() + 10000;

    while (n + 1 < len) {
        char c;
        if (!wait_readable(in, fd, deadline) || ph_tls_read_until(fd, &c, 1, deadline) != 1 || !c)
            return false;
        if (c == '\n') {
            if (n && buf[n - 1] == '\r')
                n--;
            buf[n] = 0;
            return true;
        }
        buf[n++] = c;
    }
    return false;
}

static bool send_text(int fd, const char *text)
{
    int len = (int)strlen(text);
    return ph_tls_write(fd, text, len) == len;
}

/* A file name not yet used in folder: IMG_1.JPG, then 2-IMG_1.JPG and so on. */
static bool free_path(const char *folder, const char *name, char *out, size_t len)
{
    if (snprintf(out, len, "%s/%s", folder, name) >= (int)len)
        return false;
    for (int n = 2; ph_path_exists(out); n++) {
        if (n > 999 || snprintf(out, len, "%s/%d-%s", folder, n, name) >= (int)len)
            return false;
    }
    return true;
}

/* `hash`, when given, takes every byte as it arrives: a large file is not
 * read a second time to check it. */
static bool receive_file(ph_inbox *in, int fd, const char *path, unsigned long long size,
                         bool resume, EVP_MD_CTX *hash, uint64_t first_wait_ms)
{
    char chunk[1 << 16];
    FILE *out = ph_fopen(path, resume ? "ab" : "wbx");
    bool ok = out != NULL;
    double next_update = ph_metrics_now_ms() + 200;
    uint64_t idle = first_wait_ms > INBOX_IDLE_MS ? first_wait_ms : INBOX_IDLE_MS;
    double pace_start = 0, paced = 0;
    while (ok && size > 0) {
        /* While the screen is shared, reading slower makes the iPhone send
         * slower too, so the picture and the controls go first. */
        if (atomic_load(&in->shared)) {
            double now = ph_metrics_now_ms();
            if (!pace_start || now - pace_start > 2000) {
                pace_start = now;
                paced = 0;
            }
            double due = paced / 12e6 * 1000 - (now - pace_start);
            if (due > 1) {
                int ms = due > 100 ? 100 : (int)due;
#ifdef _WIN32
                Sleep((DWORD)ms);
#else
                struct timespec pause = {0, ms * 1000000L};
                nanosleep(&pause, NULL);
#endif
            }
        } else {
            pace_start = 0;
        }
        size_t want = size < sizeof chunk ? (size_t)size : sizeof chunk;
        int got;

        if (atomic_load(&in->cancel))
            ok = false;
        else if (!wait_readable(in, fd, ph_metrics_now_ms() + idle))
            ok = false;
        else if ((got = (int)ph_tls_read(fd, chunk, (int)want)) <= 0)
            ok = false;
        else if (fwrite(chunk, 1, (size_t)got, out) != (size_t)got)
            ok = false;
        else if (hash && EVP_DigestUpdate(hash, chunk, (size_t)got) != 1)
            ok = false;
        else {
            idle = INBOX_IDLE_MS;
            paced += got;
            size -= (unsigned long long)got;
            if (resume) {
                in->item.bytes = in->item.total - size;
                double now = ph_metrics_now_ms();
                if (in->cb.item && now >= next_update) {
                    in->cb.item(in->cb.user, &in->item);
                    next_update = now + 200;
                }
            }
        }
    }
    if (out) {
        if (!ph_flush_file(out))
            ok = false;
        if (fclose(out) != 0)
            ok = false;
    }
    if (out && !ok && !resume)
        ph_remove(path);
    return ok;
}

/* A UUID identifies the sender's private, immutable snapshot. The accepted name and
 * length are bound to it before any bytes are written. A receipt survives a lost OK. */
static bool write_line_file(const char *path, const char *line)
{
    char temporary[1200];
    if (snprintf(temporary, sizeof temporary, "%s.tmp", path) >= (int)sizeof temporary)
        return false;
    FILE *f = ph_fopen(temporary, "wb");
    if (!f)
        return false;
    bool ok = fprintf(f, "%s\n", line) > 0 && ph_flush_file(f);
    if (fclose(f) != 0)
        ok = false;
    if (ok && ph_rename(temporary, path) == 0)
        return ph_flush_parent(path);
    ph_remove(temporary);
    return false;
}
static bool read_line_file(const char *path, char *line, size_t length)
{
    FILE *f = ph_fopen(path, "rb");
    if (!f)
        return false;
    bool ok = fgets(line, (int)length, f) != NULL;
    fclose(f);
    if (ok)
        line[strcspn(line, "\r\n")] = 0;
    return ok;
}

/* A previous copy may have stopped before publication. Only its exact scratch
 * name in the recorded destination directory can be removed on retry. */
static bool clear_planned_temporary(const char *plan, const char *scope, const char *id)
{
    char final[1100], temporary[1100], prefix[64];
    FILE *file = ph_fopen(plan, "rb");
    if (!file)
        return !ph_path_exists(plan);
    bool found = fgets(final, sizeof final, file) && fgets(temporary, sizeof temporary, file);
    bool readable = !ferror(file);
    fclose(file);
    if (!found)
        return readable; /* an older plan, or a same-volume placement, has only one line */
    final[strcspn(final, "\r\n")] = 0;
    temporary[strcspn(temporary, "\r\n")] = 0;
    const char *final_name = ph_path_base(final), *temp_name = ph_path_base(temporary);
    size_t parent = (size_t)(final_name - final);
    snprintf(prefix, sizeof prefix, ".porthole-%.12s-%.32s-", scope, id);
    size_t prefix_len = strlen(prefix);
    if (!ph_path_absolute(final) || !ph_path_absolute(temporary) ||
        (size_t)(temp_name - temporary) != parent || memcmp(final, temporary, parent) ||
        strncmp(temp_name, prefix, prefix_len) ||
        strspn(temp_name + prefix_len, "0123456789abcdef") != 16 ||
        strcmp(temp_name + prefix_len + 16, ".download"))
        return false;
    return ph_remove(temporary) == 0 || !ph_path_exists(temporary);
}

/* A same-volume hard link makes a destination-directory scratch file without
 * a second copy or removing the staged name needed to recover after a crash. */
static bool link_received(const char *part, const char *temporary)
{
#ifdef _WIN32
    wchar_t *source = ph_wide(part), *target = ph_wide(temporary);
    bool ok = source && target && CreateHardLinkW(target, source, NULL);
    free(source);
    free(target);
    return ok;
#else
    return link(part, temporary) == 0;
#endif
}

static bool copy_complete(const char *source, const char *target)
{
    FILE *in = ph_fopen(source, "rb");
    if (!in)
        return false;
    FILE *out = ph_fopen(target, "wbx");
    bool ok = out != NULL;
    char buf[65536];
    size_t n;
    while (ok && (n = fread(buf, 1, sizeof buf, in)) > 0)
        ok = fwrite(buf, 1, n, out) == n;
    ok = ok && !ferror(in) && ph_flush_file(out);
    fclose(in);
    if (out && fclose(out) != 0)
        ok = false;
    if (out && !ok)
        ph_remove(target);
    return ok;
}
static bool volume_has_space(const char *folder, uint64_t required)
{
#ifdef _WIN32
    wchar_t *wide = ph_wide(folder);
    ULARGE_INTEGER available;
    bool enough = wide && GetDiskFreeSpaceExW(wide, &available, NULL, NULL) &&
                  available.QuadPart >= required;
    free(wide);
    return enough;
#else
    struct statvfs space;
    return statvfs(folder, &space) == 0 && space.f_frsize &&
           space.f_bavail >= (required + space.f_frsize - 1) / space.f_frsize;
#endif
}

/* Only our private journal filenames match this shape. Never clean the receive folder. */
static void count_staging(const char *folder, const char *name, const char *current,
                          const char *profile, uint64_t *used, uint64_t *pair_used)
{
    if (strncmp(name, "transfer-", 9))
        return;
    size_t scope = strspn(name + 9, "0123456789abcdef");
    const char *suffix = name + 9 + scope;
    if (scope == 64 && *suffix == '-') {
        if (strspn(suffix + 1, "0123456789abcdef") != 32)
            return;
        suffix += 33;
    } else if (scope != 32) {
        return;
    }
    bool partial = !strcmp(suffix, ".part");
    if (!partial && strcmp(suffix, ".saved") && strcmp(suffix, ".info") &&
        strcmp(suffix, ".target") && !strstr(suffix, ".tmp"))
        return;
    char path[1024];
    int n = snprintf(path, sizeof path, "%s/%s", folder, name);
    if (n < 0 || (size_t)n >= sizeof path)
        return;
    if (current && !strcmp(ph_path_base(current), name))
        return;
    time_t modified = ph_file_mtime(path);
    time_t now = time(NULL);
    int age = partial ? INBOX_PART_MAX_AGE :
              !strcmp(suffix, ".saved") || !strcmp(suffix, ".info") ? INBOX_RECEIPT_MAX_AGE :
              INBOX_PLAN_MAX_AGE;
    if (partial) {
        char plan[1024];
        int length = snprintf(plan, sizeof plan, "%.*s.target", (int)strlen(path) - 5, path);
        if (length > 0 && (size_t)length < sizeof plan && ph_path_exists(plan))
            age = INBOX_PLAN_MAX_AGE;
    }
    if (modified > 0 && now > modified && now - modified >= age) {
        if (scope == 64 && !strcmp(suffix, ".target") &&
            !clear_planned_temporary(path, name + 9, suffix - 32))
            return;
        if (ph_remove(path) == 0)
            return;
    }
    long long size = ph_file_size(path);
    if (partial && size > 0) {
        *used += (uint64_t)size;
        if (scope == 64 && !memcmp(name + 9, profile, 64))
            *pair_used += (uint64_t)size;
    }
}

static bool staging_has_space(const char *folder, const char *current, const char *profile,
                              uint64_t size)
{
    uint64_t used = 0, pair_used = 0;
#ifdef _WIN32
    char pattern[1024];
    snprintf(pattern, sizeof pattern, "%s/transfer-*", folder);
    wchar_t *wide = ph_wide(pattern);
    if (!wide)
        return false;
    WIN32_FIND_DATAW item;
    HANDLE scan = FindFirstFileW(wide, &item);
    free(wide);
    if (scan != INVALID_HANDLE_VALUE) {
        do {
            char name[512];
            if (!(item.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) &&
                ph_narrow(item.cFileName, name, sizeof name))
                count_staging(folder, name, current, profile, &used, &pair_used);
        } while (FindNextFileW(scan, &item));
        FindClose(scan);
    } else if (GetLastError() != ERROR_FILE_NOT_FOUND) {
        return false;
    }
#else
    DIR *scan = opendir(folder);
    if (!scan)
        return false;
    struct dirent *item;
    while ((item = readdir(scan)))
        count_staging(folder, item->d_name, current, profile, &used, &pair_used);
    closedir(scan);
#endif
    (void)size; /* the arriving file is checked against free space instead */
    return pair_used <= INBOX_PAIR_STAGING_MAX && used <= INBOX_STAGING_MAX;
}

static bool file_matches(ph_inbox *in, const char *path, const char *hash, uint64_t size)
{
    if (ph_file_size(path) != (long long)size)
        return false;
    FILE *file = ph_fopen(path, "rb");
    if (!file)
        return false;
    char digest[65];
    bool ok = !atomic_load(&in->stop) && ph_file_digest(file, digest, NULL, NULL) &&
              !strcmp(digest, hash);
    fclose(file);
    return ok;
}

/* version 3 names the checksum before the bytes; version 4 sends it after
 * them ("SUM <hex>"), so the iPhone starts at once instead of reading the
 * whole file first. On a resume it first reads again what the PC kept. */
/* Cancelled here: the iPhone hears CANCELLED (read while it still sends,
 * so the line isn't lost to a reset), and what arrived is deleted. A marker
 * keeps a later retry of the same file from starting it again. */
static void cancel_here(ph_inbox *in, int fd, const char *base, const char *name)
{
    char path[700], scratch[1 << 14];
    send_text(fd, "CANCELLED\n");
    uint64_t until = ph_metrics_now_ms() + 2000;
    while (ph_metrics_now_ms() < until) {
        struct pollfd p = {.fd = fd, .events = POLLIN};
        int n = ph_tls_pending(fd) ? 1 : ph_poll(&p, 1, 100);
        if (n < 0 || (n > 0 && ph_tls_read(fd, scratch, (int)sizeof scratch) <= 0))
            break;
    }
    static const char *const ends[] = {".part", ".info", ".target"};
    for (size_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
        snprintf(path, sizeof path, "%s%s", base, ends[i]);
        ph_remove(path);
    }
    snprintf(path, sizeof path, "%s.cancelled", base);
    write_line_file(path, "cancelled");
    PH_LOGI("share: %s: cancelled here; what arrived was deleted", ph_log_private(name));
    in->item.state = PH_INBOX_CANCELED;
    in->item.bytes = 0;
    if (in->cb.item)
        in->cb.item(in->cb.user, &in->item);
}

/* Version 4: "DROP <id>", for a file cancelled on the iPhone. What arrived
 * of it is deleted, so nothing continues it later. */
static bool drop_partial(ph_inbox *in, int fd, const char *line)
{
    char id[33], prefix[65], base[640], path[660], meta[256], name[96] = "";
    unsigned long long size = 0;
    if (strlen(line) != 37)
        return false;
    memcpy(id, line + 5, 33);
    if (strspn(id, "0123456789abcdef") != 32)
        return false;
    if (!in->cb.profile || !in->cb.profile(in->cb.user, ph_tls_ticket(), prefix) ||
        strlen(prefix) != 64 || strspn(prefix, "0123456789abcdef") != 64)
        return false;
    snprintf(base, sizeof base, "%s/transfer-%s-%s", in->dir, prefix, id);
    snprintf(path, sizeof path, "%s.saved", base);
    bool saved = ph_path_exists(path);
    snprintf(path, sizeof path, "%s.info", base);
    /* "<digest> <size> <name>"; version 4 leaves the digest empty. */
    if (read_line_file(path, meta, sizeof meta)) {
        const char *rest = meta[0] == ' ' ? meta + 1 : strchr(meta, ' ');
        if (rest && *rest == ' ')
            rest++;
        if (rest)
            sscanf(rest, "%llu %95[^\n]", &size, name);
    }
    if (!saved) {
        static const char *const ends[] = {".part", ".info", ".target"};
        for (size_t i = 0; i < sizeof ends / sizeof ends[0]; i++) {
            snprintf(path, sizeof path, "%s%s", base, ends[i]);
            ph_remove(path);
        }
        if (name[0]) {
            PH_LOGI("share: %s: cancelled on the iPhone; what arrived was deleted", ph_log_private(name));
            in->item = (ph_inbox_item){.total = size, .state = PH_INBOX_CANCELED};
            memcpy(in->item.id, id, sizeof id);
            snprintf(in->item.name, sizeof in->item.name, "%s", name);
            if (in->cb.item)
                in->cb.item(in->cb.user, &in->item);
        }
    }
    return send_text(fd, "DROPPED\n");
}

static bool receive_resumable(ph_inbox *in, int fd, const char *header, int version)
{
    if (version >= 4 && !strncmp(header, "DROP ", 5))
        return drop_partial(in, fd, header);
    bool verify_digest = version == 3, sum_after = version >= 4;
    char id[33], name[96], meta[256], info[256], location[1024], digest[65] = "";
    char prefix[65], file_header[256];
    const char *file_info = header + 38;
    unsigned long long size = 0;
    if (strncmp(header, "ITEM ", 5) || strlen(header) < 39 || header[37] != ' ')
        return false;
    memcpy(id, header + 5, 32);
    id[32] = 0;
    if (strspn(id, "0123456789abcdef") != 32)
        return false;
    if (verify_digest) {
        if (strlen(file_info) < 67 || file_info[64] != ' ')
            return false;
        memcpy(digest, file_info, 64);
        if (strspn(digest, "0123456789abcdef") != 64)
            return false;
        snprintf(file_header, sizeof file_header, "FILE %s", file_info + 65);
        file_info = file_header;
    }
    if (!ph_pull_parse_file(file_info, INBOX_FILE_MAX, &size, name, sizeof name)) {
        PH_LOGW("share: refused an invalid file description");
        return false;
    }
    if (!in->cb.profile || !in->cb.profile(in->cb.user, ph_tls_ticket(), prefix) ||
        strlen(prefix) != 64 || strspn(prefix, "0123456789abcdef") != 64)
        return false;
    snprintf(meta, sizeof meta, "%s %llu %s", digest, size, name);
    char base[640], part[660], receipt[660], descriptor[660], plan[660];
    snprintf(base, sizeof base, "%s/transfer-%s-%s", in->dir, prefix, id);
    snprintf(part, sizeof part, "%s.part", base);
    snprintf(receipt, sizeof receipt, "%s.saved", base);
    snprintf(descriptor, sizeof descriptor, "%s.info", base);
    snprintf(plan, sizeof plan, "%s.target", base);
    in->item = (ph_inbox_item){.total = size, .batch = in->active_batch, .state = PH_INBOX_RECEIVING};
    memcpy(in->item.id, id, sizeof id);
    memcpy(in->item.digest, digest, sizeof digest);
    snprintf(in->item.name, sizeof in->item.name, "%s", name);
    inbox_active_file(in, id);
    {
        char cancelled[700];
        snprintf(cancelled, sizeof cancelled, "%s.cancelled", base);
        if (ph_path_exists(cancelled)) {
            /* Cancelled here before: the iPhone stops offering it. */
            in->item.state = PH_INBOX_CANCELED;
            send_text(fd, "CANCELLED\n");
            return false;
        }
    }
    bool described = ph_path_exists(descriptor);
    if (described) {
        if (!read_line_file(descriptor, info, sizeof info) || strcmp(info, meta))
            return false;
    }
    if (described && read_line_file(receipt, location, sizeof location)) {
        in->item.state = PH_INBOX_STORED;
        in->item.bytes = size;
        snprintf(in->item.path, sizeof in->item.path, "%s", location);
        if (in->cb.item)
            in->cb.item(in->cb.user, &in->item);
        return send_text(fd, "SAVED\n");
    }
    /* Protect a file whose publication may already have started. */
    time_t modified = ph_file_mtime(part), now = time(NULL);
    if (modified > 0 && now > modified && now - modified >= INBOX_PART_MAX_AGE &&
        !ph_path_exists(plan) && ph_remove(part) != 0)
        return false;
    long long existing = ph_file_size(part);
    unsigned long long offset = existing < 0 ? 0 : (unsigned long long)existing;
    if (offset > size) {
        PH_LOGW("share: %s: %llu bytes kept, more than the %llu announced", ph_log_private(name), offset, size);
        return false;
    }
    if (!staging_has_space(in->dir, part, prefix, size) ||
        !volume_has_space(in->dir, size - offset + INBOX_FREE_RESERVE)) {
        PH_LOGW("share: %s (%llu bytes): not enough space on this PC", ph_log_private(name), size);
        snprintf(in->item.message, sizeof in->item.message,
                 "Receive storage limit reached. Free space and retry from your iPhone.");
        return false;
    }
    if (!described && !write_line_file(descriptor, meta))
        return false;
    /* The checksum runs as the bytes arrive; on a resume it first takes in
     * what was kept, read once. */
    EVP_MD_CTX *hash = verify_digest || sum_after ? EVP_MD_CTX_new() : NULL;
    bool hashing = !(verify_digest || sum_after) || (hash && EVP_DigestInit_ex(hash, EVP_sha256(), NULL) == 1);
    if (hashing && hash && offset) {
        FILE *kept = ph_fopen(part, "rb");
        char chunk[1 << 16];
        unsigned long long left = offset;
        hashing = kept != NULL;
        while (hashing && left) {
            size_t n = fread(chunk, 1, left < sizeof chunk ? (size_t)left : sizeof chunk, kept);
            hashing = n > 0 && EVP_DigestUpdate(hash, chunk, n) == 1;
            left -= n;
        }
        if (kept)
            fclose(kept);
    }
    if (!hashing) {
        EVP_MD_CTX_free(hash);
        return false;
    }
    if (offset)
        PH_LOGI("share: %s (%llu bytes): continuing from %llu", ph_log_private(name), size, offset);
    else
        PH_LOGI("share: %s (%llu bytes): receiving", ph_log_private(name), size);
    snprintf(info, sizeof info, "OFFSET %llu\n", offset);
    in->item.bytes = offset;
    if (in->cb.item)
        in->cb.item(in->cb.user, &in->item);
    /* Version 4: the iPhone reads again what the PC kept before it sends on;
     * from Photos or iCloud that can take a while. */
    uint64_t first_wait = sum_after && offset ? 60000 + offset / 5000 : 0;
    if (first_wait > 3600000)
        first_wait = 3600000;
    if (!send_text(fd, info) || !receive_file(in, fd, part, size - offset, true, hash, first_wait)) {
        EVP_MD_CTX_free(hash);
        if (atomic_load(&in->cancel)) {
            cancel_here(in, fd, base, name);
            return false;
        }
        long long kept = ph_file_size(part);
        PH_LOGW("share: %s: the iPhone stopped sending at %lld of %llu bytes (kept, it continues from there)",
                ph_log_private(name), kept, size);
        return false;
    }
    if (sum_after) {
        char said[80];
        if (!read_line(in, fd, said, sizeof said) || strncmp(said, "SUM ", 4) || strlen(said) != 68 ||
            strspn(said + 4, "0123456789abcdef") != 64) {
            EVP_MD_CTX_free(hash);
            if (atomic_load(&in->cancel)) {
                cancel_here(in, fd, base, name);
                return false;
            }
            PH_LOGW("share: %s: the iPhone didn't send its checksum (kept, it continues from there)", ph_log_private(name));
            return false;
        }
        memcpy(digest, said + 4, 65);
        memcpy(in->item.digest, digest, sizeof digest);
        verify_digest = true;
    }
    if (verify_digest) {
        unsigned char sum[EVP_MAX_MD_SIZE];
        unsigned int sum_len = 0;
        char hex[65];
        bool done = EVP_DigestFinal_ex(hash, sum, &sum_len) == 1 && sum_len == 32;
        EVP_MD_CTX_free(hash);
        for (unsigned int i = 0; done && i < 32; i++)
            snprintf(hex + i * 2, 3, "%02x", sum[i]);
        if (!done || strcmp(hex, digest)) {
            ph_remove(part);
            in->item.bytes = 0;
            PH_LOGW("share: %s: the received file doesn't match the iPhone's checksum; removed", ph_log_private(name));
            snprintf(in->item.message, sizeof in->item.message,
                     "File integrity check failed. Retry from your iPhone.");
            return false;
        }
    }
    char folder[1024], temporary[1100];
    if (!ph_place_save_dir(folder, sizeof folder)) {
        snprintf(in->item.message, sizeof in->item.message,
                 "Receive folder unavailable. Choose a folder and retry from your iPhone.");
        return false;
    }
    bool planned = read_line_file(plan, location, sizeof location);
    if (planned && !clear_planned_temporary(plan, prefix, id))
        return false;
    /* The private journal is written before publication. If publication succeeded
     * before a crash, comparing the saved bytes avoids publishing a second copy. */
    bool published = false;
    if (planned && verify_digest)
        published = file_matches(in, location, digest, size);
    if (planned && !verify_digest && ph_file_size(location) == (long long)size) {
        FILE *a = ph_fopen(part, "rb"), *b = ph_fopen(location, "rb");
        char x[16384], y[16384];
        published = a && b;
        while (published) {
            size_t n = fread(x, 1, sizeof x, a);
            if (fread(y, 1, n, b) != n || memcmp(x, y, n)) {
                published = false;
                break;
            }
            if (n < sizeof x) {
                published = !ferror(a) && !ferror(b);
                break;
            }
        }
        if (a)
            fclose(a);
        if (b)
            fclose(b);
    }
    if (!published) {
        if (atomic_load(&in->cancel)) {
            cancel_here(in, fd, base, name);
            return false;
        }
        unsigned char nonce[8];
        if (!ph_tls_authorized() || !free_path(folder, name, location, sizeof location) ||
            RAND_bytes(nonce, sizeof nonce) != 1)
            return false;
        char tag[17], publication[2200];
        for (size_t i = 0; i < sizeof nonce; i++)
            snprintf(tag + 2 * i, 3, "%02x", nonce[i]);
        int n = snprintf(temporary, sizeof temporary, "%s/.porthole-%.12s-%s-%s.download",
                         folder, prefix, id, tag);
        if (n < 0 || (size_t)n >= sizeof temporary)
            return false;
        n = snprintf(publication, sizeof publication, "%s\n%s", location, temporary);
        if (n < 0 || (size_t)n >= sizeof publication || !write_line_file(plan, publication))
            return false;
        if (!link_received(part, temporary)) {
            if (!volume_has_space(folder, size + INBOX_FREE_RESERVE)) {
                snprintf(in->item.message, sizeof in->item.message,
                         "Receive folder storage is full. Free space or choose another folder.");
                return false;
            }
            if (!copy_complete(part, temporary)) {
                PH_LOGW("share: %s: could not write it into the receive folder", ph_log_private(name));
                return false;
            }
        }
        if (atomic_load(&in->cancel) || !ph_tls_authorized() || !ph_publish_new(temporary, location)) {
            ph_remove(temporary);
            if (atomic_load(&in->cancel))
                cancel_here(in, fd, base, name);
            return false;
        }
    }
    if (!ph_tls_authorized() || !ph_flush_parent(location) || !write_line_file(receipt, location))
        return false;
    ph_remove(part);
    ph_remove(plan);
    in->item.state = PH_INBOX_STORED;
    snprintf(in->item.path, sizeof in->item.path, "%s", location);
    if (in->cb.item)
        in->cb.item(in->cb.user, &in->item);
    if (in->cb.saved)
        in->cb.saved(in->cb.user, location);
    PH_LOGI("share: %s (%llu bytes) saved", ph_log_private(name), size);
    return send_text(fd, "OK\n");
}

static bool can_write_folder(const char *folder)
{
    char probe[1100];
    unsigned char nonce[8];
    if (RAND_bytes(nonce, sizeof nonce) != 1)
        return false;
    int n = snprintf(probe, sizeof probe, "%s/.porthole-%02x%02x%02x%02x%02x%02x%02x%02x.check",
                     folder, nonce[0], nonce[1], nonce[2], nonce[3], nonce[4], nonce[5], nonce[6], nonce[7]);
    if (n < 0 || (size_t)n >= sizeof probe)
        return false;
    FILE *file = ph_fopen(probe, "wbx");
    if (!file)
        return false;
    bool written = fputc('\n', file) != EOF && ph_flush_file(file);
    bool closed = fclose(file) == 0;
    return ph_remove(probe) == 0 && written && closed;
}

ph_inbox_folder ph_inbox_folder_ready(const ph_inbox *in)
{
    char folder[1024];
    if (!in || !ph_place_save_dir(folder, sizeof folder) || !ph_place_is_directory(in->dir))
        return PH_INBOX_FOLDER_UNAVAILABLE;
    if (!volume_has_space(folder, INBOX_FREE_RESERVE) || !volume_has_space(in->dir, INBOX_FREE_RESERVE))
        return PH_INBOX_FOLDER_FULL;
    return can_write_folder(folder) && can_write_folder(in->dir)
               ? PH_INBOX_FOLDER_OK : PH_INBOX_FOLDER_UNAVAILABLE;
}

bool ph_inbox_parse_probe(const char *line, char id[17])
{
    char word[17], extra;
    if (!line || strncmp(line, "PROBE 1 ", 8) || sscanf(line + 8, "%16s%c", word, &extra) != 1 ||
        strlen(word) != 16 || strspn(word, "0123456789abcdef") != 16)
        return false;
    memcpy(id, word, 17);
    return true;
}

/* Connection check: answers whether a file could be saved now. Nothing is stored. */
static void answer_probe(ph_inbox *in, int fd, const char *id, const char *address)
{
    char reply[64];
    ph_inbox_folder folder = ph_inbox_folder_ready(in);
    if (folder == PH_INBOX_FOLDER_OK)
        snprintf(reply, sizeof reply, "READY %s\n", id);
    else
        snprintf(reply, sizeof reply, "NOTREADY %s %s\n", id,
                 folder == PH_INBOX_FOLDER_FULL ? "space" : "folder");
    /* Noted before the answer, so whoever hears READY can rely on it. */
    if (in->cb.probe)
        in->cb.probe(in->cb.user, id, folder);
    send_text(fd, reply);
    PH_LOGI("share: connection check from %s: %s", address,
            folder == PH_INBOX_FOLDER_OK ? "ready" : folder == PH_INBOX_FOLDER_FULL
                                                         ? "receive folder full"
                                                         : "receive folder unavailable");
}

static void serve(ph_inbox *in, int fd, const char *address)
{
    char line[352], path[1024], name[96];
    char *paths = NULL;
    size_t used = 0, cap = 0;
    int total, done = 0;
    unsigned long long size;

    atomic_store(&in->cancel, false);
    if (!read_line(in, fd, line, sizeof line)) {
        PH_LOGW("share: %s did not say hello", address);
        return;
    }
    if (!strcmp(line, "REVOKE 1")) {
        atomic_store(&in->receiving, false);
        const char *ticket = ph_tls_ticket();
        bool taken = ticket && in->cb.revoke && in->cb.revoke(in->cb.user, ticket);
        send_text(fd, taken ? "REVOKED\n" : "NO\n");
        PH_LOGI("share: %s asked this PC to forget its pairing%s", address, taken ? "" : " (refused)");
        return;
    }
    char probe[17];
    if (ph_inbox_parse_probe(line, probe)) {
        atomic_store(&in->receiving, false); /* a check is not a transfer */
        answer_probe(in, fd, probe, address);
        return;
    }
    if ((total = ph_inbox_parse_hello(line)) < 0) {
        PH_LOGW("share: %s did not say hello", address);
        return;
    }
    if (ph_mkdir(in->dir) != 0 && errno != EEXIST)
        return;
    pthread_mutex_lock(&in->client_lock);
    uint64_t batch = ++in->next_batch;
    in->active_batch = batch;
    atomic_store(&in->receiving, true);
    pthread_mutex_unlock(&in->client_lock);
    if (line[5] >= '2' && line[5] <= '4') {
        int version = line[5] - '0';
        memset(&in->item, 0, sizeof in->item);
        if (in->cb.progress)
            in->cb.progress(in->cb.user, batch, 0, total);
        while (done < total && read_line(in, fd, line, sizeof line)) {
            bool saved = receive_resumable(in, fd, line, version);
            inbox_active_file(in, "");
            if (!saved)
                break;
            done++;
            memset(&in->item, 0, sizeof in->item);
            if (in->cb.progress)
                in->cb.progress(in->cb.user, batch, done, total);
        }
        if (done == total && read_line(in, fd, line, sizeof line) && !strcmp(line, "DONE"))
            send_text(fd, "BYE\n");
        if (done < total) {
            if (in->item.id[0] && in->item.state != PH_INBOX_STORED && in->item.state != PH_INBOX_CANCELED) {
                in->item.state = PH_INBOX_INTERRUPTED;
                if (!in->item.message[0])
                    snprintf(in->item.message, sizeof in->item.message, "%s",
                             errno == ENOSPC
                                 ? "Storage full. Free space and retry from your iPhone."
                                 : "Transfer interrupted. Retry from your iPhone.");
                if (in->cb.item)
                    in->cb.item(in->cb.user, &in->item);
            }
            send_text(fd, "ERROR\n");
            if (in->cb.progress && (!in->cb.item || !in->item.id[0]))
                in->cb.progress(in->cb.user, batch, -1, total);
        }
        return;
    }
    char folder[1024];
    if (!ph_place_save_dir(folder, sizeof folder))
        return;
    if (in->cb.progress)
        in->cb.progress(in->cb.user, batch, 0, total);
    while (done < total && read_line(in, fd, line, sizeof line)) {
        if (!ph_pull_parse_file(line, INBOX_FILE_MAX, &size, name, sizeof name) ||
            !volume_has_space(in->dir, size + INBOX_FREE_RESERVE) ||
            !volume_has_space(folder, size + INBOX_FREE_RESERVE))
            break;
        unsigned char nonce[16];
        if (RAND_bytes(nonce, sizeof nonce) != 1)
            break;
        ph_inbox_item item = {.total = size, .bytes = size, .batch = batch, .state = PH_INBOX_STORED};
        for (size_t i = 0; i < sizeof nonce; i++)
            snprintf(item.id + i * 2, 3, "%02x", nonce[i]);
        char staged[640];
        snprintf(staged, sizeof staged, "%s/transfer-%s.part", in->dir, item.id);
        if (!receive_file(in, fd, staged, size, false, NULL, 0))
            break;
        bool saved = ph_tls_authorized() &&
                     ph_place_copy_unique(staged, folder, name, path, sizeof path);
        ph_remove(staged);
        if (!saved)
            break;
        done++;
        if (in->cb.item) {
            snprintf(item.name, sizeof item.name, "%s", name);
            snprintf(item.path, sizeof item.path, "%s", path);
            in->cb.item(in->cb.user, &item);
        }
        if (in->cb.saved)
            in->cb.saved(in->cb.user, path);
        if (in->cb.received) {
            if (used + strlen(path) + 2 > cap) {
                size_t want = (cap ? cap * 2 : 4096) + strlen(path);
                char *grown = realloc(paths, want);
                if (!grown)
                    break;
                paths = grown;
                cap = want;
            }
            used += (size_t)sprintf(paths + used, "%s%s", used ? "\n" : "", path);
        }
        if (!send_text(fd, "OK\n"))
            break;
        if (in->cb.progress)
            in->cb.progress(in->cb.user, batch, done, total);
    }
    if (done == total && read_line(in, fd, line, sizeof line) && !strcmp(line, "DONE"))
        send_text(fd, "BYE\n");
    if (paths && in->cb.received)
        in->cb.received(in->cb.user, paths, done);
    if (done < total) {
        send_text(fd, "ERROR\n");
        if (in->cb.progress)
            in->cb.progress(in->cb.user, batch, -1, total);
    }
    free(paths);
}

static void *inbox_main(void *arg)
{
    ph_inbox *in = arg;
    const char no_profile[65] = {0};
    staging_has_space(in->dir, NULL, no_profile, 0);

    while (!atomic_load(&in->stop)) {
        struct pollfd p = {.fd = in->listen_fd, .events = POLLIN};
        struct sockaddr_in peer;
        char address[INET_ADDRSTRLEN] = "";
        int fd;

        if (ph_poll(&p, 1, 250) <= 0)
            continue;
        fd = ph_sock_accept(in->listen_fd, &peer);
        if (fd < 0)
            continue;
        inet_ntop(AF_INET, &peer.sin_addr, address, sizeof address);
        pthread_mutex_lock(&in->client_lock);
        if (atomic_load(&in->stop)) {
            pthread_mutex_unlock(&in->client_lock);
            ph_sock_close(fd);
            break;
        }
        in->client_fd = fd;
        atomic_store(&in->disconnect, false);
        pthread_mutex_unlock(&in->client_lock);
        if (in->cb.allow && !in->cb.allow(in->cb.user, address)) {
            PH_LOGW("share: refused %s (open the Porthole app on that iPhone first)", address);
        } else {
            ph_sock_nodelay(fd);
            if (ph_tls_accept(fd) && ph_tls_authorize(fd, in->cb.authorize, in->cb.user))
                serve(in, fd, address);
            ph_tls_end();
        }
        pthread_mutex_lock(&in->client_lock);
        in->active_batch = 0;
        in->active_file[0] = 0;
        atomic_store(&in->receiving, false);
        in->client_fd = -1;
        ph_sock_close(fd);
        pthread_mutex_unlock(&in->client_lock);
    }
    return NULL;
}

ph_inbox *ph_inbox_start(const char *dir, const ph_inbox_callbacks *callbacks)
{
    ph_inbox *in = calloc(1, sizeof *in);

    if (!in || !callbacks || !dir || !dir[0])
        goto fail;
    in->cb = *callbacks;
    snprintf(in->dir, sizeof in->dir, "%s", dir);
    in->listen_fd = ph_sock_listen(PH_INBOX_PORT, false, 2);
    if (in->listen_fd < 0) {
        PH_LOGW("share: port %d is unavailable", PH_INBOX_PORT);
        goto fail;
    }
    atomic_init(&in->stop, false);
    atomic_init(&in->disconnect, false);
    atomic_init(&in->cancel, false);
    atomic_init(&in->shared, false);
    atomic_init(&in->receiving, false);
    pthread_mutex_init(&in->client_lock, NULL);
    in->client_fd = -1;
    if (pthread_create(&in->thread, NULL, inbox_main, in) != 0) {
        pthread_mutex_destroy(&in->client_lock);
        ph_sock_close(in->listen_fd);
        goto fail;
    }
    PH_LOGI("share: listening on port %d", PH_INBOX_PORT);
    return in;
fail:
    free(in);
    return NULL;
}

void ph_inbox_stop(ph_inbox *in)
{
    if (!in)
        return;
    atomic_store(&in->stop, true);
    ph_inbox_disconnect(in);
    shutdown(in->listen_fd, SHUT_RDWR);
    pthread_join(in->thread, NULL);
    ph_sock_close(in->listen_fd);
    pthread_mutex_destroy(&in->client_lock);
    free(in);
}

void ph_inbox_screen_shared(ph_inbox *in, bool shared)
{
    if (in)
        atomic_store(&in->shared, shared);
}

uint64_t ph_inbox_active_batch(ph_inbox *in)
{
    if (!in)
        return 0;
    pthread_mutex_lock(&in->client_lock);
    uint64_t batch = in->active_batch;
    pthread_mutex_unlock(&in->client_lock);
    return batch;
}

bool ph_inbox_cancel_batch(ph_inbox *in, uint64_t batch, const char *file_id)
{
    if (!in || !batch)
        return false;
    pthread_mutex_lock(&in->client_lock);
    bool current = in->active_batch == batch &&
                   (!file_id || (in->active_file[0] && !strcmp(in->active_file, file_id)));
    if (current)
        atomic_store(&in->cancel, true);
    pthread_mutex_unlock(&in->client_lock);
    return current;
}

void ph_inbox_disconnect(ph_inbox *in)
{
    if (!in)
        return;
    pthread_mutex_lock(&in->client_lock);
    atomic_store(&in->disconnect, true);
    if (in->client_fd >= 0)
        shutdown(in->client_fd, SHUT_RDWR);
    pthread_mutex_unlock(&in->client_lock);
}

bool ph_inbox_receiving(ph_inbox *in)
{
    return in && atomic_load(&in->receiving);
}
