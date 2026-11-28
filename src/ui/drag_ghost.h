#ifndef PORTHOLE_UI_DRAG_GHOST_H
#define PORTHOLE_UI_DRAG_GHOST_H

/* A small copy of one photo that follows the cursor while it is dragged out. */

#include <stdbool.h>
#include <stdint.h>

#include <SDL.h>

#include "video/crop.h"

struct AVFrame;

typedef struct ph_drag_ghost ph_drag_ghost;

ph_drag_ghost *ph_drag_ghost_create(void);
void ph_drag_ghost_destroy(ph_drag_ghost *g);

bool ph_drag_ghost_show(ph_drag_ghost *g, const struct AVFrame *frame, ph_rect rect);
void ph_drag_ghost_caption(ph_drag_ghost *g, const char *text, bool aimed);
void ph_drag_ghost_move(ph_drag_ghost *g, int root_x, int root_y);
void ph_drag_ghost_hide(ph_drag_ghost *g);
SDL_Window *ph_drag_ghost_window(const ph_drag_ghost *g);
/* The card as it looks with this caption, as 32-bit pixels (B, G, R, A in
 * memory, top row first), for Windows to drag. The caller frees *pixels. */
bool ph_drag_ghost_snapshot(ph_drag_ghost *g, const char *caption, uint32_t **pixels, int *w, int *h);

#endif
