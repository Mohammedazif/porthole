#ifndef PORTHOLE_UI_THEME_H
#define PORTHOLE_UI_THEME_H

#include <SDL.h>
#include <stdbool.h>

/* Neutral Mint-Y surfaces with Porthole's olive accents. */
typedef struct {
    SDL_Color titlebar, background, surface, raised, border, selected;
    SDL_Color ink, muted, positive;
    SDL_Color accent, accent_text, accent_line, text_selection;
    SDL_Color badge, badge_border;
} ph_theme_colors;

static const ph_theme_colors ph_light_theme = {
    .titlebar = {235, 235, 237, 255},
    .background = {255, 255, 255, 255},
    .surface = {248, 248, 249, 255},
    .raised = {242, 242, 245, 255},
    .border = {205, 205, 212, 255},
    .selected = {232, 232, 236, 255},
    .ink = {24, 27, 21, 255},
    .muted = {83, 92, 78, 255},
    .positive = {59, 88, 44, 255},
    .accent = {185, 199, 138, 255},
    .accent_text = {23, 27, 16, 255},
    .accent_line = {87, 111, 52, 255},
    .text_selection = {218, 227, 195, 255},
    .badge = {232, 238, 220, 255},
    .badge_border = {204, 216, 186, 255},
};

static const ph_theme_colors ph_dark_theme = {
    .titlebar = {34, 34, 38, 255},
    .background = {34, 34, 38, 255},
    .surface = {46, 46, 51, 255},
    .raised = {51, 51, 57, 255},
    .border = {71, 71, 79, 255},
    .selected = {62, 62, 71, 255},
    .ink = {240, 242, 235, 255},
    .muted = {176, 184, 169, 255},
    .positive = {192, 209, 155, 255},
    .accent = {185, 199, 138, 255},
    .accent_text = {23, 27, 16, 255},
    .accent_line = {192, 209, 155, 255},
    .text_selection = {66, 79, 46, 255},
    .badge = {47, 56, 36, 255},
    .badge_border = {62, 73, 52, 255},
};

static inline const ph_theme_colors *ph_theme(bool dark)
{
    return dark ? &ph_dark_theme : &ph_light_theme;
}

#endif
