#include "core/log.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdio.h>
#include <stdatomic.h>
#ifdef _WIN32
#include <io.h>
#else
#include <unistd.h>
#endif

#include "core/metrics.h"

static atomic_int g_level = PH_LOG_INFO;
static atomic_llong g_file_limit;    /* 0: no limit */
static atomic_llong g_file_bytes;    /* written since the limit was set or the file emptied */
static atomic_bool g_file_full;      /* at the limit and couldn't be emptied: drop lines */
static atomic_bool g_file_trimming;  /* one thread empties the file at a time */

void ph_log_set_level(ph_log_level level)
{
    atomic_store(&g_level, level);
}

ph_log_level ph_log_get_level(void)
{
    return (ph_log_level)atomic_load(&g_level);
}

const char *ph_log_private(const char *text)
{
    if (ph_log_get_level() > PH_LOG_DEBUG)
        return "[file]";
    return text ? text : "";
}

/* Seconds since the first log call, with millisecond precision. */
static double elapsed_seconds(void)
{
    static atomic_uint_fast64_t start;
    uint64_t now = ph_metrics_now_ms();
    uint_fast64_t unset = 0;
    atomic_compare_exchange_strong(&start, &unset, now);
    uint64_t first = atomic_load(&start);
    return now >= first ? (double)(now - first) / 1000 : 0;
}

void ph_log_limit_file(long long max_bytes)
{
    atomic_store(&g_file_bytes, 0);
    atomic_store(&g_file_full, false);
    atomic_store(&g_file_limit, max_bytes > 0 ? max_bytes : 0);
}

/* Empties the file behind stderr. Holding the stream's lock keeps other
 * threads' lines out until it's done. */
static bool empty_log_file(void)
{
    bool ok;
#ifdef _WIN32
    _lock_file(stderr);
    fflush(stderr);
    ok = _chsize_s(_fileno(stderr), 0) == 0 && fseek(stderr, 0, SEEK_SET) == 0;
    _unlock_file(stderr);
#else
    flockfile(stderr);
    fflush(stderr);
    ok = ftruncate(fileno(stderr), 0) == 0 && fseek(stderr, 0, SEEK_SET) == 0;
    funlockfile(stderr);
#endif
    return ok;
}

static void keep_under_limit(long long limit)
{
    bool idle = false;
    if (!atomic_compare_exchange_strong(&g_file_trimming, &idle, true))
        return;
    if (atomic_load(&g_file_bytes) > limit && !atomic_load(&g_file_full)) {
        if (empty_log_file()) {
            atomic_store(&g_file_bytes, 0);
            int n = fprintf(stderr, "[%9.3f] I log: reached its size limit and started again\n",
                            elapsed_seconds());
            if (n > 0)
                atomic_fetch_add(&g_file_bytes, n);
        } else {
            fprintf(stderr, "[%9.3f] W log: reached its size limit; later messages are not kept\n",
                    elapsed_seconds());
            atomic_store(&g_file_full, true);
        }
    }
    atomic_store(&g_file_trimming, false);
}

void ph_log(ph_log_level level, const char *fmt, ...)
{
    static const char tags[] = {'D', 'I', 'W', 'E'};
    char line[1024];
    int n;
    va_list ap;

    if (level < ph_log_get_level() || level > PH_LOG_ERROR)
        return;

    n = snprintf(line, sizeof line, "[%9.3f] %c ", elapsed_seconds(), tags[level]);
    if (n < 0)
        return;

    va_start(ap, fmt);
    vsnprintf(line + n, sizeof line - (size_t)n, fmt, ap);
    va_end(ap);

    long long limit = atomic_load(&g_file_limit);
    if (limit > 0 && atomic_load(&g_file_full))
        return;
    /* Everything goes to stderr so messages stay in order when output is piped. */
    int written = fprintf(stderr, "%s\n", line);
    if (limit > 0 && written > 0 && atomic_fetch_add(&g_file_bytes, written) + written > limit)
        keep_under_limit(limit);
}
