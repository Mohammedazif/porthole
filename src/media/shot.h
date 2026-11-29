#ifndef PORTHOLE_MEDIA_SHOT_H
#define PORTHOLE_MEDIA_SHOT_H

#include <stddef.h>
#include <stdint.h>

struct AVFrame;

/* One YUV 4:2:0 picture (YUV420P or YUVJ420P) to a PNG file. 0 on success, -1 on error. */
int ph_shot_write_png(const struct AVFrame *frame, const char *path);

/* Writes the even-aligned rectangle of that picture. */
int ph_shot_write_png_rect(const struct AVFrame *frame, int x, int y, int w, int h,
                           const char *path);

/* The largest rectangle encoded in memory (a 4K frame). */
#define PH_SHOT_MAX_PIXELS (4096u * 4096u)

/* The even-aligned rectangle as PNG bytes in memory; nothing touches the disk.
 * 0 on success; the caller frees *out with free(). */
int ph_shot_png_rect(const struct AVFrame *frame, int x, int y, int w, int h, uint8_t **out,
                     size_t *len);

#endif
