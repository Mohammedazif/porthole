#ifndef PH_FILES_THUMBS_H
#define PH_FILES_THUMBS_H

#include <stdbool.h>
#include <stdint.h>

/* Pictures of files for File history: the thumbnail Windows shows in File
 * Explorer (a photo, a video's frame, a document's first page), or a frame
 * FFmpeg decodes elsewhere, plus what the details pane lists. Made on one
 * background thread; ask again on the next frame until it is done. */

typedef enum ph_thumb_kind {
    PH_THUMB_OTHER,
    PH_THUMB_IMAGE,
    PH_THUMB_VIDEO,
    PH_THUMB_AUDIO
} ph_thumb_kind;

typedef struct ph_thumb {
    bool done;           /* finished, with or without a picture */
    int width, height;   /* picture pixels; 0 when the file has none */
    uint8_t *rgba;       /* malloc'd, width * height * 4; the caller frees it */
    ph_thumb_kind kind;
    int media_width, media_height; /* the image's or video's own size, 0 if unknown */
    double duration;     /* seconds, for video and audio; 0 otherwise */
} ph_thumb;

void ph_thumbs_start(void);
void ph_thumbs_stop(void);

/* A picture of path at most side pixels on its longer edge. Returns true and
 * hands over the result once ready (out->rgba then belongs to the caller);
 * returns false and queues the work while it is not. */
bool ph_thumbs_take(const char *path, int side, ph_thumb *out);

/* True once after any result became ready, so the window can redraw. */
bool ph_thumbs_changed(void);

/* What it is, from its name: for the badge and the details pane. */
ph_thumb_kind ph_thumbs_kind_of(const char *name);

#endif
