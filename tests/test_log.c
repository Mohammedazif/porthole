/* The log: file names only in a verbose log, and a log file that stays under
 * its size limit. */
#include "core/log.h"
#include "temp_path.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#ifndef _WIN32
#include <unistd.h>
#endif

/* stderr is the log under test, so failures go to stdout. */
#define CHECK(x) do { if (!(x)) { printf("%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

static long file_size(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f)
        return -1;
    fseek(f, 0, SEEK_END);
    long size = ftell(f);
    fclose(f);
    return size;
}

static bool file_contains(const char *path, const char *text)
{
    static char buffer[1 << 16];
    FILE *f = fopen(path, "rb");
    if (!f)
        return false;
    size_t n = fread(buffer, 1, sizeof buffer - 1, f);
    fclose(f);
    buffer[n] = 0;
    return strstr(buffer, text) != NULL;
}

static void private_names(void)
{
    ph_log_set_level(PH_LOG_INFO);
    CHECK(!strcmp(ph_log_private("C:\\Users\\me\\Holiday.mov"), "[file]"));
    ph_log_set_level(PH_LOG_DEBUG);
    CHECK(!strcmp(ph_log_private("Holiday.mov"), "Holiday.mov"));
    CHECK(!strcmp(ph_log_private(NULL), ""));
    ph_log_set_level(PH_LOG_INFO);
}

/* Past the limit the file starts again, and holds only the newest lines. */
static void file_starts_again(void)
{
    char path[512];
    int fd = ph_test_temp_file(path, sizeof path);
    CHECK(fd >= 0);
    close(fd);
    CHECK(freopen(path, "w", stderr) != NULL);
    setvbuf(stderr, NULL, _IONBF, 0);

    ph_log_limit_file(4096);
    for (int i = 0; i < 300; i++)
        PH_LOGI("line %03d of the size limit test, long enough to fill the file quickly", i);
    fflush(stderr);
    long size = file_size(path);
    CHECK(size > 0 && size <= 4096 + 256);
    CHECK(file_contains(path, "started again"));
    CHECK(file_contains(path, "line 299"));
    CHECK(!file_contains(path, "line 000"));
    ph_log_limit_file(0);
    remove(path);
}

#ifndef _WIN32
/* A log that can't be emptied (here a pipe) keeps what it has and takes no
 * more lines. */
static void full_file_stops(void)
{
    int fds[2];
    CHECK(pipe(fds) == 0);
    CHECK(dup2(fds[1], fileno(stderr)) >= 0);
    close(fds[1]);
    setvbuf(stderr, NULL, _IONBF, 0);

    ph_log_limit_file(2048);
    for (int i = 0; i < 200; i++)
        PH_LOGI("line %03d of the full log test, long enough to pass the limit", i);
    fflush(stderr);
    ph_log_limit_file(0);
    CHECK(freopen("/dev/null", "w", stderr) != NULL);

    static char buffer[1 << 16];
    size_t total = 0;
    ssize_t n;
    while ((n = read(fds[0], buffer + total, sizeof buffer - 1 - total)) > 0)
        total += (size_t)n;
    close(fds[0]);
    buffer[total] = 0;
    CHECK(strstr(buffer, "later messages are not kept"));
    CHECK(!strstr(buffer, "line 199"));
    CHECK(total <= 2048 + 256);
}
#endif

int main(void)
{
    private_names();
    file_starts_again();
#ifndef _WIN32
    full_file_stops();
#endif
    printf("log: all tests passed\n");
    return 0;
}
