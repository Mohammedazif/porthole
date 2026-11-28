#include "files/clip.h"

#include "core/config.h"
#include "core/upath.h"

#include <errno.h>
#include <stdio.h>
#include <time.h>

#include <string.h>

bool ph_clip_header(const char *line, char *kind, size_t *size)
{
    const char *p;
    unsigned long long n = 0;
    size_t max;

    if (!line || !kind || !size || strncmp(line, "CLIP ", 5) != 0)
        return false;
    p = line + 5;
    if ((p[0] != 'T' && p[0] != 'P') || p[1] != ' ')
        return false;
    for (p += 2; *p >= '0' && *p <= '9'; p++) {
        n = n * 10u + (unsigned)(*p - '0');
        if (n > PH_CLIP_IMAGE_MAX)
            return false;
    }
    if (*p != '\0' || n == 0)
        return false;
    max = line[5] == 'T' ? PH_CLIP_TEXT_MAX : PH_CLIP_IMAGE_MAX;
    if (n > max)
        return false;
    *kind = line[5];
    *size = (size_t)n;
    return true;
}

bool ph_clip_save_png(const void *png, size_t len, long long when, char *out, size_t cap)
{
    char dir[700];
    if (!png || !len || !out || !cap || !ph_config_dir(dir, sizeof dir - 16))
        return false;
    strcat(dir, "/clipboard");
    if (ph_mkdir(dir) != 0 && errno != EEXIST)
        return false;
    time_t moment = (time_t)when;
    struct tm local;
#ifdef _WIN32
    if (localtime_s(&local, &moment) != 0)
        return false;
#else
    if (!localtime_r(&moment, &local))
        return false;
#endif
    char name[96];
    strftime(name, sizeof name, "Photo %Y-%m-%d at %H.%M.%S", &local);
    for (int n = 1; n < 100; n++) {
        int used = n == 1 ? snprintf(out, cap, "%s/%s.png", dir, name)
                          : snprintf(out, cap, "%s/%s %d.png", dir, name, n);
        if (used < 0 || (size_t)used >= cap)
            return false;
        long long size = ph_file_size(out);
        if (size == (long long)len)
            return true; /* this photo, saved before */
        if (size >= 0)
            continue; /* another photo copied the same second */
        FILE *file = ph_fopen(out, "wb");
        if (!file)
            return false;
        bool ok = fwrite(png, 1, len, file) == len;
        ok = fclose(file) == 0 && ok;
        if (!ok)
            ph_remove(out);
        return ok;
    }
    return false;
}
