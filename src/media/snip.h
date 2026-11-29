#ifndef PORTHOLE_MEDIA_SNIP_H
#define PORTHOLE_MEDIA_SNIP_H

/* Screen snip: the area chosen on a frozen copy of the iPhone picture.
 *
 * Everything here is in the frozen frame's pixels. `source` is the part of the
 * frame the window showed when the snip opened (the phone screen inside any
 * letterbox or crop). The window maps its own points to frame pixels through
 * the rectangle it draws `source` in, so the selection stays on the same pixels
 * however the window is resized or scaled. */

#include <stdbool.h>

#include "video/crop.h"

/* Keyboard steps, in frame pixels. */
#define PH_SNIP_STEP 2
#define PH_SNIP_BIG_STEP 24
/* A press that moves less than this many frame pixels is a click, not a selection. */
#define PH_SNIP_MIN 6

typedef struct ph_snip {
    int frame_w, frame_h;
    ph_rect source;
    ph_rect selection; /* w == 0: nothing chosen yet */
    bool dragging;
    int anchor_x, anchor_y;
    unsigned serial; /* changes with every change of the selection */
} ph_snip;

/* False when the frame or source can't be used. */
bool ph_snip_begin(ph_snip *s, int frame_w, int frame_h, ph_rect source);
bool ph_snip_has_selection(const ph_snip *s);

/* A window point inside `view` (where `source` is drawn) to a frame pixel. Points
 * outside are clamped to the edge; false when view is empty. */
bool ph_snip_frame_point(const ph_snip *s, ph_rect view, double x, double y, int *fx, int *fy);
/* A frame rectangle to where it shows inside `view`. */
ph_rect ph_snip_view_rect(const ph_snip *s, ph_rect view, ph_rect frame_rect);

void ph_snip_press(ph_snip *s, int fx, int fy);
void ph_snip_drag(ph_snip *s, int fx, int fy);
/* Ends a drag. A click (tiny area) clears the selection. */
void ph_snip_release(ph_snip *s, int fx, int fy);

/* Arrow keys: move the selection, or with resize grow and shrink its right and
 * bottom edges. Without a selection, the first key starts one in the middle. */
void ph_snip_nudge(ph_snip *s, int dx, int dy, bool resize);
/* Chooses the whole visible screen. */
void ph_snip_select_all(ph_snip *s);
void ph_snip_clear(ph_snip *s);

/* The selection as the encoder takes it: even x, y, width and height, inside the
 * frame and the source. False without a selection of at least 2 x 2. */
bool ph_snip_crop(const ph_snip *s, ph_rect *out);

#endif
