#ifndef PORTHOLE_CORE_LOG_H
#define PORTHOLE_CORE_LOG_H

/* Minimal leveled logger writing to stderr. Each message is written with a single
 * stdio call, so lines from different threads don't interleave. Timestamps count
 * from the first log call, which should happen on the main thread before worker
 * threads start. All Porthole symbols use the ph_/PH_ prefix to avoid clashing
 * with UxPlay's own logger. */

#if defined(__MINGW32__) && (defined(__GNUC__) || defined(__clang__))
#define PH_PRINTF_FMT(fmt_idx, args_idx) __attribute__((format(gnu_printf, fmt_idx, args_idx)))
#elif defined(__GNUC__) || defined(__clang__)
#define PH_PRINTF_FMT(fmt_idx, args_idx) __attribute__((format(printf, fmt_idx, args_idx)))
#else
#define PH_PRINTF_FMT(fmt_idx, args_idx)
#endif

typedef enum ph_log_level {
    PH_LOG_DEBUG = 0,
    PH_LOG_INFO,
    PH_LOG_WARN,
    PH_LOG_ERROR,
} ph_log_level;

void ph_log_set_level(ph_log_level level);
ph_log_level ph_log_get_level(void);

void ph_log(ph_log_level level, const char *fmt, ...) PH_PRINTF_FMT(2, 3);

/* A file name or path for a log line. Only a verbose (debug) log shows it;
 * otherwise it reads "[file]", so an ordinary log never records what was
 * sent or where it was saved. */
const char *ph_log_private(const char *text);

/* Keeps a log file written through stderr under max_bytes from now on. When a
 * line takes it past the limit, the file starts again from empty; a file that
 * can't be emptied (opened for appending only) keeps what it has and takes no
 * more lines. 0 removes the limit. */
void ph_log_limit_file(long long max_bytes);

#define PH_LOGD(...) ph_log(PH_LOG_DEBUG, __VA_ARGS__)
#define PH_LOGI(...) ph_log(PH_LOG_INFO, __VA_ARGS__)
#define PH_LOGW(...) ph_log(PH_LOG_WARN, __VA_ARGS__)
#define PH_LOGE(...) ph_log(PH_LOG_ERROR, __VA_ARGS__)

#endif
