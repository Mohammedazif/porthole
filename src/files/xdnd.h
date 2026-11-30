#ifndef PORTHOLE_FILES_XDND_H
#define PORTHOLE_FILES_XDND_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <SDL.h>

/* Offers local files to the window under the cursor: one path, or several, one per
 * line. The path can be replaced until the button goes up, which is when the other
 * window reads it. */
bool ph_xdnd_begin(SDL_Window *window, const char *path);
void ph_xdnd_set_path(const char *path);
void ph_xdnd_motion(int root_x, int root_y);
/* True when another window accepted the file and will read it. */
bool ph_xdnd_drop(void);
void ph_xdnd_cancel(void);
bool ph_xdnd_busy(void);
void ph_xdnd_syswm(const void *msg);

/* Title of the other window under the cursor. False while the pointer is still
 * over this app, or when no window there accepts a dropped file. */
bool ph_xdnd_place(SDL_Window *window, int root_x, int root_y, char *buf, size_t n);
/* True over the Windows Desktop itself, for a file that arrived after release. */
bool ph_xdnd_over_desktop(int root_x, int root_y);
/* A window that follows the cursor and must not hide the drop target. */
void ph_xdnd_skip(SDL_Window *window);
/* Puts the files (one per line) on the clipboard as files, to paste into any
 * app with Ctrl+V. Windows only; false elsewhere. */
bool ph_xdnd_copy_files(const char *paths);
/* The picture Windows drags under the pointer (Porthole's card): 32-bit
 * pixels, B, G, R, A in memory, top row first. Copied; NULL clears it. */
void ph_xdnd_set_image(const uint32_t *pixels, int w, int h);
/* Drags a file that's already here, at once (the button is down): to any
 * folder or app. True when it was dropped somewhere. Windows only. */
bool ph_xdnd_drag_now(SDL_Window *window, const char *path);

#endif
