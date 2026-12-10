#include "ui/window.h"

#include <stdlib.h>
#include <stdio.h>
#include <string.h>
#include <math.h>

#include <SDL.h>
#include <libavutil/frame.h>
#include <libavutil/pixfmt.h>
#ifdef _WIN32
#include <SDL_syswm.h>
#include <commctrl.h>
#include <dwmapi.h>
#include <windowsx.h>
#elif defined(PH_HAVE_X11) && defined(SDL_VIDEO_DRIVER_X11)
#include <SDL_syswm.h>
#include <X11/Xatom.h>
#endif

#include "core/log.h"
#include "core/config.h"
#include "core/version.h"
#include "files/places.h"
#include "media/ocr.h"
#include "ui/text.h"
#include "ui/brand_art.h"
#include "ui/generated/titlebar_marks.h"
#include "ui/control_icons.h"
#include "ui/display_scale.h"
#include "ui/drawing.h"
#include "ui/theme.h"
#include "ui/accessibility.h"
#include "ui/placement.h"
#include "ui/vendor/qrcodegen.h"

#define RESIZE_SETTLE_MS 400 /* a new picture size must last this long before resizing */
#define FRAME_RESIZE_SETTLE_MS 100
#define SCALE_POLL_MS 2000
#define STARTUP_RECONNECT_MS 20000
#define WAITING_W 1024
#define WAITING_H 680
#define MIN_WINDOW_W 320
#define MIN_WINDOW_H 320
#define RESIZE_EDGE_PX 6
#define FULLSCREEN_REVEAL_PX 8
#define RAIL_W 60
#define TRANSFERS_W 300
#define MIN_MIRROR_PREVIEW_W 160
#define MIN_MIRROR_SETTINGS_W 340
#define PANE_DIVIDER_W 10
/* Settings beside a short (landscape) picture makes the window at least this tall. */
#define SETTINGS_MIN_H 680

struct ph_window {
    SDL_Window *window;
    SDL_Renderer *renderer;
    float content_scale;
    bool desktop_resize;
    Uint64 next_scale_check;
    ph_workspace *workspace;
#if defined(_WIN32) || defined(PH_HAVE_ATK)
    ph_accessibility *accessibility;
#endif
    ph_workspace_control *accessible_controls;
    int accessible_count, chrome_focus;
#ifdef _WIN32
    HWND hwnd;
    HICON small_icon, large_icon;
    BOOL (WINAPI *is_arranged)(HWND);
    bool native_buttons, native_sizing;
    int caption_hover, caption_press;
#endif
    ph_workspace_action workspace_action;
    ph_workspace_view page;
    struct {
        ph_workspace_view page;
        int section;
        bool settings;
    } navigation[8];
    size_t navigation_depth;
    uint64_t action_item;
    char incoming_file[128];
    uint64_t incoming_bytes, incoming_size;
    uint64_t sending_id, receiving_id;
    int settings_width, windowed_pane_width, pane_expansion, rail_expansion;
    int full_settings_width, full_transfers_width;
    int settings_height_expansion; /* extra height Settings added, removed on close */
    int receiving_done, receiving_total, volume;
    char notice[160];
    Uint64 notice_until;
    bool workspace_drawn, companion_connected, recording, dark, clipboard_available;
    Uint64 startup_reconnect_until;
    ph_check_snapshot check;
    /* Screen snip: a frozen copy of the picture and the area being chosen. */
    bool snip_open, snip_text, snip_reading, clear_after_snip;
    SDL_Texture *snip_texture;
    ph_snip snip;
    ph_ocr_result *snip_words;
    SDL_Cursor *snip_text_cursor;
    ph_rect snip_text_area;
    int snip_word_anchor, snip_word_end;
    bool snip_word_drag;
    size_t snip_copy_first, snip_copy_end;
    int snip_focus, snip_press; /* 0 none, else 1 + button */
    char snip_note[96];
    ph_snip_request snip_request;
    unsigned snip_request_serial;
    ph_rect snip_request_area;
    unsigned unread_files;
    char unread_key[80];
    SDL_Texture *texture;
    int tex_w, tex_h;
    SDL_YUV_CONVERSION_MODE yuv_mode;
    bool has_picture, picture_presented;
    SDL_Rect screen;          /* phone-screen part of the texture */
    int fit_w, fit_h;         /* screen size the window was last fitted to */
    int pending_w, pending_h; /* a different size waiting to settle */
    Uint64 pending_since;
    bool mirroring, control_ready, help_visible;
    bool bluetooth_ready;
    char bluetooth_peer[128];
    ph_control_policy input_policy;
    char control_detail[96];
    ph_setup setup;
    bool diagnostics_visible;
    ph_metrics_snapshot metrics;
    unsigned int queued_packets;
    uint64_t discarded_packets, superseded_frames;
    SDL_Texture *lockup;
    SDL_Texture *mark;
    SDL_Texture *mark_on_dark, *lockup_on_dark;
    char title[320];
    char pull_hint[96];
    char pc_name[64];
    char phone_label[64];
    bool code_open;
    ph_origin_start_status pairing_status;
    bool pairing_visible;
    bool share_checked, share_available;
    bool new_code;
    bool settings_visible;
    bool ctrl_command;
    bool release_blur;
    bool media_keys;
    bool feed_on, paused, sound_on; /* app state shown in Settings */
    int sound_mode, picked_sound_mode; /* ph_sound_mode; picked is -1 until chosen */
    bool relative;
    char save_label[128];
    char save_about[256];
    bool save_custom;
    ph_window_action pending_action;
    char transfer_lines[6][72];
    int transfer_count;
    char transfer_active[72];
    int transfer_percent;
    int sized_w, sized_h; /* window size after the last aspect fit */
    Uint64 aspect_resize_at;
    Uint64 copied_until;
    int modal_scroll, modal_max_scroll;
    int chrome_hover;
    int chrome_press;
    bool chrome_down;
    bool chrome_drag;
    bool fullscreen_chrome;
    int drag_dx, drag_dy;
    SDL_Cursor *pane_resize_cursor;
    bool rail_open, windowed_rail_open, windowed_settings_open;
    bool transfers_open;
    int transfer_tab;
    bool transfers_unseen;
};

static void place_window(ph_window *w, int pic_w, int pic_h, bool center);
static void place_waiting(ph_window *w);
static bool usable_bounds(SDL_Window *window, SDL_Rect *usable);
static void set_minimum_size(ph_window *w, SDL_Rect usable);
static void update_minimum_size(ph_window *w);
static ph_window_insets frame_insets(SDL_Window *window);
static SDL_HitTestResult hit_edges(SDL_Window *window, const SDL_Point *p, void *data);
#if defined(_WIN32) || defined(PH_HAVE_ATK)
static bool accessible_action(void *context, const ph_workspace_control *control,
                              bool focus_only, const char *value);
#endif
static void activate_chrome(ph_window *w, int action);
#ifdef _WIN32
static bool install_native_caption(ph_window *w);
static LRESULT CALLBACK native_caption_proc(HWND hwnd, UINT message, WPARAM wp, LPARAM lp,
                                             UINT_PTR id, DWORD_PTR context);
#endif

static bool native_caption(const ph_window *w)
{
#ifdef _WIN32
    return w->native_buttons && !(SDL_GetWindowFlags(w->window) & SDL_WINDOW_FULLSCREEN);
#else
    (void)w;
    return false;
#endif
}

static int caption_reserve(const ph_window *w)
{
#ifdef _WIN32
    if (w->native_buttons)
        return 3 * 46;
#else
    (void)w;
#endif
    return 3 * 40;
}

enum {
    CHROME_NONE,
    CHROME_MIN,
    CHROME_MAX,
    CHROME_CLOSE,
    CHROME_DRAG,
    CHROME_SETUP,
    CHROME_HELP,
    CHROME_STATS,
    CHROME_COPY,
    CHROME_NEW_CODE,
    CHROME_SETTINGS,
    CHROME_STOP_RECORDING,
    CHROME_DISMISS_STATS,
    CHROME_RAIL,
    CHROME_TRANSFERS,
    CHROME_TAB_FILES,
    CHROME_TAB_CLIP,
    CHROME_PANEL,
    CHROME_DIVIDER,
    CHROME_SET = 40,
    CHROME_ACT = 100,
    CHROME_SETUP_CLOSE = 130,
    CHROME_SETUP_BACK,
    CHROME_SETUP_NEXT,
    CHROME_SNIP_FIRST,
    CHROME_SNIP_SECOND,
    CHROME_SNIP_THIRD
};

static void accessible_chrome(ph_window *w, SDL_Rect bounds, int action, uint64_t revision,
                              const char *name, const char *value, bool disabled, bool toggle,
                              bool checked)
{
    if (!w->accessible_controls || w->accessible_count >= PH_ACCESSIBILITY_MAX_CONTROLS ||
        bounds.w <= 0 || bounds.h <= 0)
        return;
    ph_workspace_control *control = &w->accessible_controls[w->accessible_count++];
    *control = (ph_workspace_control){.bounds = bounds, .action = action, .window_action = true,
                                      .revision = revision, .disabled = disabled, .toggle = toggle,
                                      .checked = checked, .static_text = action == CHROME_NONE,
                                      .focused = action && action == w->chrome_focus};
    SDL_utf8strlcpy(control->name, name, sizeof control->name);
    if (value)
        SDL_utf8strlcpy(control->value, value, sizeof control->value);
}

static void draw_chrome_focus(ph_window *w, SDL_Rect box, int action, SDL_Color color)
{
    if (w->chrome_focus == action) {
        SDL_SetRenderDrawColor(w->renderer, color.r, color.g, color.b, color.a);
        SDL_RenderDrawRect(w->renderer, &box);
    }
}

static int text_height(const char *text, int width, int scale)
{
    return ph_text_height(text, width, scale);
}

static int draw_text(SDL_Renderer *renderer, const char *text, int x, int y,
                     int width, int scale, SDL_Color color)
{
    return ph_text_draw(renderer, text, x, y, width, scale, color);
}

static const SDL_Color color_text = {17, 17, 17, 255};
static const SDL_Color color_muted = {92, 96, 104, 255};
static const SDL_Color color_warn = {154, 52, 18, 255};
static const SDL_Color color_on_ink = {255, 255, 255, 255};
static const SDL_Color color_stage = {11, 12, 13, 255};
static const SDL_Color color_stage_raised = {42, 45, 49, 255};
static const SDL_Color color_stage_muted = {150, 154, 160, 255};
static const SDL_Color color_live = {61, 214, 140, 255};
static const SDL_Color color_line = {226, 228, 232, 255};
static const SDL_Color color_ground = {243, 244, 246, 255};
static const SDL_Color color_border = {213, 216, 221, 255};
static const SDL_Color color_ok = {22, 128, 60, 255};

#ifdef _WIN32
#define PH_PAIR_LINE "Pair this PC's Bluetooth name."
#else
#define PH_PAIR_LINE "Pair Porthole in Bluetooth."
#endif

static void paint(SDL_Renderer *renderer, SDL_Rect rect, int r, int g, int b, int a)
{
    SDL_SetRenderDrawBlendMode(renderer, a == 255 ? SDL_BLENDMODE_NONE : SDL_BLENDMODE_BLEND);
    SDL_SetRenderDrawColor(renderer, (Uint8)r, (Uint8)g, (Uint8)b, (Uint8)a);
    SDL_RenderFillRect(renderer, &rect);
    SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_NONE);
}

static void rounded(SDL_Renderer *renderer, SDL_Rect box, int radius, SDL_Color color)
{
    ph_ui_round_rect(renderer, box, radius, color);
}

static void fill_px(SDL_Renderer *renderer, int x, int y, int w, int h);
static void paint_icon(SDL_Renderer *renderer, SDL_Rect dest, SDL_Color color,
                        void (*build)(float *cov, int n, int kind), int kind);
static void icon_ready(float *cov, int n, int kind);
static void modal_range(ph_window *w, int content, int visible);
static void stroke(SDL_Renderer *renderer, int x1, int y1, int x2, int y2);
static void draw_line_fit(SDL_Renderer *renderer, const char *text, int x, int y, int width, int scale,
                          SDL_Color color);

static void surface_card(SDL_Renderer *renderer, SDL_Rect box)
{
    rounded(renderer, box, 4, (SDL_Color){228, 228, 228, 255});
    box.x++; box.y++; box.w -= 2; box.h -= 2;
    rounded(renderer, box, 3, color_on_ink);
}

static void draw_button(ph_window *w, SDL_Rect box, const char *label, bool primary,
                         bool disabled, bool hot)
{
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(w->workspace));
    SDL_Color bg = disabled ? colors->selected
                 : primary ? colors->accent
                 : hot ? colors->selected : colors->surface;
    SDL_Color fg = disabled ? colors->muted : primary ? colors->accent_text : colors->ink;
    bool framed = !disabled && (!primary || hot);
    SDL_Rect inside = box;
    if (framed) {
        rounded(w->renderer, box, 8, primary ? colors->accent_line : colors->border);
        inside = (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2};
    }
    rounded(w->renderer, inside, framed ? 7 : 8, bg);
    int scale = PH_TEXT(box.h < 32 ? 13 : 14, PH_FONT_MEDIUM);
    int tw = ph_text_width(label, scale);
    draw_text(w->renderer, label, box.x + (box.w - tw) / 2,
               box.y + (box.h - ph_text_line_height(scale)) / 2 - 1, box.w, scale, fg);
}

#define CONNECT_SUBTITLE \
    "Open Porthole on your iPhone and tap this PC in the list. Keep both on the same Wi-Fi network."

typedef struct connect_boxes {
    SDL_Rect copy, setup, help, stats, fresh, gear;
    SDL_Rect card, ready, qr;
    int left, inner, title_y, footer_y;
    int details_x, details_y; /* where the name, address and code start */
    bool wide;
} connect_boxes;

/* The connect screen: a pairing card (QR, address, code) and what is ready on this
 * PC, side by side when wide and stacked when narrow, over a footer of shortcuts. */
static connect_boxes connect_layout(int width, int height, int top)
{
    connect_boxes g;
    int pad = width < 560 ? 20 : 48;
    int body_y, qr = 164;

    memset(&g, 0, sizeof g);
    g.inner = width - pad * 2;
    if (g.inner > 1120) g.inner = 1120;
    g.left = (width - g.inner) / 2;
    g.wide = g.inner >= 760;
    g.title_y = top + (g.wide ? 36 : 22);
    body_y = g.title_y + (g.wide ? 48 : 36)
             + ph_text_height(CONNECT_SUBTITLE, g.wide ? 820 : g.inner, PH_TEXT(g.wide ? 15 : 14, PH_FONT_REGULAR))
             + (g.wide ? 24 : 16);
    g.footer_y = height - 44;
    if (g.wide) {
        int card_w = (g.inner - 24) * 57 / 100;
        g.card = (SDL_Rect){g.left, body_y, card_w, 330};
        g.ready = (SDL_Rect){g.left + card_w + 24, body_y + 24, g.inner - card_w - 24, 4 * 64 + 24};
    } else {
        /* Narrow: the code and buttons stay, the note under them goes, rows are compact.
         * A phone-sized window puts the QR above the address instead of beside it. */
        bool on_top = g.inner < 420;
        qr = g.inner < 560 ? 132 : 164;
        if (on_top && body_y + 20 + qr + 42 + 228 > g.footer_y - 8)
            on_top = false, qr = 0; /* the smallest windows keep the address and code only */
        g.card = (SDL_Rect){g.left, body_y, g.inner, on_top ? 20 + qr + 42 + 228 : 252};
        g.ready = (SDL_Rect){g.left, g.card.y + g.card.h + 44, g.inner, 4 * 48};
        if (on_top) {
            g.qr = (SDL_Rect){g.card.x + (g.card.w - qr) / 2, g.card.y + 20, qr, qr};
            g.details_x = g.card.x + 24;
            g.details_y = g.qr.y + qr + 42;
        }
    }
    if (qr && !g.qr.w)
        g.qr = (SDL_Rect){g.card.x + 24, g.card.y + 24, qr, qr};
    if (!g.details_y) {
        g.details_x = qr ? g.qr.x + qr + 28 : g.card.x + 24;
        g.details_y = g.card.y + 24;
    }
    {
        int dx = g.details_x;
        int dw = g.card.x + g.card.w - 24 - dx;
        int by = g.card.y + g.card.h - 24 - 36;
        int cw = dw < 242 ? (dw - 10) * 55 / 100 : 128;
        g.copy = (SDL_Rect){dx, by, cw, 36};
        g.fresh = (SDL_Rect){dx + cw + 10, by, dw < 242 ? dw - cw - 10 : 104, 36};
    }
    /* The link sits in the third row; no row, no link. */
    if (g.wide && g.ready.y + 64 * 2 + 88 <= g.footer_y - 12)
        g.setup = (SDL_Rect){g.ready.x + 56, g.ready.y + 64 * 2 + 52, 120, 26};
    else if (!g.wide && g.ready.y + 48 * 3 <= g.footer_y - 12)
        g.setup = (SDL_Rect){g.ready.x + g.ready.w - 18 - 104, g.ready.y + 96 + 12, 108, 24};
    g.help = (SDL_Rect){g.left, g.footer_y + 10, 150, 24};
    g.stats = (SDL_Rect){g.left + (g.wide ? 174 : 70), g.footer_y + 10, g.wide ? 160 : 60, 24};
    g.gear = (SDL_Rect){g.left + g.inner - 64, g.footer_y + 10, 64, 24};
    if (!g.wide) {
        g.help.w = 60;
    }
    return g;
}

static void hint_fields(const ph_window *w, char *address, size_t address_n, char *code, size_t code_n)
{
    char raw_address[80] = "", raw_code[32] = "", third[32] = "";
    int fields = sscanf(w->pull_hint, "%79s %31s %31s", raw_address, raw_code, third);
    char *colon;

    address[0] = 0;
    code[0] = 0;
    if (fields == 3 && !strcmp(raw_code, "code"))
        snprintf(raw_code, sizeof raw_code, "%s", third);
    if (fields < 2)
        return;
    colon = strrchr(raw_address, ':');
    if (colon && colon != raw_address && strspn(colon + 1, "0123456789") == strlen(colon + 1))
        *colon = 0;
    snprintf(address, address_n, "%s", raw_address);
    if (strlen(raw_code) == 8)
        snprintf(code, code_n, "%.4s %.4s", raw_code, raw_code + 4);
    else
        snprintf(code, code_n, "%s", raw_code);
}

static int draw_card(SDL_Renderer *renderer, SDL_Rect card, int scale, const char *title,
                     const char *body)
{
    int pad = 8 * scale;
    int inner = card.w - 2 * pad;

    if (inner < 6 * scale)
        return card.y;
    surface_card(renderer, card);
    SDL_Rect old_clip;
    SDL_bool clipped = SDL_RenderIsClipEnabled(renderer);
    SDL_RenderGetClipRect(renderer, &old_clip);
    SDL_Rect clip = card;
    if (clipped) SDL_IntersectRect(&old_clip, &card, &clip);
    SDL_RenderSetClipRect(renderer, &clip);
    int y = draw_text(renderer, title, card.x + pad, card.y + pad, inner, scale, color_text);
    y = draw_text(renderer, body, card.x + pad, y + 6, inner, scale, color_muted);
    SDL_RenderSetClipRect(renderer, clipped ? &old_clip : NULL);
    return y;
}

static void status_dot(SDL_Renderer *renderer, int x, int y, int r, int g, int b)
{
    rounded(renderer, (SDL_Rect){x, y, 8, 8}, 4, (SDL_Color){(Uint8)r, (Uint8)g, (Uint8)b, 255});
}

static void draw_qr(SDL_Renderer *renderer, const char *text, SDL_Rect box)
{
    uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
    uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
    int n, span, scale, side, ox, oy, x, y;

    if (!text || !text[0]
        || !qrcodegen_encodeText(text, temp, qr, qrcodegen_Ecc_MEDIUM, 1, 8,
                                 qrcodegen_Mask_AUTO, true))
        return;
    n = qrcodegen_getSize(qr);
    span = n + 4;
    scale = box.w < box.h ? box.w / span : box.h / span;
    if (scale < 2)
        return;
    side = span * scale;
    ox = box.x + (box.w - side) / 2;
    oy = box.y + (box.h - side) / 2;
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
    {
        SDL_Rect quiet = {ox, oy, side, side};
        SDL_RenderFillRect(renderer, &quiet);
    }
    /* Keep the code dark olive on white in both appearances. */
    SDL_Color ink = ph_light_theme.positive;
    SDL_SetRenderDrawColor(renderer, ink.r, ink.g, ink.b, ink.a);
    for (y = 0; y < n; y++) {
        for (x = 0; x < n; x++) {
            SDL_Rect dot;
            if (!qrcodegen_getModule(qr, x, y))
                continue;
            dot = (SDL_Rect){ox + (x + 2) * scale, oy + (y + 2) * scale, scale, scale};
            SDL_RenderFillRect(renderer, &dot);
        }
    }
}

/* Settings: one column of sections. Each row is a name, a line about it, and one
 * control: a switch, a two-way choice, or a button. */
enum { SET_SWITCH, SET_CHOICE, SET_BUTTON };
enum {
    SET_WHEEL, SET_POINTER, SET_PAUSE, SET_GUIDE, SET_CTRL, SET_MEDIA, SET_BLUR, SET_SOUND,
    SET_SAVE, SET_COPY, SET_FORGET, SET_QUIT, SET_ROWS
};

typedef struct setting_row {
    const char *section; /* starts a section when set */
    const char *name;
    const char *about;
    int kind;
    const char *left, *right; /* choice labels, or the button label in left */
} setting_row;

static const setting_row setting_rows[SET_ROWS] = {
    [SET_WHEEL] = {"CONTROLS", "Wheel scrolling", "Feed turns each wheel burst into one swipe, for Reels "
                   "and Shorts. F4 switches.", SET_CHOICE, "Normal", "Feed"},
    [SET_POINTER] = {NULL, "Relative pointer", "Pair the iPhone again in Bluetooth settings after switching.",
                     SET_BUTTON, "Use Absolute", NULL},
    [SET_PAUSE] = {NULL, "Pause controls", "Keep watching without sending your mouse and keyboard.",
                   SET_SWITCH, NULL, NULL},
    [SET_GUIDE] = {NULL, "Setup guide", "Pair over Bluetooth and check the pointer lines up.",
                   SET_BUTTON, "Open", NULL},
    [SET_CTRL] = {"KEYBOARD", "Ctrl acts as Command", "Ctrl+C, Ctrl+V and Ctrl+A work on the iPhone.",
                  SET_SWITCH, NULL, NULL},
    [SET_MEDIA] = {NULL, "Media keys go to the iPhone", "Play, pause, next track and volume keys.",
                   SET_SWITCH, NULL, NULL},
    [SET_BLUR] = {NULL, "Release keys when the window loses focus", "Stops a key staying held on the iPhone.",
                  SET_SWITCH, NULL, NULL},
    [SET_SOUND] = {"SOUND", "Play iPhone sound on this PC", "Uses this PC's default speakers.",
                   SET_SWITCH, NULL, NULL},
    [SET_SAVE] = {"FILES", "Save files from the iPhone", NULL, SET_CHOICE, "Downloads", "Folder"},
    [SET_COPY] = {"PAIRING", "Pairing details", NULL, SET_BUTTON, "Copy", NULL},
    [SET_FORGET] = {NULL, "Forget this iPhone", "It needs the pairing code again to connect.",
                    SET_BUTTON, "Forget", NULL},
    [SET_QUIT] = {"ABOUT", "Porthole " PORTHOLE_VERSION, NULL, SET_BUTTON, "Quit", NULL},
};

static bool setting_on(const ph_window *w, int row)
{
    switch (row) {
    case SET_WHEEL: return w->feed_on;
    case SET_PAUSE: return w->paused;
    case SET_CTRL: return w->ctrl_command;
    case SET_MEDIA: return w->media_keys;
    case SET_BLUR: return w->release_blur;
    case SET_SOUND: return w->sound_on;
    case SET_SAVE: return w->save_custom;
    default: return false;
    }
}

static bool setting_visible(const ph_window *w, int row)
{
    return row != SET_POINTER || w->relative;
}

/* The save-folder line changes the height of that settings row, so refresh it
 * before laying the rows out. */
static void load_save_place(ph_window *w)
{
    char label[128];

    if (!ph_place_save_label(label, sizeof label))
        snprintf(label, sizeof label, "Folder unavailable");
    snprintf(w->save_label, sizeof w->save_label, "%s", label);
    w->save_custom = ph_place_save_is_custom();
    if (w->save_custom)
        snprintf(w->save_about, sizeof w->save_about, "Saving in %s.", label);
}

typedef struct setting_box {
    SDL_Rect row, control, left, right;
    int text_w;
    bool stacked;
} setting_box;

static int settings_column(int width, int *left)
{
    int inner = width - 40;
    if (inner > 600) inner = 600;
    *left = (width - inner) / 2;
    return inner;
}

static const char *setting_about(const ph_window *w, int row)
{
    if (row == SET_GUIDE && !w->relative)
        return "Pair the iPhone over Bluetooth.";
    if (row == SET_COPY)
        return w->pull_hint[0] ? w->pull_hint : "Shown once the iPhone connection starts.";
    if (row == SET_SAVE)
        return w->save_custom && w->save_about[0] ? w->save_about
                                                  : "Downloads, unless you choose another folder.";
    return setting_rows[row].about;
}

/* Lays out rows top to bottom from the top of the scrolled content. */
static setting_box setting_layout(const ph_window *w, int width, int row, int *y)
{
    setting_box b;
    int left, inner = settings_column(width, &left);
    int control_w = setting_rows[row].kind == SET_CHOICE ? 184 : setting_rows[row].kind == SET_SWITCH ? 40 : 84;
    int text_h;

    memset(&b, 0, sizeof b);
    if (setting_rows[row].section)
        *y += 44;
    b.stacked = inner - 32 - control_w - 16 < 180;
    b.text_w = b.stacked ? inner - 32 : inner - 32 - control_w - 16;
    text_h = 20 + ph_text_height(setting_about(w, row), b.text_w, PH_TEXT(13, PH_FONT_REGULAR));
    b.row = (SDL_Rect){left, *y, inner, (b.stacked ? text_h + 12 + 32 : (text_h > 32 ? text_h : 32)) + 28};
    b.control = b.stacked
        ? (SDL_Rect){left + 16, *y + 14 + text_h + 12, control_w, 32}
        : (SDL_Rect){left + inner - 16 - control_w, *y + (b.row.h - 32) / 2, control_w, 32};
    if (setting_rows[row].kind == SET_SWITCH)
        b.control = (SDL_Rect){b.control.x, b.control.y + 6, 40, 22};
    b.left = (SDL_Rect){b.control.x, b.control.y, b.control.w / 2, b.control.h};
    b.right = (SDL_Rect){b.control.x + b.control.w / 2, b.control.y, b.control.w - b.control.w / 2, b.control.h};
    *y += b.row.h;
    return b;
}

static int settings_top(void)
{
    return PH_WINDOW_BAR_PX + 76;
}

static SDL_Rect settings_done_box(int width)
{
    int left, inner = settings_column(width, &left);
    return (SDL_Rect){left + inner - 72, PH_WINDOW_BAR_PX + 22, 72, 32};
}

/* The hit code for a point: CHROME_SET + row * 2 + side (side 1 is a choice's right half). */
static int settings_hit(const ph_window *w, int width, int height, SDL_Point p)
{
    int y = settings_top() - w->modal_scroll;
    SDL_Rect done = settings_done_box(width);

    if (SDL_PointInRect(&p, &done))
        return CHROME_SETTINGS;
    if (p.y < settings_top() - 8)
        return CHROME_PANEL;
    for (int row = 0; row < SET_ROWS; row++) {
        if (!setting_visible(w, row))
            continue;
        setting_box b = setting_layout(w, width, row, &y);
        SDL_Rect hit = b.control;
        if (b.row.y > height)
            break;
        if (setting_rows[row].kind == SET_SWITCH)
            hit = b.row; /* the whole row flips a switch */
        if (SDL_PointInRect(&p, &hit))
            return CHROME_SET + row * 2
                   + (setting_rows[row].kind == SET_CHOICE && SDL_PointInRect(&p, &b.right));
    }
    return CHROME_PANEL;
}

static void draw_switch(SDL_Renderer *r, SDL_Rect box, bool on)
{
    rounded(r, box, box.h / 2, on ? color_text : (SDL_Color){213, 216, 221, 255});
    rounded(r, (SDL_Rect){on ? box.x + box.w - box.h + 2 : box.x + 2, box.y + 2, box.h - 4, box.h - 4},
            (box.h - 4) / 2, color_on_ink);
}

static void draw_settings(ph_window *w, int width, int height)
{
    SDL_Renderer *r = w->renderer;
    int left, inner = settings_column(width, &left);

    load_save_place(w);
    int y = settings_top() - w->modal_scroll, content;
    SDL_Rect done = settings_done_box(width), clip = {0, settings_top() - 8, width, height};

    paint(r, (SDL_Rect){0, PH_WINDOW_BAR_PX, width, height - PH_WINDOW_BAR_PX}, 243, 244, 246, 255);
    SDL_RenderSetClipRect(r, &clip);
    for (int row = 0; row < SET_ROWS; row++) {
        if (!setting_visible(w, row))
            continue;
        const setting_row *s = &setting_rows[row];
        int top_of_section = y;
        setting_box b = setting_layout(w, width, row, &y);
        bool on = setting_on(w, row), first = s->section != NULL;
        bool last = row + 1 == SET_ROWS || setting_rows[row + 1].section;
        bool hot_row = w->chrome_hover >= CHROME_SET + row * 2 && w->chrome_hover <= CHROME_SET + row * 2 + 1;

        if (first)
            draw_text(r, s->section, left + 4, top_of_section + 20, inner, PH_TEXT(11, PH_FONT_MEDIUM),
                      color_muted);
        /* One white card per section: corners only at its first and last rows. */
        {
            SDL_Rect card = b.row;
            rounded(r, card, first || last ? 12 : 0, color_line);
            if (!first) { paint(r, (SDL_Rect){card.x, card.y, card.w, 12}, 226, 228, 232, 255); }
            if (!last) { paint(r, (SDL_Rect){card.x, card.y + card.h - 12, card.w, 12}, 226, 228, 232, 255); }
            SDL_Rect fill = {card.x + 1, card.y + (first ? 1 : 0), card.w - 2, card.h - (first ? 1 : 0) - (last ? 1 : 0)};
            rounded(r, fill, first || last ? 11 : 0, color_on_ink);
            if (!first) paint(r, (SDL_Rect){fill.x, fill.y, fill.w, 12}, 255, 255, 255, 255);
            if (!last) paint(r, (SDL_Rect){fill.x, fill.y + fill.h - 12, fill.w, 12}, 255, 255, 255, 255);
            if (!last) paint(r, (SDL_Rect){card.x + 16, card.y + card.h - 1, card.w - 32, 1}, 226, 228, 232, 255);
        }
        draw_text(r, s->name, b.row.x + 16, b.row.y + 14, b.text_w, PH_TEXT(14, PH_FONT_MEDIUM),
                  row == SET_FORGET ? color_warn : color_text);
        draw_text(r, setting_about(w, row), b.row.x + 16, b.row.y + 34, b.text_w,
                  row == SET_COPY && w->pull_hint[0] ? PH_TEXT(13, PH_FONT_MONO) : PH_TEXT(13, PH_FONT_REGULAR),
                  color_muted);
        if (s->kind == SET_SWITCH) {
            draw_switch(r, b.control, on);
        } else if (s->kind == SET_CHOICE) {
            SDL_Rect pick = on ? b.right : b.left;
            rounded(r, b.control, 9, color_ground);
            rounded(r, (SDL_Rect){pick.x + 3, pick.y + 3, pick.w - 6, pick.h - 6}, 7, color_border);
            rounded(r, (SDL_Rect){pick.x + 3, pick.y + 3, pick.w - 6, pick.h - 7}, 7, color_on_ink);
            draw_text(r, s->left, b.left.x + (b.left.w - ph_text_width(s->left, PH_TEXT(13, PH_FONT_MEDIUM))) / 2,
                      b.left.y + 7, b.left.w, PH_TEXT(13, PH_FONT_MEDIUM), on ? color_muted : color_text);
            draw_text(r, s->right, b.right.x + (b.right.w - ph_text_width(s->right, PH_TEXT(13, PH_FONT_MEDIUM))) / 2,
                      b.right.y + 7, b.right.w, PH_TEXT(13, PH_FONT_MEDIUM), on ? color_text : color_muted);
        } else {
            const char *label = row == SET_COPY && w->copied_until ? "Copied" : s->left;
            bool disabled = row == SET_COPY && !w->pull_hint[0];
            draw_button(w, b.control, label, false, disabled, hot_row);
        }
    }
    SDL_RenderSetClipRect(r, NULL);
    content = y + w->modal_scroll - settings_top() + 24;
    modal_range(w, content, height - settings_top());
    paint(r, (SDL_Rect){0, PH_WINDOW_BAR_PX, width, settings_top() - 8 - PH_WINDOW_BAR_PX}, 243, 244, 246, 255);
    draw_text(r, "Settings", left, PH_WINDOW_BAR_PX + 22, inner - 90, PH_TEXT(24, PH_FONT_SEMIBOLD), color_text);
    draw_button(w, done, "Done", true, false, w->chrome_hover == CHROME_SETTINGS);
}

/* Live bar, right to left: Transfers, Controls, Settings. */
static SDL_Rect live_settings_box(const ph_window *w, int win_w)
{
    return (SDL_Rect){win_w - caption_reserve(w) - 9 - 3 * 32, 4, 30, PH_WINDOW_BAR_PX - 8};
}

static void outline(SDL_Renderer *r, SDL_Rect box, int radius, SDL_Color line, SDL_Color fill)
{
    rounded(r, box, radius, line);
    rounded(r, (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, radius - 1, fill);
}

/* Small line icons in a 32 px tile: 0 Wi-Fi, 1 screen, 2 mouse, 3 sound. */
static void ready_icon(SDL_Renderer *r, int kind, int x, int y)
{
    int cx = x + 16, cy = y + 16;

    rounded(r, (SDL_Rect){x, y, 32, 32}, 8, color_ground);
    (void)cx;
    (void)cy;
    paint_icon(r, (SDL_Rect){x + 4, y + 4, 24, 24}, color_text, icon_ready, kind);
}

/* A coloured dot and label, right-aligned at right. tone: 0 muted ring, 1 ok, 2 warn. */
static void state_pill(SDL_Renderer *r, int right, int y, const char *label, int tone)
{
    SDL_Color ink = tone == 1 ? color_ok : tone == 2 ? color_warn : color_muted;
    int tw = ph_text_width(label, PH_TEXT(12, PH_FONT_MEDIUM));
    int x = right - tw;

    if (tone)
        rounded(r, (SDL_Rect){x - 14, y + 5, 8, 8}, 4, ink);
    else {
        rounded(r, (SDL_Rect){x - 14, y + 5, 8, 8}, 4, ink);
        rounded(r, (SDL_Rect){x - 12, y + 7, 4, 4}, 2, color_on_ink);
    }
    draw_text(r, label, x, y, tw + 4, PH_TEXT(12, PH_FONT_MEDIUM), ink);
}

static void kbd(SDL_Renderer *r, int x, int y, const char *key, const char *label, bool hot)
{
    int kw = ph_text_width(key, PH_TEXT(12, PH_FONT_MONO)) + 12;

    outline(r, (SDL_Rect){x, y, kw, 22}, 4, color_border, color_on_ink);
    draw_text(r, key, x + 6, y + 3, kw, PH_TEXT(12, PH_FONT_MONO), color_text);
    draw_text(r, label, x + kw + 8, y + 3, 200, PH_TEXT(12, PH_FONT_REGULAR), hot ? color_text : color_muted);
}

static void draw_waiting(ph_window *w, int width, int height, int top)
{
    SDL_Renderer *r = w->renderer;
    connect_boxes g = connect_layout(width, height, top);
    char address[80], code[40];
    bool have, unavailable;
    int dx, dw, y;

    hint_fields(w, address, sizeof address, code, sizeof code);
    have = address[0] && code[0];
    unavailable = w->share_checked && !w->share_available;
    paint(r, (SDL_Rect){0, top, width, height - top}, 243, 244, 246, 255);

    draw_text(r, "Connect your iPhone", g.left, g.title_y, g.inner,
              PH_TEXT(g.wide ? 32 : 24, PH_FONT_SEMIBOLD), color_text);
    draw_text(r, CONNECT_SUBTITLE, g.left, g.title_y + (g.wide ? 48 : 36), g.wide ? 820 : g.inner,
              PH_TEXT(g.wide ? 15 : 14, PH_FONT_REGULAR), color_muted);

    /* Pairing card */
    outline(r, g.card, 14, color_line, color_on_ink);
    if (g.qr.w) {
        char payload[128], compact[16];
        size_t n = 0;
        const char *cap = "Or scan with the iPhone app";
        outline(r, g.qr, 10, ph_light_theme.badge_border, color_on_ink);
        for (const char *p = code; *p && n + 1 < sizeof compact; p++)
            if (*p != ' ')
                compact[n++] = *p;
        compact[n] = 0;
        if (have) {
            snprintf(payload, sizeof payload, "porthole://%s:47731/%s", address, compact);
            draw_qr(r, payload, (SDL_Rect){g.qr.x + 10, g.qr.y + 10, g.qr.w - 20, g.qr.h - 20});
        }
        draw_text(r, cap, g.qr.x + (g.qr.w - ph_text_width(cap, PH_TEXT(12, PH_FONT_REGULAR))) / 2,
                  g.qr.y + g.qr.h + 10, g.qr.w + 40, PH_TEXT(12, PH_FONT_REGULAR), color_muted);
    }
    dx = g.details_x;
    dw = g.card.x + g.card.w - 24 - dx;
    y = g.details_y;
    draw_text(r, "THIS PC APPEARS AS", dx, y, dw, PH_TEXT(11, PH_FONT_MEDIUM), color_muted);
    draw_text(r, w->pc_name[0] ? w->pc_name : "This PC", dx, y + 18, dw, PH_TEXT(20, PH_FONT_SEMIBOLD),
              color_text);
    y += 60;
    {
        SDL_Rect table = {dx, y, dw, 116};
        outline(r, table, 10, color_line, color_on_ink);
        paint(r, (SDL_Rect){dx + 1, y + 56, dw - 2, 1}, 226, 228, 232, 255);
        draw_text(r, "Address", dx + 14, y + 6, dw - 28, PH_TEXT(12, PH_FONT_REGULAR), color_muted);
        draw_text(r, "Pairing code", dx + 14, y + 62, dw - 28, PH_TEXT(12, PH_FONT_REGULAR), color_muted);
        if (have) {
            draw_text(r, address, dx + 14, y + 24, dw - 28, PH_TEXT(15, PH_FONT_MONO), color_text);
            if (w->code_open)
                draw_text(r, code, dx + 14, y + 80, dw - 28, PH_TEXT(16, PH_FONT_MONO_MEDIUM), color_text);
            else
                draw_text(r, "Used", dx + 14, y + 80, dw - 28, PH_TEXT(15, PH_FONT_MEDIUM), color_muted);
        } else {
            const char *wait = unavailable ? "Unavailable" : "Starting...";
            int ww = ph_text_width(wait, PH_TEXT(14, PH_FONT_REGULAR));
            draw_text(r, wait, dx + dw - 14 - ww, y + 22, ww + 4, PH_TEXT(14, PH_FONT_REGULAR), color_muted);
        }
        y += 116 + 14;
    }
    if (y + 40 < g.copy.y)
        draw_text(r, unavailable ? "The iPhone connection could not start. Another program may be using port 47731."
                                 : "Only needed if the PC doesn't show up in the app. New code stops the old one working.",
                  dx, y, dw, PH_TEXT(13, PH_FONT_REGULAR), unavailable ? color_warn : color_muted);
    draw_button(w, g.copy, w->copied_until ? "Copied" : "Copy details", true, !have,
                w->chrome_hover == CHROME_COPY);
    draw_button(w, g.fresh, "New code", false, !have, w->chrome_hover == CHROME_NEW_CODE);

    /* Ready on this PC */
    if (g.ready.y + 64 <= g.footer_y - 12) {
        static const char *const names[4] = {"Wi-Fi link", "Screen", "Mouse and keyboard", "Sound"};
        const char *subs[4], *states[4];
        int tones[4];
        SDL_Rect box = g.ready;
        int rows;

        /* Only whole rows: the Mouse and keyboard row is taller for its link. */
        for (rows = 0, box.h = 0; rows < 4; rows++) {
            int h = !g.wide ? 48 : rows == 2 ? 88 : 64;
            if (box.y + box.h + h > g.footer_y - 12)
                break;
            box.h += h;
        }
        if (!rows)
            box.h = 0;
        subs[0] = have ? "Listening on this Wi-Fi network" : unavailable ? "Could not start" : "Starting";
        states[0] = have ? "Ready" : unavailable ? "Unavailable" : "Starting";
        tones[0] = have ? 1 : unavailable ? 2 : 0;
        subs[1] = w->mirroring ? "Showing the iPhone screen" : "Starts when you tap Share screen on the iPhone";
        states[1] = w->mirroring ? "Live" : "Waiting";
        tones[1] = w->mirroring ? 1 : 0;
        bool input_inactive = !strcmp(w->control_detail, "controls inactive");
        subs[2] = w->control_ready ? "Connected via Bluetooth"
                  : input_inactive ? "Configure mouse and keyboard in the iPhone app."
                                   : "Set up Bluetooth controls to use a mouse and keyboard.";
        states[2] = w->control_ready ? "Connected" : input_inactive ? "Inactive" : "Setup required";
        tones[2] = w->control_ready ? 1 : input_inactive ? 0 : 2;
        subs[3] = "Plays through this PC's speakers";
        states[3] = "Ready";
        tones[3] = 1;
        draw_text(r, "READY ON THIS PC", box.x, box.y - 22, box.w, PH_TEXT(11, PH_FONT_MEDIUM), color_muted);
        if (box.h)
            outline(r, box, 14, color_line, color_on_ink);
        for (int i = 0, ry = box.y; i < rows; i++) {
            int h = !g.wide ? 48 : i == 2 ? 88 : 64;
            int pill = ph_text_width(states[i], PH_TEXT(12, PH_FONT_MEDIUM)) + 30;
            if (ry + 40 > box.y + box.h)
                break;
            if (!g.wide) {
                ready_icon(r, i, box.x + 12, ry + 8);
                draw_text(r, names[i], box.x + 56, ry + 14, box.w - 76 - pill, PH_TEXT(14, PH_FONT_MEDIUM),
                          color_text);
                if (i == 2 && !w->control_ready && g.setup.w) {
                    SDL_Color ink = w->chrome_hover == CHROME_SETUP ? color_muted : color_text;
                    int lw = ph_text_width("Set up controls", PH_TEXT(13, PH_FONT_MEDIUM));
                    draw_text(r, "Set up controls", box.x + box.w - 18 - lw, ry + 15, lw + 4,
                              PH_TEXT(13, PH_FONT_MEDIUM), ink);
                    paint(r, (SDL_Rect){box.x + box.w - 18 - lw, ry + 33, lw, 1}, ink.r, ink.g, ink.b, 255);
                } else {
                    state_pill(r, box.x + box.w - 18, ry + 15, states[i], tones[i]);
                }
                ry += h;
                if (i < rows - 1)
                    paint(r, (SDL_Rect){box.x + 1, ry, box.w - 2, 1}, 226, 228, 232, 255);
                continue;
            }
            ready_icon(r, i, box.x + 16, ry + 14);
            draw_text(r, names[i], box.x + 60, ry + 12, box.w - 76 - pill, PH_TEXT(14, PH_FONT_MEDIUM), color_text);
            draw_line_fit(r, subs[i], box.x + 60, ry + 32, box.w - 76, PH_TEXT(13, PH_FONT_REGULAR),
                          color_muted);
            state_pill(r, box.x + box.w - 18, ry + 13, states[i], tones[i]);
            if (i == 2) {
                SDL_Color ink = w->chrome_hover == CHROME_SETUP ? color_muted : color_text;
                draw_text(r, "Set up controls", box.x + 60, ry + 56, 140, PH_TEXT(13, PH_FONT_MEDIUM), ink);
                paint(r, (SDL_Rect){box.x + 60, ry + 74, ph_text_width("Set up controls", PH_TEXT(13, PH_FONT_MEDIUM)), 1},
                      ink.r, ink.g, ink.b, 255);
            }
            ry += h;
            if (i < rows - 1 && ry < box.y + box.h - 1)
                paint(r, (SDL_Rect){box.x + 1, ry, box.w - 2, 1}, 226, 228, 232, 255);
        }
    }

    /* Footer */
    paint(r, (SDL_Rect){0, g.footer_y, width, 1}, 226, 228, 232, 255);
    kbd(r, g.help.x, g.help.y, "F1", g.wide ? "Help and shortcuts" : "Help", w->chrome_hover == CHROME_HELP);
    kbd(r, g.stats.x, g.stats.y, "F3", g.wide ? "Connection stats" : "Stats", w->chrome_hover == CHROME_STATS);
    draw_text(r, "Settings", g.gear.x + g.gear.w - ph_text_width("Settings", PH_TEXT(12, PH_FONT_REGULAR)),
              g.gear.y + 3, g.gear.w, PH_TEXT(12, PH_FONT_REGULAR),
              w->chrome_hover == CHROME_SETTINGS ? color_text : color_muted);
}

static int card_height(const char *title, const char *body, int inner, int scale)
{
    int pad = 8 * scale;

    return pad + text_height(title, inner, scale) + 6 + text_height(body, inner, scale) + pad;
}

static void modal_range(ph_window *w, int content, int visible)
{
    w->modal_max_scroll = content > visible ? content - visible : 0;
    if (w->modal_scroll > w->modal_max_scroll) w->modal_scroll = w->modal_max_scroll;
    if (w->modal_scroll < 0) w->modal_scroll = 0;
}

static void draw_scrollbar(ph_window *w, SDL_Rect viewport)
{
    if (w->modal_max_scroll < 1 || viewport.h < 1) return;
    int thumb = viewport.h * viewport.h / (viewport.h + w->modal_max_scroll);
    if (thumb < 28) thumb = 28;
    int y = viewport.y + (viewport.h - thumb) * w->modal_scroll / w->modal_max_scroll;
    rounded(w->renderer, (SDL_Rect){viewport.x + viewport.w + 7, y, 3, thumb}, 1,
              (SDL_Color){169, 175, 183, 255});
}

static void draw_help(ph_window *w, int width, int height, int top)
{
    char mouse[700];

    snprintf(mouse, sizeof mouse,
             "Move cursor to point.\n"
             "Left click: tap\n"
             "Right: secondary tap\n"
             "Drag: swipe\n"
             "Drag a photo off the window\n"
             "to take its file.\n"
             "Wheel: scroll\n"
             "Shift+wheel: sideways\n"
             "Middle click: action\n"
             "Side buttons: actions\n"
             "F4: feed wheel on/off%s%s",
             w->pull_hint[0] ? "\n" : "", w->pull_hint);
    const char *keys = "Type directly.\n"
                       "Ctrl is Command.\n"
                       "Alt+H Home\n"
                       "Alt+F Search\n"
                       "Alt+S Apps\n"
                       "Alt+C Controls\n"
                       "Alt+N Notifications\n"
                       "Alt+P Screenshot\n"
                       "Alt+Left: Back\n"
                       "Alt+Up, Down: volume\n"
                       "Alt+PgUp, PgDn: swipe\n"
                       "Alt+Shift+arrow swipe\n"
                       "Alt+D: double-tap\n"
                       "Alt+L: hold\n"
                       "Alt+U: bottom swipe\n"
                       "Alt+K: iPhone keyboard\n"
                       "Ctrl+V pastes plain text into the field\n"
                       "Copy both ways with the app\n"
                       "PC keys use Bluetooth\n"
                       "Esc cancels a hold\n"
                       "Media keys: playback";
    const char *setup = "AssistiveTouch on. Dwell off.\n"
                        "Alt+K shows or hides the iPhone keyboard.\n"
                        "PC keys stay on Bluetooth.\n"
                        PH_PAIR_LINE "\n"
                        "Buttons 3-6: App Switcher,\n"
                        "Control Center, Notification Center,\n"
                        "Screenshot.";
    const char *tools = "F8  Save screenshot\n"
                        "F9  Start or stop recording\n"
                        "F6  Switch connected device\n"
                        "Alt+Enter  Fullscreen\n"
                        "Alt+T  Always on top\n"
                        "Alt+1  Actual pixels\n"
                        "Ctrl+V  Paste text into the field\n"
                        "Alt+M  Mute PC audio\n"
                        "Alt+minus / equals  Volume\n"
                        "Alt+comma / period  Audio sync";
    int pad = width < 400 ? 20 : 28;
    int content_w = width - 2 * pad;
    if (content_w > 900) content_w = 900;
    int left = (width - content_w) / 2;
    bool columns = content_w >= 650;
    int col = columns ? (content_w - 14) / 2 : content_w;
    int mouse_h = card_height("Mouse & gestures", mouse, col - 32, 2);
    int keys_h = card_height("Keyboard shortcuts", keys, col - 32, 2);
    int block = columns ? (mouse_h > keys_h ? mouse_h : keys_h) : mouse_h + 14 + keys_h;
    SDL_Rect viewport = {left, top + 105, content_w, height - top - 145};
    if (viewport.h < 1) return;
    paint(w->renderer, (SDL_Rect){0, top, width, height - top}, 255, 255, 255, 255);
    draw_text(w->renderer, "Help & shortcuts", left, top + 21, content_w, 3, color_text);
    draw_text(w->renderer, "Esc or F1 to close. Scroll for more.", left, top + 61,
                content_w, 1, color_muted);
    int foot_h = text_height(setup, content_w - 32, 1) + 32;
    int tools_h = card_height("Window, capture & audio", tools, content_w - 32, 2);
    modal_range(w, block + 28 + tools_h + foot_h, viewport.h);
    SDL_RenderSetClipRect(w->renderer, &viewport);
    int y = viewport.y - w->modal_scroll;
    draw_card(w->renderer, (SDL_Rect){left, y, col, mouse_h}, 2, "Mouse & gestures", mouse);
    draw_card(w->renderer, (SDL_Rect){columns ? left + col + 14 : left,
                columns ? y : y + mouse_h + 14, col, keys_h}, 2, "Keyboard shortcuts", keys);
    y += block + 14;
    draw_card(w->renderer, (SDL_Rect){left, y, content_w, tools_h}, 2,
                "Window, capture & audio", tools);
    y += tools_h + 14;
    surface_card(w->renderer, (SDL_Rect){left, y, content_w, foot_h});
    draw_text(w->renderer, setup, left + 16, y + 16, content_w - 32, 1, color_muted);
    SDL_RenderSetClipRect(w->renderer, NULL);
    draw_scrollbar(w, viewport);
    draw_text(w->renderer, "Porthole v" PORTHOLE_VERSION, left, height - 28, content_w, 1, color_muted);
}

/* Setup uses a side step list when there is room for it. */
typedef struct setup_frame {
    bool wide;
    SDL_Rect rail;     /* step list; empty when narrow */
    int left, width;   /* content column */
} setup_frame;

static setup_frame setup_layout(int width, int height, int top)
{
    setup_frame f;
    int outer = width - (width < 400 ? 40 : 56);

    memset(&f, 0, sizeof f);
    f.wide = width >= 760 && height >= 370;
    if (outer > 980) outer = 980;
    f.left = (width - outer) / 2;
    f.width = outer;
    if (f.wide) {
        f.rail = (SDL_Rect){f.left, top + 32, 236, 5 * 56};
        f.left += 236 + 32;
        f.width = outer - 236 - 32;
    }
    return f;
}

static void setup_buttons(int width, int height, int top, SDL_Rect buttons[3])
{
    setup_frame f = setup_layout(width, height, top);
    int button_width = SDL_min(132, (f.width - 10) / 2);
    int x = f.left + f.width - 2 * button_width - 10;
    buttons[0] = (SDL_Rect){width - 40, top + 8, 32, 32};
    buttons[1] = (SDL_Rect){x, height - 66, button_width, 40};
    buttons[2] = (SDL_Rect){x + button_width + 10, height - 66, button_width, 40};
}

typedef struct {
    SDL_Color ink, muted, edge, bg, surface, success, warning, accent_line;
} dialog_colors;
static dialog_colors dialog_theme(ph_window *w)
{
    bool dark = ph_workspace_dark(w->workspace);
    const ph_theme_colors *colors = ph_theme(dark);
    SDL_Color warning = dark ? (SDL_Color){252, 161, 143, 255} : color_warn;
    return (dialog_colors){colors->ink, colors->muted, colors->border, colors->background,
                           colors->surface, colors->positive, warning, colors->accent_line};
}
static void dismiss_icon(SDL_Renderer *r, SDL_Rect b, SDL_Color color)
{
    ph_icon_draw(r, PH_ICON_CLOSE,
                 (SDL_Rect){b.x + (b.w - 20) / 2, b.y + (b.h - 20) / 2, 20, 20}, color);
}

static void draw_setup(ph_window *w, int width, int height, int top)
{
    bool dark = ph_workspace_dark(w->workspace);
    const ph_theme_colors *colors = ph_theme(dark);
    dialog_colors ui = dialog_theme(w);
    const ph_setup *s = &w->setup;
    setup_frame frame = setup_layout(width, height, top);
    int margin = frame.left, content_width = frame.width;
    rounded(w->renderer, (SDL_Rect){0, top, width, height - top}, 0, ui.bg);
    SDL_Rect buttons[3];
    setup_buttons(width, height, top, buttons);
    const char *const step_names[] = {
        [PH_SETUP_PREPARE] = "Prepare your iPhone",
        [PH_SETUP_BLUETOOTH] = "Pair over Bluetooth",
        [PH_SETUP_MIRROR] = "Share your screen",
        [PH_SETUP_CALIBRATE] = "Check pointer alignment",
        [PH_SETUP_FINISH] = "Ready to use"
    };
    const char *visible_steps[SDL_arraysize(step_names)];
    int step = 0, steps = 0;
    for (ph_setup_step item = s->controls ? PH_SETUP_PREPARE : PH_SETUP_MIRROR;
         item <= PH_SETUP_FINISH; item++) {
        if (item == PH_SETUP_CALIBRATE && !s->needs_calibration)
            continue;
        if (item == s->step)
            step = steps;
        visible_steps[steps++] = step_names[item];
    }
    char heading[80];
    snprintf(heading, sizeof heading, "STEP %d OF %d", step + 1, steps);
    if (frame.wide) {
        for (int i = 0; i < steps; i++) {
            SDL_Rect dot = {frame.rail.x, frame.rail.y + i * 56, 28, 28};
            bool done = i < step, now = i == step;
            if (i + 1 < steps)
                rounded(w->renderer, (SDL_Rect){dot.x + 13, dot.y + 32, 2, 20}, 0,
                        done ? colors->accent_line : ui.edge);
            if (now)
                rounded(w->renderer, dot, 14, colors->accent);
            else
                outline(w->renderer, dot, 14, done ? colors->badge_border : ui.edge,
                        done ? colors->badge : ui.bg);
            if (done) {
                ph_icon_draw(w->renderer, PH_ICON_CHECK,
                             (SDL_Rect){dot.x + 5, dot.y + 5, 18, 18}, colors->accent_line);
            } else {
                char n[4];
                snprintf(n, sizeof n, "%d", i + 1);
                draw_text(w->renderer, n,
                          dot.x + (28 - ph_text_width(n, PH_TEXT(13, PH_FONT_MEDIUM))) / 2,
                          dot.y + 5, 20, PH_TEXT(13, PH_FONT_MEDIUM),
                          now ? colors->accent_text : ui.muted);
            }
            draw_text(w->renderer, visible_steps[i], dot.x + 40, dot.y + 5,
                      frame.rail.w - 40, PH_TEXT(14, now ? PH_FONT_SEMIBOLD : PH_FONT_REGULAR),
                      now || done ? ui.ink : ui.muted);
        }
        draw_text(w->renderer, heading, margin, top + 32, content_width,
                  PH_TEXT(11, PH_FONT_MEDIUM), ui.muted);
    } else {
        int segment = (content_width - (steps - 1) * 6) / steps;
        draw_text(w->renderer, heading, margin, top + 22, content_width,
                  PH_TEXT(11, PH_FONT_MEDIUM), ui.muted);
        for (int i = 0; i < steps; i++)
            rounded(w->renderer, (SDL_Rect){margin + i * (segment + 6), top + 46, segment, 4}, 2,
                    i <= step ? colors->accent_line : ui.edge);
    }
    const char *title = step_names[s->step], *body = "";
    char instructions[700];
    ph_control_icon step_icon = PH_ICON_PHONE;
    switch (s->step) {
    case PH_SETUP_PREPARE:
        snprintf(instructions, sizeof instructions,
                 "Settings > Accessibility > Touch > AssistiveTouch.\n"
                 "Turn AssistiveTouch on.\nTurn Dwell Control off.\n"
                 "Leave Show Onscreen Keyboard off.\n\n"
                 "Alt+K shows or hides the iPhone keyboard.\n"
                 "PC keys use Bluetooth.\n%sPress Next when that is done.",
                 s->needs_calibration ? "Leave Tracking Sensitivity as it is.\n" : "");
        body = instructions;
        break;
    case PH_SETUP_BLUETOOTH:
        title = "Connect Bluetooth";
        step_icon = PH_ICON_BLUETOOTH;
#ifndef _WIN32
        body = "On iPhone: Settings > Bluetooth.\n"
               "Select Porthole under Other Devices.\n\n"
               "Wait for Bluetooth to connect, then choose Next.\n"
               "If pairing fails, forget the old Porthole entry and pair again.";
#endif
        break;
    case PH_SETUP_MIRROR:
        step_icon = PH_ICON_MONITOR;
        break;
    case PH_SETUP_CALIBRATE:
        step_icon = PH_ICON_MOUSE;
        body = "Open Calculator on your iPhone and leave it on that screen.\n"
               "Keep the iPhone still while Porthole moves the pointer to three targets.\n\n"
               "Porthole saves the alignment once it confirms all three targets.";
        break;
    case PH_SETUP_FINISH:
        step_icon = PH_ICON_CHECK;
        if (s->controls) {
            snprintf(instructions, sizeof instructions,
                     "Point, click, drag, and type in the shared screen.\n"
                     "Find keyboard shortcuts in Settings > Help and shortcuts.%s",
                     s->needs_calibration
                         ? "\n\nOptional: assign AssistiveTouch buttons 3 to 6 to App Switcher, Control Center, Notifications, and Screenshot."
                         : "");
            body = instructions;
        } else {
            body = "Your iPhone screen is shared.";
        }
        break;
    }
    int title_y = top + (frame.wide ? 52 : 64);
    int badge = frame.wide ? 36 : 30;
    int title_font = PH_TEXT(frame.wide ? 28 : 22, PH_FONT_SEMIBOLD);
    ph_icon_badge(w->renderer, step_icon, (SDL_Rect){margin, title_y, badge, badge}, 8, dark);
    int label_y = title_y + SDL_max(0, (badge - ph_text_line_height(title_font)) / 2);
    int y = draw_text(w->renderer, title, margin + badge + 10, label_y, content_width - badge - 10,
                      title_font, ui.ink);
    y = SDL_max(y, title_y + badge) + 20;
    SDL_Rect viewport = {margin, y, content_width, SDL_max(1, buttons[1].y - y - 20)};
    ph_setup_action primary = ph_setup_primary_action(s);
    char status[160] = "";
    if (s->step == PH_SETUP_BLUETOOTH)
        snprintf(status, sizeof status, "Bluetooth: %s", s->bluetooth_ready ? "connected" :
                    w->control_detail[0] ? w->control_detail : "waiting for Bluetooth");
    else if (s->step == PH_SETUP_MIRROR)
        snprintf(status, sizeof status, "Screen: %s", !s->mirroring ? "waiting for screen broadcast"
                 : s->controls && !s->bluetooth_ready ? "connected · verify Bluetooth on iPhone"
                                                      : "connected");
    else if (s->step == PH_SETUP_CALIBRATE && primary != PH_SETUP_ACTION_RECOVER)
        snprintf(status, sizeof status, "%u of %d targets confirmed", s->target, PH_SETUP_TARGETS);
    char target_error[160];
    const char *error = "";
    switch (s->error) {
    case PH_SETUP_OK: break;
    case PH_SETUP_SCREEN_LOST:
        error = "Screen sharing stopped. Start the broadcast again on your iPhone.";
        break;
    case PH_SETUP_CONTROLS_LOST:
        error = "Bluetooth controls stopped. Reconnect Bluetooth, then open Mouse and keyboard in Porthole on your iPhone and tap Verify Bluetooth if available.";
        break;
    case PH_SETUP_CONTROL_TIMEOUT:
        error = "Bluetooth did not acknowledge the pointer movement. Check the connection in Bluetooth setup.";
        break;
    case PH_SETUP_LAYOUT_UNSUPPORTED:
        error = "The shared picture changed layout. Open Calculator on the iPhone, then retry.";
        break;
    case PH_SETUP_SAVE_FAILED:
        error = "The targets passed, but Porthole couldn’t save the result. Check the configuration folder.";
        break;
    case PH_SETUP_CANCELED:
        error = "The pointer check was interrupted. Retry when this window is active.";
        break;
    case PH_SETUP_POINTER_NOT_SEEN:
        snprintf(target_error, sizeof target_error,
                 "Porthole couldn’t see the pointer in the shared screen at target %u of %d.",
                 s->target + 1, PH_SETUP_TARGETS);
        error = target_error;
        break;
    case PH_SETUP_POINTER_UNCONFIRMED:
        if (s->target < PH_SETUP_TARGETS) {
            snprintf(target_error, sizeof target_error,
                     "Porthole saw the pointer but couldn’t align it with target %u of %d.",
                     s->target + 1, PH_SETUP_TARGETS);
            error = target_error;
        } else {
            error = "The measured alignment was outside the supported range. Retry without changing Tracking Sensitivity.";
        }
        break;
    }
    const char *pc = w->pc_name[0] ? w->pc_name : "Porthole";
    if (s->step == PH_SETUP_MIRROR) {
        snprintf(instructions, sizeof instructions,
                 "Open Porthole on your iPhone. Scan this PC’s QR code or select it if it’s saved.\n\n%s"
                 "Select Share screen, then Start Broadcast. Keep both devices on the same Wi-Fi network.",
                 s->controls ? "Open Mouse and keyboard and tap Verify Bluetooth if available.\n\n" : "");
        if (w->code_open && w->pull_hint[0]) {
            size_t used = strlen(instructions);
            snprintf(instructions + used, sizeof instructions - used, "\n\n%s · %s",
                     pc, w->pull_hint);
        }
        body = instructions;
    } else if (s->step == PH_SETUP_BLUETOOTH) {
#ifdef _WIN32
        snprintf(instructions, sizeof instructions,
                 "On iPhone: Settings > Bluetooth.\n"
                 "Select %s under Other Devices and accept the Windows pairing prompt.\n\n"
                 "Wait for Bluetooth to connect, then choose Next.\n"
                 "If pairing fails, remove the old entry on both devices and pair again.", pc);
        body = instructions;
#endif
    }
    if (primary == PH_SETUP_ACTION_RECOVER || s->error == PH_SETUP_LAYOUT_UNSUPPORTED)
        body = "";
    int body_h = text_height(body, viewport.w, PH_TEXT(15, PH_FONT_REGULAR));
    int status_h = status[0] ? 18 + text_height(status, viewport.w - 16, PH_TEXT(13, PH_FONT_MEDIUM)) : 0;
    int error_h = error[0] ? 18 + text_height(error, viewport.w, PH_TEXT(13, PH_FONT_REGULAR)) : 0;
    bool good = (s->step == PH_SETUP_BLUETOOTH && s->bluetooth_ready)
                || (s->step == PH_SETUP_MIRROR && s->mirroring && (!s->controls || s->bluetooth_ready))
                || (s->step == PH_SETUP_CALIBRATE && s->calibrated);
    modal_range(w, body_h + status_h + error_h, viewport.h);
    SDL_RenderSetClipRect(w->renderer, &viewport);
    y = viewport.y - w->modal_scroll;
    if (error[0])
        y = draw_text(w->renderer, error, viewport.x, y, viewport.w, PH_TEXT(13, PH_FONT_MEDIUM),
                      ui.warning) + 18;
    y = draw_text(w->renderer, body, viewport.x, y, viewport.w, PH_TEXT(15, PH_FONT_REGULAR), ui.ink);
    if (status[0]) {
        rounded(w->renderer, (SDL_Rect){viewport.x, y + 23, 8, 8}, 4, good ? ui.success : ui.muted);
        y = draw_text(w->renderer, status, viewport.x + 16, y + 18, viewport.w - 16,
                      PH_TEXT(13, PH_FONT_MEDIUM), good ? ui.success : ui.muted);
    }
    SDL_RenderSetClipRect(w->renderer, NULL);
    draw_scrollbar(w, viewport);
    const char *next = primary == PH_SETUP_ACTION_RECOVER
                           ? (s->mirroring ? "Bluetooth setup" : "Share screen")
                       : s->step == PH_SETUP_FINISH ? "Finish"
                       : s->calibrating ? "Wait"
                       : s->step == PH_SETUP_CALIBRATE && !s->calibrated
                             ? s->error != PH_SETUP_OK ? "Retry check" : "Start" : "Next";
    const char *labels[] = {"Close setup", "Back", next};
    accessible_chrome(w, (SDL_Rect){margin, top + 22, content_width, title_y + badge - top - 22},
                      CHROME_NONE, (uint64_t)s->step, heading, title, false, false, false);
    if (body[0])
        accessible_chrome(w, viewport, CHROME_NONE, (uint64_t)s->step, "Setup instructions", body,
                          false, false, false);
    if (error[0])
        accessible_chrome(w, viewport, CHROME_NONE, (uint64_t)s->step, "Setup error", error,
                          false, false, false);
    if (status[0])
        accessible_chrome(w, viewport, CHROME_NONE, (uint64_t)s->step, "Setup status", status,
                          false, false, false);
    dismiss_icon(w->renderer, buttons[0], ui.accent_line);
    for (int i = 1; i < 3; i++)
        draw_button(w, buttons[i], labels[i], i == 2,
                    i == 2 && primary == PH_SETUP_ACTION_NONE, false);
    for (int i = 0; i < 3; i++) {
        int action = CHROME_SETUP_CLOSE + i;
        accessible_chrome(w, buttons[i], action, (uint64_t)s->step, labels[i], NULL,
                          i == 2 && primary == PH_SETUP_ACTION_NONE, false, false);
        draw_chrome_focus(w, buttons[i], action, ui.accent_line);
    }

}

static void diagnostic_line(char out[160], const char *name, const ph_metric_summary *value)
{
    if (value->known)
        snprintf(out, 160, "%s: %.0f ms (p95 %.0f)", name, value->last_ms, value->p95_ms);
    else
        snprintf(out, 160, "%s: --", name);
}

static void draw_diagnostics(ph_window *w, int width, int height, int top)
{
    dialog_colors ui = dialog_theme(w);
    int scale = 1, margin = 16;
    bool wide = width >= 700;
    char lines[8][160];
    const char *note = "Local measurements. Helper ACK excludes radio and iPhone latency.";
    int y, i;

    if (w->metrics.fps_known)
        snprintf(lines[0], sizeof lines[0], "Video %.1f fps", w->metrics.fps);
    else
        snprintf(lines[0], sizeof lines[0], "Video fps --");
    diagnostic_line(lines[1], "Decode", &w->metrics.receive_to_decode);
    diagnostic_line(lines[2], "Present", &w->metrics.receive_to_present);
    diagnostic_line(lines[3], "Input", &w->metrics.input_handoff);
    diagnostic_line(lines[4], "Helper ACK", &w->metrics.helper_ack);
    if (w->metrics.bluetooth_interval_known)
        snprintf(lines[5], sizeof lines[5], "Bluetooth %.2f ms", w->metrics.bluetooth_interval_ms);
    else
        snprintf(lines[5], sizeof lines[5], "Bluetooth not measured");
    snprintf(lines[6], sizeof lines[6], "HID pending %zu, expired %llu", w->metrics.pending_acks,
             (unsigned long long)w->metrics.acks_expired);
    snprintf(lines[7], sizeof lines[7], "Queue %u, discarded %llu, replaced %llu", w->queued_packets,
             (unsigned long long)w->discarded_packets, (unsigned long long)w->superseded_frames);
    int inner = width - 4 * margin;
    int col = wide ? (inner - margin) / 2 : inner;
    int left_h = 0, right_h = 0;
    for (i = 0; i < 8; i++) {
        int line_h = text_height(lines[i], col, scale);
        if (wide && i >= 4) right_h += line_h; else left_h += line_h;
    }
    int rows_h = left_h > right_h ? left_h : right_h;
    int panel_h = 2 * margin + ph_text_line_height(2) + 12 + rows_h +
                  12 + text_height(note, inner, 1);
    if (panel_h > height - top - 2 * margin) panel_h = height - top - 2 * margin;
    SDL_Rect panel = {margin, top + margin, width - 2 * margin, panel_h};
    accessible_chrome(w, panel, CHROME_NONE, 0, "Connection statistics", note,
                      false, false, false);
    for (size_t index = 0; index < SDL_arraysize(lines); index++)
        accessible_chrome(w, panel, CHROME_NONE, 0, lines[index], NULL, false, false, false);
    SDL_Rect close = {width - 58, top + 20, 28, 28};
    accessible_chrome(w, close, CHROME_DISMISS_STATS, 0, "Close connection statistics", NULL,
                      false, false, false);
    rounded(w->renderer, panel, 9, ui.edge);
    rounded(w->renderer, (SDL_Rect){panel.x + 1, panel.y + 1, panel.w - 2, panel.h - 2}, 8,
            ui.surface);
    SDL_Rect clip = {panel.x + margin, panel.y + margin, inner, panel.h - 2 * margin};
    SDL_RenderSetClipRect(w->renderer, &clip);
    y = draw_text(w->renderer, "Connection statistics", clip.x, clip.y, inner, 2, ui.ink) + 12;
    int left = y, right = y;
    for (i = 0; i < 8; i++) {
        if (wide && i >= 4)
            right =
                draw_text(w->renderer, lines[i], clip.x + col + margin, right, col, scale, ui.ink);
        else
            left = draw_text(w->renderer, lines[i], clip.x, left, col, scale, ui.ink);
    }
    y = left > right ? left : right;
    draw_text(w->renderer, note, clip.x, y + 12, inner, 1, ui.muted);
    SDL_RenderSetClipRect(w->renderer, NULL);
    dismiss_icon(w->renderer, close, ui.accent_line);
    draw_chrome_focus(w, close, CHROME_DISMISS_STATS, ui.accent_line);
}

#ifdef _WIN32
static bool set_native_window_icons(ph_window *w, UINT dpi)
{
    HINSTANCE instance = GetModuleHandleW(NULL);
    HICON small = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetricsForDpi(SM_CXSMICON, dpi),
                                   GetSystemMetricsForDpi(SM_CYSMICON, dpi), 0);
    HICON large = (HICON)LoadImageW(instance, MAKEINTRESOURCEW(1), IMAGE_ICON,
                                   GetSystemMetricsForDpi(SM_CXICON, dpi),
                                   GetSystemMetricsForDpi(SM_CYICON, dpi), 0);
    if (!small || !large) {
        if (small)
            DestroyIcon(small);
        if (large)
            DestroyIcon(large);
        return false;
    }
    SendMessageW(w->hwnd, WM_SETICON, ICON_SMALL, (LPARAM)small);
    SendMessageW(w->hwnd, WM_SETICON, ICON_BIG, (LPARAM)large);
    if (w->small_icon)
        DestroyIcon(w->small_icon);
    if (w->large_icon)
        DestroyIcon(w->large_icon);
    w->small_icon = small;
    w->large_icon = large;
    return true;
}
#endif

static void layout_size(const ph_window *w, int *width, int *height)
{
    int ww, wh;
    SDL_GetWindowSize(w->window, &ww, &wh);
    *width = ph_display_units(ww, 1.0f / w->content_scale);
    *height = ph_display_units(wh, 1.0f / w->content_scale);
}

static int bar_output_px(int bar_h, int layout_h, int out_h)
{
    if (!bar_h)
        return 0;
    int bar = bar_h * out_h / SDL_max(1, layout_h);
    if (bar < 1)
        bar = 1;
    if (out_h > 4 && bar > out_h - 4)
        bar = out_h / 4;
    return bar;
}

static void chrome_buttons(const ph_window *w, int win_w, SDL_Rect buttons[3])
{
    int btn = caption_reserve(w) / 3;
    for (int i = 0; i < 3; i++)
        buttons[i] = (SDL_Rect){win_w - (3 - i) * btn, 0, btn, PH_WINDOW_BAR_PX};
}

static void toolbar_buttons(int width, SDL_Rect buttons[3])
{
    buttons[0] = (SDL_Rect){0, 0, 0, 0};
    buttons[1] = (SDL_Rect){width - 156, 0, 32, PH_WINDOW_BAR_PX};
    buttons[2] = (SDL_Rect){0, 0, 0, 0};
}

static bool mirror_chrome(const ph_window *w)
{
    return w->has_picture && !w->help_visible && !w->setup.visible && !w->diagnostics_visible &&
           !w->pairing_visible;
}

static bool fullscreen_mirror(const ph_window *w)
{
    return mirror_chrome(w) && (SDL_GetWindowFlags(w->window) & SDL_WINDOW_FULLSCREEN);
}

static bool chrome_visible(const ph_window *w)
{
    return !fullscreen_mirror(w) || (w->fullscreen_chrome && !w->snip_open);
}

static int content_top(const ph_window *w)
{
    return fullscreen_mirror(w) ? 0 : PH_WINDOW_BAR_PX;
}

static int rail_span(const ph_window *w)
{
    return w->rail_open && mirror_chrome(w) && !fullscreen_mirror(w) ? RAIL_W : 0;
}

static bool full_window(const ph_window *w)
{
    if (SDL_GetWindowFlags(w->window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN))
        return true;
#ifdef _WIN32
    return w->hwnd && IsZoomed(w->hwnd);
#else
    return false;
#endif
}

static int windowed_side_pane_w(const ph_window *w)
{
    return w->settings_visible ? (w->settings_width ? w->settings_width : 380)
                               : w->transfers_open ? TRANSFERS_W : 0;
}

static int side_panels_w(const ph_window *w)
{
    if (!mirror_chrome(w))
        return 0;
    int pane = windowed_side_pane_w(w);
    int resized = w->settings_visible ? w->full_settings_width : w->full_transfers_width;
    if (pane && resized && full_window(w))
        pane = resized;
    return rail_span(w) + pane;
}

static int min_pane_width(const ph_window *w)
{
    return w->settings_visible ? MIN_MIRROR_SETTINGS_W : TRANSFERS_W;
}

static int max_pane_width(const ph_window *w, int available, int height)
{
    int preview = MIN_MIRROR_PREVIEW_W;
    int picture_height = height - content_top(w);
    if (picture_height > 0 && w->screen.w > 0 && w->screen.h > 0) {
        int64_t fitted = ((int64_t)picture_height * w->screen.w + w->screen.h - 1) / w->screen.h;
        preview = (int)SDL_clamp(fitted, (int64_t)MIN_MIRROR_PREVIEW_W, (int64_t)(available - min_pane_width(w)));
    }
    return available - preview;
}

static int picture_column_w(const ph_window *w, int win_w)
{
    int panels = side_panels_w(w);
    int rail = rail_span(w);
    int pane = panels - rail;
    int available = SDL_max(0, win_w - rail);
    if (!pane)
        return available;
    /* A narrow window shows the panel full width. */
    if (available < MIN_MIRROR_PREVIEW_W + (full_window(w) ? min_pane_width(w) : 260))
        return 0;
    if (full_window(w)) {
        int height;
        SDL_GetWindowSize(w->window, NULL, &height);
        height = ph_display_units(height, 1.0f / w->content_scale);
        pane = SDL_clamp(pane, min_pane_width(w), max_pane_width(w, available, height));
    }
    return SDL_max(MIN_MIRROR_PREVIEW_W, available - pane);
}

static int rail_x(const ph_window *w, int width)
{
    int column = picture_column_w(w, width);
    return fullscreen_mirror(w) ? SDL_max(0, column - RAIL_W) : column;
}

static bool over_rail(const ph_window *w, int width, int x)
{
    if (!w->rail_open)
        return false;
    int left = rail_x(w, width);
    return x >= left && x < left + RAIL_W;
}

static bool over_fullscreen_chrome(const ph_window *w, int width, int x, int y)
{
    return fullscreen_mirror(w) && chrome_visible(w) &&
           (y < PH_WINDOW_BAR_PX || over_rail(w, width, x));
}

static SDL_Rect pane_divider(const ph_window *w, int width, int height)
{
    int rail = rail_span(w);
    int top = content_top(w);
    bool open = w->settings_visible ? (w->page == PH_WORKSPACE_HOME || w->page == PH_WORKSPACE_HISTORY)
                                    : w->transfers_open;
    if (!open || !w->workspace || !mirror_chrome(w) || w->snip_open || !full_window(w) ||
        width - rail <= MIN_MIRROR_PREVIEW_W + min_pane_width(w) || height <= top ||
        max_pane_width(w, width - rail, height) <= min_pane_width(w))
        return (SDL_Rect){0};
    return (SDL_Rect){picture_column_w(w, width) + rail - PANE_DIVIDER_W / 2,
                      top, PANE_DIVIDER_W, height - top};
}

static SDL_Rect rail_toggle_box(const ph_window *w, int win_w)
{
    return (SDL_Rect){win_w - caption_reserve(w) - 9 - 2 * 32, 4, 30, PH_WINDOW_BAR_PX - 8};
}

static SDL_Rect transfers_toggle_box(const ph_window *w, int win_w)
{
    return (SDL_Rect){win_w - caption_reserve(w) - 9 - 32, 4, 30, PH_WINDOW_BAR_PX - 8};
}

/* Home, App Switcher, Control Center, Notifications | Full screen, Screenshot, Screen snip | Volume | Feed. */
enum { RAIL_FULLSCREEN = 4, RAIL_SNIP = 6, RAIL_VOLUME_UP, RAIL_VOLUME_DOWN, RAIL_FEED, RAIL_ACTIONS };
enum { RAIL_BUTTON_H = 40, RAIL_BOTTOM_PAD = 4 };
static const ph_control_icon action_icons[RAIL_ACTIONS] = {
    PH_ICON_HOME, PH_ICON_APPS, PH_ICON_SLIDERS, PH_ICON_BELL, [RAIL_FULLSCREEN + 1] = PH_ICON_SHOT, PH_ICON_SNIP,
    PH_ICON_VOLUP, PH_ICON_VOLDOWN, PH_ICON_FEED
};
static const SDL_Scancode action_shortcuts[RAIL_ACTIONS] = {
    SDL_SCANCODE_H, SDL_SCANCODE_S, SDL_SCANCODE_C, SDL_SCANCODE_N,
    SDL_SCANCODE_UNKNOWN, SDL_SCANCODE_P, SDL_SCANCODE_F7, SDL_SCANCODE_UP, SDL_SCANCODE_DOWN, SDL_SCANCODE_F4
};
static int rail_action_offset(int index)
{
    static const int group_gap[RAIL_ACTIONS] = {0, 0, 0, 0, 1, 1, 1, 2, 2, 3};
    return 10 + index * 44 + group_gap[index] * 13;
}

static int rail_height(void)
{
    return rail_action_offset(RAIL_ACTIONS - 1) + RAIL_BUTTON_H + RAIL_BOTTOM_PAD;
}

static SDL_Rect action_box(int x, int index, int window_height)
{
    int offset = rail_action_offset(index);
    int natural_height = rail_height();
    int height = SDL_clamp(window_height - PH_WINDOW_BAR_PX, 0, natural_height);
    /* A small work area or a tiled window can be shorter than the normal rail. */
    int top = offset * height / natural_height;
    int bottom = (offset + RAIL_BUTTON_H) * height / natural_height;
    return (SDL_Rect){x + 8, PH_WINDOW_BAR_PX + top, 44, bottom - top};
}

typedef struct transfer_boxes {
    int x, width;
    SDL_Rect files, clip, card, cancel, drop;
} transfer_boxes;

static transfer_boxes transfers_layout(const ph_window *w, int win_w, int win_h)
{
    transfer_boxes t;
    t.x = picture_column_w(w, win_w) + rail_span(w);
    t.width = win_w - t.x;
    int inner = t.width - 32;
    int top = content_top(w);
    t.files = (SDL_Rect){t.x + 16 + 3, top + 50, inner / 2 - 3, 28};
    t.clip = (SDL_Rect){t.x + 16 + inner / 2, top + 50, inner / 2 - 3, 28};
    t.card = (SDL_Rect){t.x + 16, top + 96, inner, 74};
    t.cancel = (SDL_Rect){t.card.x + t.card.w - 66, t.card.y + 10, 56, 24};
    t.drop = (SDL_Rect){t.x + 16, win_h - 16 - 92, inner, 92};
    return t;
}

static int chrome_at(const ph_window *w, int win_w, int win_h, int x, int y)
{
    SDL_Rect buttons[3];
    SDL_Point point = {x, y};
    if (x < 0 || x >= win_w || y < 0 || y >= win_h) return CHROME_NONE;
    int top = PH_WINDOW_BAR_PX;
    if (y < top && chrome_visible(w)) {
        chrome_buttons(w, win_w, buttons);
        for (int i = 0; i < 3; i++)
            if (SDL_PointInRect(&point, &buttons[i])) return CHROME_MIN + i;
        if (mirror_chrome(w)) {
            SDL_Rect record = {live_settings_box(w, win_w).x - 32, 3, 28, 26};
            if (w->recording && SDL_PointInRect(&point, &record))
                return CHROME_STOP_RECORDING;
            SDL_Rect rail = rail_toggle_box(w, win_w);
            SDL_Rect transfers = transfers_toggle_box(w, win_w);
            SDL_Rect gear = live_settings_box(w, win_w);
            if (SDL_PointInRect(&point, &gear)) return CHROME_SETTINGS;
            if (SDL_PointInRect(&point, &rail))
                return CHROME_RAIL;
            if (SDL_PointInRect(&point, &transfers)) return CHROME_TRANSFERS;
        } else if (!w->workspace) {
            toolbar_buttons(win_w, buttons);
            for (int i = 0; i < 3; i++)
                if (SDL_PointInRect(&point, &buttons[i])) return CHROME_SETUP + i;
        }
        return (SDL_GetWindowFlags(w->window) & SDL_WINDOW_FULLSCREEN) ? CHROME_PANEL : CHROME_DRAG;
    }
    if (w->diagnostics_visible &&
        SDL_PointInRect(&point, &(SDL_Rect){win_w - 58, top + 20, 28, 28}))
        return CHROME_DISMISS_STATS;
    if (w->settings_visible && !w->workspace)
        return settings_hit(w, win_w, win_h, point);
    if (mirror_chrome(w)) {
        int column = picture_column_w(w, win_w);
        if (chrome_visible(w) && over_rail(w, win_w, x)) {
            int left = rail_x(w, win_w);
            for (int i = 0; i < RAIL_ACTIONS; i++) {
                SDL_Rect box = action_box(left, i, win_h);
                if (box.h >= 3 && SDL_PointInRect(&point, &box))
                    return CHROME_ACT + i;
            }
            return CHROME_PANEL;
        }
        if (!w->settings_visible && w->transfers_open &&
            x >= column + rail_span(w)) {
            transfer_boxes t = transfers_layout(w, win_w, win_h);
            if (SDL_PointInRect(&point, &t.files))
                return CHROME_TAB_FILES;
            if (SDL_PointInRect(&point, &t.clip))
                return CHROME_TAB_CLIP;
            return CHROME_PANEL;
        }
    }
    if (!w->has_picture && !w->help_visible && !w->setup.visible) {
        connect_boxes g = connect_layout(win_w, win_h, top);
        char address[80], code[40];
        hint_fields(w, address, sizeof address, code, sizeof code);
        if (SDL_PointInRect(&point, &g.copy)) return address[0] ? CHROME_COPY : CHROME_NONE;
        if (SDL_PointInRect(&point, &g.setup)) return CHROME_SETUP;
        if (SDL_PointInRect(&point, &g.help)) return CHROME_HELP;
        if (SDL_PointInRect(&point, &g.stats)) return CHROME_STATS;
        if (SDL_PointInRect(&point, &g.fresh)) return address[0] ? CHROME_NEW_CODE : CHROME_NONE;
        if (SDL_PointInRect(&point, &g.gear)) return CHROME_SETTINGS;
    }
    return CHROME_NONE;
}

/* Chrome is drawn in window points and then scaled. Snap each mark onto whole
 * output pixels so a 150% display does not smear a 1px icon. */
static void crisp_rect(SDL_Renderer *renderer, int x, int y, int w, int h, SDL_Rect *out,
                        float *sx, float *sy)
{
    SDL_RenderGetScale(renderer, sx, sy);
    if (*sx < 0.5f)
        *sx = 1;
    if (*sy < 0.5f)
        *sy = 1;
    out->x = (int)lroundf((float)x * *sx);
    out->y = (int)lroundf((float)y * *sy);
    out->w = (int)lroundf((float)(x + w) * *sx) - out->x;
    out->h = (int)lroundf((float)(y + h) * *sy) - out->y;
    if (out->w < 1)
        out->w = 1;
    if (out->h < 1)
        out->h = 1;
}

static void fill_px(SDL_Renderer *renderer, int x, int y, int w, int h)
{
    SDL_Rect rect;
    float sx, sy;

    if (w < 1)
        w = 1;
    if (h < 1)
        h = 1;
    crisp_rect(renderer, x, y, w, h, &rect, &sx, &sy);
    SDL_RenderSetScale(renderer, 1, 1);
    SDL_RenderFillRect(renderer, &rect);
    SDL_RenderSetScale(renderer, sx, sy);
}

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static void cov_put(float *c, int n, int x, int y, float v)
{
    if (x < 0 || y < 0 || x >= n || y >= n || v <= 0)
        return;
    if (v > c[y * n + x])
        c[y * n + x] = v > 1 ? 1 : v;
}

static void cov_capsule(float *c, int n, float x0, float y0, float x1, float y1, float rad)
{
    float dx = x1 - x0, dy = y1 - y0, len2 = dx * dx + dy * dy;
    int minx = (int)floorf(fminf(x0, x1) - rad - 1);
    int maxx = (int)ceilf(fmaxf(x0, x1) + rad + 1);
    int miny = (int)floorf(fminf(y0, y1) - rad - 1);
    int maxy = (int)ceilf(fmaxf(y0, y1) + rad + 1);
    int x, y;

    for (y = miny; y <= maxy; y++) {
        for (x = minx; x <= maxx; x++) {
            float t = len2 < 0.01f ? 0 : ((x + 0.5f - x0) * dx + (y + 0.5f - y0) * dy) / len2;
            float px, py, dist;
            t = clampf(t, 0, 1);
            px = x0 + t * dx;
            py = y0 + t * dy;
            dist = hypotf(x + 0.5f - px, y + 0.5f - py);
            cov_put(c, n, x, y, rad + 0.5f - dist);
        }
    }
}

static void cov_ring(float *c, int n, float cx, float cy, float r, float thick)
{
    float half = thick * 0.5f;
    int minx = (int)floorf(cx - r - half - 1), maxx = (int)ceilf(cx + r + half + 1);
    int miny = (int)floorf(cy - r - half - 1), maxy = (int)ceilf(cy + r + half + 1);
    int x, y;

    for (y = miny; y <= maxy; y++) {
        for (x = minx; x <= maxx; x++) {
            float dist = hypotf(x + 0.5f - cx, y + 0.5f - cy);
            float cover = fminf(r + half + 0.5f - dist, dist - (r - half - 0.5f));
            cov_put(c, n, x, y, cover);
        }
    }
}

static void cov_arc(float *c, int n, float cx, float cy, float r, float thick, float a0, float a1)
{
    float half = thick * 0.5f;
    int minx = (int)floorf(cx - r - half - 1), maxx = (int)ceilf(cx + r + half + 1);
    int miny = (int)floorf(cy - r - half - 1), maxy = (int)ceilf(cy + r + half + 1);
    int x, y;

    for (y = miny; y <= maxy; y++) {
        for (x = minx; x <= maxx; x++) {
            float dx = x + 0.5f - cx, dy = y + 0.5f - cy, ang = atan2f(dy, dx);
            float dist, cover;
            if (ang < a0)
                ang += 6.2831853f;
            if (ang < a0 || ang > a1)
                continue;
            dist = hypotf(dx, dy);
            cover = fminf(r + half + 0.5f - dist, dist - (r - half - 0.5f));
            cov_put(c, n, x, y, cover);
        }
    }
}

static void cov_rrect(float *c, int n, float x, float y, float w, float h, float rad, float thick)
{
    float r = rad < thick ? thick : rad;
    cov_capsule(c, n, x + r, y + thick * 0.5f, x + w - r, y + thick * 0.5f, thick * 0.5f);
    cov_capsule(c, n, x + r, y + h - thick * 0.5f, x + w - r, y + h - thick * 0.5f, thick * 0.5f);
    cov_capsule(c, n, x + thick * 0.5f, y + r, x + thick * 0.5f, y + h - r, thick * 0.5f);
    cov_capsule(c, n, x + w - thick * 0.5f, y + r, x + w - thick * 0.5f, y + h - r, thick * 0.5f);
    cov_ring(c, n, x + r, y + r, r - thick * 0.5f, thick);
    cov_ring(c, n, x + w - r, y + r, r - thick * 0.5f, thick);
    cov_ring(c, n, x + r, y + h - r, r - thick * 0.5f, thick);
    cov_ring(c, n, x + w - r, y + h - r, r - thick * 0.5f, thick);
}

/* Smooth icon in a 32-unit square, painted at the destination's real pixel size. */
static void paint_icon(SDL_Renderer *renderer, SDL_Rect dest, SDL_Color color,
                        void (*build)(float *cov, int n, int kind), int kind)
{
    float sx = 1, sy = 1;
    int n, i;
    float *cov;
    SDL_Surface *surface;
    SDL_Texture *tex;

    if (dest.w < 4 || dest.h < 4)
        return;
    SDL_Rect pixels;
    crisp_rect(renderer, dest.x, dest.y, dest.w, dest.h, &pixels, &sx, &sy);
    n = SDL_clamp(SDL_min(pixels.w, pixels.h), 1, 96);
    cov = calloc((size_t)n * (size_t)n, sizeof *cov);
    surface = SDL_CreateRGBSurfaceWithFormat(0, n, n, 32, SDL_PIXELFORMAT_RGBA32);
    if (!cov || !surface) {
        free(cov);
        if (surface)
            SDL_FreeSurface(surface);
        return;
    }
    build(cov, n, kind);
    for (i = 0; i < n * n; i++) {
        unsigned char *p = (unsigned char *)surface->pixels + i * 4;
        p[0] = p[1] = p[2] = 255;
        p[3] = (unsigned char)(clampf(cov[i], 0, 1) * 255);
    }
    tex = SDL_CreateTextureFromSurface(renderer, surface);
    SDL_FreeSurface(surface);
    free(cov);
    if (!tex)
        return;
    SDL_SetTextureBlendMode(tex, SDL_BLENDMODE_BLEND);
    SDL_SetTextureColorMod(tex, color.r, color.g, color.b);
    SDL_SetTextureScaleMode(tex, SDL_ScaleModeLinear);
    SDL_FRect output = ph_ui_pixel_rect(pixels.x, pixels.y, pixels.w, pixels.h, sx, sy);
    SDL_RenderCopyF(renderer, tex, NULL, &output);
    SDL_DestroyTexture(tex);
}

static float iu(int n, float u)
{
    return u * (float)n / 32.f;
}

enum { WINDOW_GLYPH_RESTORE = -1 };

static void icon_window(float *c, int n, int kind)
{
#ifdef _WIN32
    const float start = 6.5f, end = 25.5f, weight = 1.75f, radius = 0.85f;
#else
    const float start = 8, end = 24, weight = 2.1f, radius = 2.2f;
#endif
    if (kind == CHROME_MIN) {
        cov_capsule(c, n, iu(n, start), iu(n, 16), iu(n, end), iu(n, 16), iu(n, weight));
        return;
    }
    if (kind == CHROME_MAX) {
        cov_rrect(c, n, iu(n, start), iu(n, start), iu(n, end - start), iu(n, end - start),
                  iu(n, radius), iu(n, weight));
        return;
    }
    if (kind == WINDOW_GLYPH_RESTORE) {
        float step = 4.5f, side = end - start - step;
        cov_capsule(c, n, iu(n, start + step), iu(n, start), iu(n, end), iu(n, start), iu(n, weight));
        cov_capsule(c, n, iu(n, end), iu(n, start), iu(n, end), iu(n, end - step), iu(n, weight));
        cov_rrect(c, n, iu(n, start), iu(n, start + step), iu(n, side), iu(n, side),
                  iu(n, radius), iu(n, weight));
        return;
    }
    cov_capsule(c, n, iu(n, start), iu(n, start), iu(n, end), iu(n, end), iu(n, weight));
    cov_capsule(c, n, iu(n, end), iu(n, start), iu(n, start), iu(n, end), iu(n, weight));
}

static void icon_ready(float *c, int n, int kind)
{
    if (kind == 0) {
        cov_ring(c, n, iu(n, 16), iu(n, 22), iu(n, 1.5f), iu(n, 3));
        cov_arc(c, n, iu(n, 16), iu(n, 22), iu(n, 6), iu(n, 1.6f), -2.7f, -0.45f);
        cov_arc(c, n, iu(n, 16), iu(n, 22), iu(n, 10), iu(n, 1.6f), -2.7f, -0.45f);
        cov_arc(c, n, iu(n, 16), iu(n, 22), iu(n, 14), iu(n, 1.6f), -2.5f, -0.65f);
        return;
    }
    if (kind == 1) {
        cov_rrect(c, n, iu(n, 10), iu(n, 5), iu(n, 12), iu(n, 20), iu(n, 2), iu(n, 1.5f));
        cov_capsule(c, n, iu(n, 14), iu(n, 21), iu(n, 18), iu(n, 21), iu(n, 0.8f));
        return;
    }
    if (kind == 2) {
        cov_rrect(c, n, iu(n, 11), iu(n, 5), iu(n, 10), iu(n, 20), iu(n, 4), iu(n, 1.5f));
        cov_capsule(c, n, iu(n, 16), iu(n, 8), iu(n, 16), iu(n, 14), iu(n, 0.75f));
        return;
    }
    cov_capsule(c, n, iu(n, 8), iu(n, 13), iu(n, 8), iu(n, 19), iu(n, 1.6f));
    cov_capsule(c, n, iu(n, 8), iu(n, 13), iu(n, 14), iu(n, 10), iu(n, 1.15f));
    cov_capsule(c, n, iu(n, 8), iu(n, 19), iu(n, 14), iu(n, 22), iu(n, 1.15f));
    cov_capsule(c, n, iu(n, 14), iu(n, 10), iu(n, 14), iu(n, 22), iu(n, 1.15f));
    cov_arc(c, n, iu(n, 14), iu(n, 16), iu(n, 5), iu(n, 1.4f), -1.1f, 1.1f);
    cov_arc(c, n, iu(n, 14), iu(n, 16), iu(n, 8), iu(n, 1.4f), -0.9f, 0.9f);
}

static void draw_caption_button(SDL_Renderer *renderer, int kind, SDL_Rect box, bool hot,
                                bool restore, SDL_Color ink, SDL_Color hover)
{
    if (hot) {
#ifdef _WIN32
        if (kind == CHROME_CLOSE) {
            hover = (SDL_Color){210, 40, 40, 255};
            ink = color_on_ink;
        }
        rounded(renderer, box, 0, hover);
#else
        int side = 26;
        SDL_Rect circle = {box.x + (box.w - side) / 2, box.y + (box.h - side) / 2, side, side};
        rounded(renderer, circle, side / 2, hover);
#endif
    }
    int side = 16;
    SDL_Rect glyph = {box.x + (box.w - side) / 2, box.y + (box.h - side) / 2, side, side};
    paint_icon(renderer, glyph, ink, icon_window,
               restore && kind == CHROME_MAX ? WINDOW_GLYPH_RESTORE : kind);
}


static void stroke(SDL_Renderer *renderer, int x1, int y1, int x2, int y2);

typedef struct {
    SDL_Color bar, toolbar, ink, muted, divider, hover, connected;
    SDL_Color accent, accent_text, accent_line;
} chrome_colors;

static chrome_colors chrome_theme(bool dark)
{
    const ph_theme_colors *colors = ph_theme(dark);
    return (chrome_colors){colors->titlebar, colors->surface, colors->ink, colors->muted,
                           colors->border, colors->selected, colors->positive,
                           colors->accent, colors->accent_text, colors->accent_line};
}

/* 0 Settings (gear), 1 Controls (sliders), 2 Transfers (up and down arrows). */
static void bar_toggle(SDL_Renderer *r, SDL_Rect box, int kind, bool active, bool hot,
                       const chrome_colors *ui)
{
    if (hot)
        outline(r, box, 6, ui->muted, ui->hover);
    else if (active)
        rounded(r, box, 6, ui->hover);
    {
        SDL_Rect glyph = {box.x + (box.w - 16) / 2, box.y + (box.h - 16) / 2, 16, 16};
        ph_icon_draw(r,
                     kind == 0   ? PH_ICON_GEAR
                     : kind == 1 ? PH_ICON_SLIDERS
                                 : PH_ICON_TRANSFER,
                     glyph, ui->accent_line);
    }
}

static void draw_bar_tip(ph_window *w, SDL_Rect box, const char *label, int width,
                         const chrome_colors *ui)
{
    int font = PH_TEXT(12, PH_FONT_MEDIUM);
    int text_w = SDL_min(ph_text_width(label, font) + 2, width - 28);
    if (text_w < 1)
        return;
    int tip_w = text_w + 20;
    int x = SDL_clamp(box.x + (box.w - tip_w) / 2, 4, width - tip_w - 4);
    SDL_Rect tip = {x, box.y + box.h + 6, tip_w, ph_text_height(label, text_w, font) + 8};
    outline(w->renderer, tip, 7, ui->divider, ui->hover);
    draw_text(w->renderer, label, x + 10, tip.y + 4, text_w, font, ui->ink);
}

static void draw_bar(ph_window *w, int width, int height)
{
    bool live = mirror_chrome(w);
    (void)height;
    bool dark = ph_workspace_dark(w->workspace);
    chrome_colors ui = chrome_theme(dark);
    rounded(w->renderer, (SDL_Rect){0, 0, width, PH_WINDOW_BAR_PX}, 0, ui.bar);
    const int logo_height = PH_WINDOW_BAR_PX - 8;
    SDL_Rect lockup = {12, (PH_WINDOW_BAR_PX - logo_height) / 2,
                       logo_height * ph_brand_lockup_w / ph_brand_lockup_h, logo_height};
    SDL_Rect mark = {12, (PH_WINDOW_BAR_PX - 18) / 2, 18, 18};
    SDL_Texture *logo = dark ? w->mark_on_dark : w->mark;
    SDL_Texture *wordmark = dark ? w->lockup_on_dark : w->lockup;
    /* Keep a usable drag area between the full lockup and the caption controls. */
    const int drag_space = 160;
    bool show_lockup = wordmark && !w->mirroring && !w->has_picture &&
                       width - caption_reserve(w) >= lockup.x + lockup.w + drag_space;
    if (show_lockup)
        SDL_RenderCopy(w->renderer, wordmark, NULL, &lockup);
    else if (logo)
        SDL_RenderCopy(w->renderer, logo, NULL, &mark);
    if (live) {
        SDL_Rect rail = rail_toggle_box(w, width);
        SDL_Rect transfers = transfers_toggle_box(w, width);
        SDL_Rect gear = live_settings_box(w, width);
        const char *who = w->phone_label[0] ? w->phone_label : "Connected";
        int name_x = 52;
        int name_font = PH_TEXT(13, PH_FONT_MEDIUM);
        int name_y = (PH_WINDOW_BAR_PX - ph_text_line_height(name_font)) / 2;
        int stop_x = gear.x - 32;
        bool recording_label = w->recording &&
                               stop_x > name_x + ph_text_width(who, name_font) + 84;
        int name_right = w->recording ? stop_x - (recording_label ? 74 : 10) : gear.x - 10;
        if ((w->rail_open || w->transfers_open) && w->metrics.fps_known && w->metrics.fps > 0) {
            char fps[24];
            snprintf(fps, sizeof fps, "%.0f fps", w->metrics.fps);
            int fps_width = ph_text_width(fps, 1);
            int fps_x = name_right - fps_width;
            if (fps_x > name_x + 64) {
                draw_text(w->renderer, fps, fps_x, 6, fps_width + 2, 1, ui.muted);
                name_right = fps_x - 8;
            }
        }
        status_dot(w->renderer, name_x - 14, (PH_WINDOW_BAR_PX - 8) / 2,
                   ui.connected.r, ui.connected.g, ui.connected.b);
        if (name_right > name_x) {
            SDL_Rect name_clip = {name_x, name_y, name_right - name_x, ph_text_line_height(name_font)};
            SDL_RenderSetClipRect(w->renderer, &name_clip);
            draw_text(w->renderer, who, name_x, name_y, 160, name_font, ui.ink);
            SDL_RenderSetClipRect(w->renderer, NULL);
            accessible_chrome(w, name_clip, CHROME_NONE, 0, "Screen status", who, false, false, false);
        }
        if (w->recording) {
            SDL_Rect stop = {stop_x, 3, 28, 26};
            rounded(w->renderer, stop, 6, ui.hover);
            rounded(w->renderer, (SDL_Rect){stop.x + 9, stop.y + 8, 10, 10}, 2,
                    dark ? (SDL_Color){251, 99, 91, 255} : (SDL_Color){196, 43, 48, 255});
            if (recording_label)
                draw_text(w->renderer, "Recording", stop.x - 66, 8, 66, PH_TEXT(11, PH_FONT_MEDIUM),
                          ui.ink);
            if (!w->setup.visible && !w->diagnostics_visible) {
                accessible_chrome(w, stop, CHROME_STOP_RECORDING, 0, "Stop recording", NULL,
                                  false, false, false);
                draw_chrome_focus(w, stop, CHROME_STOP_RECORDING, ui.ink);
            }
        }
        bool transfers_active = w->settings_visible ? w->page == PH_WORKSPACE_HISTORY : w->transfers_open;
        bool transfers_hot = w->chrome_hover == CHROME_TRANSFERS;
        bar_toggle(w->renderer, rail, 1, w->rail_open, w->chrome_hover == CHROME_RAIL, &ui);
        bar_toggle(w->renderer, transfers, 2, transfers_active, transfers_hot, &ui);
        bar_toggle(w->renderer, gear, 0, w->settings_visible && w->page == PH_WORKSPACE_HOME,
                   w->chrome_hover == CHROME_SETTINGS, &ui);
        if (!w->setup.visible && !w->diagnostics_visible) {
            accessible_chrome(w, gear, CHROME_SETTINGS, 0, "Settings", NULL, false, true,
                              w->settings_visible && w->page == PH_WORKSPACE_HOME);
            accessible_chrome(w, transfers, CHROME_TRANSFERS, 0, "File transfers", NULL, false, true,
                              transfers_active);
            accessible_chrome(w, rail, CHROME_RAIL, 0, "Phone controls", NULL, false, true, w->rail_open);
            draw_chrome_focus(w, gear, CHROME_SETTINGS, ui.ink);
            draw_chrome_focus(w, transfers, CHROME_TRANSFERS, ui.ink);
            draw_chrome_focus(w, rail, CHROME_RAIL, ui.ink);
        }
        if (w->transfers_unseen && !transfers_active) {
            rounded(w->renderer, (SDL_Rect){transfers.x + transfers.w - 10, transfers.y + 1, 10, 10}, 5,
                    transfers_hot ? ui.hover : ui.bar);
            rounded(w->renderer, (SDL_Rect){transfers.x + transfers.w - 8, transfers.y + 3, 6, 6}, 3,
                    ui.connected);
        }
        rounded(w->renderer, (SDL_Rect){width - caption_reserve(w) - 5, 9, 1, PH_WINDOW_BAR_PX - 18},
                0, ui.divider);
    } else if (!w->workspace) {
        SDL_Rect buttons[3];
        toolbar_buttons(width, buttons);
        if (w->chrome_hover == CHROME_HELP)
            rounded(w->renderer, buttons[1], 0, ui.hover);
        draw_text(w->renderer, "?", buttons[1].x + 12, 6, 20, 1, ui.muted);
    }
    SDL_Rect caption[3];
    chrome_buttons(w, width, caption);
    int hover = w->chrome_hover;
    bool restore = (SDL_GetWindowFlags(w->window) & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN)) != 0;
#ifdef _WIN32
    if (native_caption(w)) {
        hover = w->caption_hover;
        restore = IsZoomed(w->hwnd) != 0;
    }
#endif
    for (int i = 0; i < 3; i++) {
        int kind = i + CHROME_MIN;
        draw_caption_button(w->renderer, kind, caption[i], hover == kind, restore, ui.ink, ui.hover);
        const char *label = i == 0 ? "Minimize" : i == 2 ? "Close" : restore ? "Restore" : "Maximize";
        accessible_chrome(w, caption[i], kind, 0, label, NULL, false, false, false);
        draw_chrome_focus(w, caption[i], kind, ui.ink);
    }
    if (!live || !dark)
        rounded(w->renderer, (SDL_Rect){0, PH_WINDOW_BAR_PX - 1, width, 1}, 0, ui.divider);
    if (hover >= CHROME_MIN && hover <= CHROME_CLOSE) {
        const char *label = hover == CHROME_MIN ? "Minimize"
                            : hover == CHROME_CLOSE ? "Close"
                            : restore ? "Restore" : "Maximize";
        draw_bar_tip(w, caption[hover - CHROME_MIN], label, width, &ui);
    } else if (live && w->chrome_hover == CHROME_STOP_RECORDING) {
        SDL_Rect stop = {live_settings_box(w, width).x - 32, 3, 28, 26};
        draw_bar_tip(w, stop, "Stop recording", width, &ui);
    } else if (live && w->chrome_hover == CHROME_SETTINGS)
        draw_bar_tip(w, live_settings_box(w, width), "Settings", width, &ui);
    else if (live && w->chrome_hover == CHROME_RAIL)
        draw_bar_tip(w, rail_toggle_box(w, width), w->rail_open ? "Hide toolbar" : "Show toolbar", width, &ui);
    else if (live && w->chrome_hover == CHROME_TRANSFERS)
        draw_bar_tip(w, transfers_toggle_box(w, width), w->settings_visible ? "File history" : "File transfers",
                     width, &ui);
    else if (w->diagnostics_visible && !w->help_visible && !w->setup.visible &&
             w->chrome_hover == CHROME_DISMISS_STATS)
        draw_bar_tip(w, (SDL_Rect){width - 58, PH_WINDOW_BAR_PX + 20, 28, 28},
                     "Close connection statistics", width, &ui);
}

static void toggle_zoom(SDL_Window *window)
{
    Uint32 flags = SDL_GetWindowFlags(window);

    if (flags & (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN_DESKTOP))
        SDL_RestoreWindow(window);
    else
        SDL_MaximizeWindow(window);
}

static void push_shortcut(ph_window *w, SDL_Scancode key, SDL_Keymod mod)
{
    /* Route clicks through the keyboard path so modal input cancellation is identical. */
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_KEYDOWN;
    event.key.windowID = SDL_GetWindowID(w->window);
    event.key.state = SDL_PRESSED;
    event.key.keysym.scancode = key;
    event.key.keysym.sym = SDL_GetKeyFromScancode(key);
    event.key.keysym.mod = mod;
    SDL_PushEvent(&event);
    event.type = SDL_KEYUP;
    event.key.state = SDL_RELEASED;
    SDL_PushEvent(&event);
}

static void set_window_size(ph_window *w, int width, int height)
{
    w->sized_w = width;
    w->sized_h = height;
    SDL_SetWindowSize(w->window, width, height);
}

#if defined(PH_HAVE_X11) && defined(SDL_VIDEO_DRIVER_X11) && !defined(_WIN32)
static bool x11_arranged(SDL_Window *window)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (!SDL_GetWindowWMInfo(window, &info) || info.subsystem != SDL_SYSWM_X11)
        return false;

    Display *display = info.info.x11.display;
    char *names[] = {"_NET_WM_STATE", "_NET_WM_STATE_MAXIMIZED_HORZ", "_NET_WM_STATE_MAXIMIZED_VERT"};
    Atom atoms[SDL_arraysize(names)], type;
    int format;
    unsigned long count, remaining;
    unsigned char *data = NULL;
    if (!XInternAtoms(display, names, SDL_arraysize(names), False, atoms) ||
        XGetWindowProperty(display, info.info.x11.window, atoms[0], 0, 32, False, XA_ATOM,
                           &type, &format, &count, &remaining, &data) != Success)
        return false;

    /* Muffin and other X11 managers can tile a window while maximizing only one axis. */
    bool arranged = false;
    if (type == XA_ATOM && format == 32) {
        const Atom *state = (const Atom *)data;
        for (unsigned long i = 0; i < count; i++)
            arranged |= state[i] == atoms[1] || state[i] == atoms[2];
    }
    XFree(data);
    return arranged;
}
#endif

static bool system_placed(const ph_window *w)
{
    if (SDL_GetWindowFlags(w->window) &
        (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_MINIMIZED))
        return true;
#ifdef _WIN32
    return w->hwnd && (IsZoomed(w->hwnd) || IsIconic(w->hwnd) ||
                       (w->is_arranged && w->is_arranged(w->hwnd)));
#elif defined(PH_HAVE_X11) && defined(SDL_VIDEO_DRIVER_X11)
    return x11_arranged(w->window);
#else
    return false;
#endif
}

static bool resize_for_panels(ph_window *w)
{
    int pane = windowed_side_pane_w(w);
    bool rail_changed = w->rail_open != w->windowed_rail_open;
    bool pane_changed = pane != w->windowed_pane_width;
    bool settings_changed = w->settings_visible != w->windowed_settings_open;
    if ((!rail_changed && !pane_changed && !settings_changed) ||
        !mirror_chrome(w) || system_placed(w))
        return false;

    SDL_Rect usable;
    bool have_usable = usable_bounds(w->window, &usable);
    ph_window_insets frame = frame_insets(w->window);
    int ww, wh, min_w, min_h;
    SDL_GetWindowSize(w->window, &ww, &wh);
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    int width = ww;
    if (rail_changed)
        width -= w->rail_expansion;
    if (pane_changed)
        width -= w->pane_expansion;
    width = SDL_max(0, width);
    int room = have_usable ? SDL_max(0, usable.w - frame.left - frame.right - width)
                           : ph_display_units(RAIL_W + pane, w->content_scale);
    if (rail_changed) {
        w->rail_expansion = w->rail_open ? SDL_min(room, ph_display_units(RAIL_W, w->content_scale)) : 0;
        width += w->rail_expansion;
        room -= w->rail_expansion;
    }
    if (pane_changed) {
        w->pane_expansion = SDL_min(room, ph_display_units(pane, w->content_scale));
        width += w->pane_expansion;
    }
    if (settings_changed) {
        if (w->settings_visible) {
            int wanted = ph_display_units(SETTINGS_MIN_H, w->content_scale);
            if (have_usable)
                wanted = SDL_min(wanted, SDL_max(1, usable.h - frame.top - frame.bottom));
            w->settings_height_expansion = SDL_max(0, wanted - wh);
            wh += w->settings_height_expansion;
        } else {
            wh -= w->settings_height_expansion;
            w->settings_height_expansion = 0;
        }
    }
    width = SDL_max(min_w, width);
    int height = SDL_max(min_h, wh);
    if (have_usable) {
        int x, y;
        SDL_GetWindowPosition(w->window, &x, &y);
        int left = usable.x + frame.left, top = usable.y + frame.top;
        x = SDL_clamp(x, left, SDL_max(left, usable.x + usable.w - frame.right - width));
        y = SDL_clamp(y, top, SDL_max(top, usable.y + usable.h - frame.bottom - height));
        SDL_SetWindowPosition(w->window, x, y);
    }
    w->windowed_rail_open = w->rail_open;
    w->windowed_pane_width = pane;
    w->windowed_settings_open = w->settings_visible;
    set_window_size(w, width, height);
    return true;
}

static void toggle_toolbar(ph_window *w)
{
    w->rail_open = !w->rail_open;
    update_minimum_size(w);
    resize_for_panels(w);
    ph_window_redraw(w);
}

static void toggle_transfers(ph_window *w)
{
    w->transfers_open = !w->transfers_open;
    resize_for_panels(w);
    ph_window_redraw(w);
}

ph_window *ph_window_create(const char *title)
{
    ph_window *w = calloc(1, sizeof *w);
    if (w)
        w->code_open = true;

    if (!w)
        return NULL;
    w->ctrl_command = true;
    w->release_blur = true;
    w->media_keys = true;
    w->sound_on = true;
    w->sound_mode = 1;
    w->picked_sound_mode = -1;
    w->transfer_percent = -1;
    Uint32 flags = SDL_WINDOW_RESIZABLE | SDL_WINDOW_ALLOW_HIGHDPI | SDL_WINDOW_HIDDEN | SDL_WINDOW_BORDERLESS;
    const char *driver = SDL_GetCurrentVideoDriver();
#ifdef _WIN32
    if (driver && strcmp(driver, "windows") == 0)
        title = PORTHOLE_NAME;
#elif defined(__linux__)
    w->desktop_resize = driver && (!strcmp(driver, "x11") || !strcmp(driver, "wayland"));
#else
    (void)driver;
#endif
    w->window = SDL_CreateWindow(title, SDL_WINDOWPOS_CENTERED, SDL_WINDOWPOS_CENTERED, WAITING_W,
                                 WAITING_H, flags);
    snprintf(w->title, sizeof w->title, "%s", title ? title : "Porthole");
    if (!w->window)
        goto fail;
    w->content_scale = ph_display_content_scale(w->window);
    /* No vsync: presenting a frame must not block this thread, which also forwards
     * mouse and keyboard input, for up to a whole display refresh. */
#if !defined(_WIN32)
    /* llvmpipe reports itself as accelerated OpenGL and otherwise starts one
     * raster thread per core for a single textured quad. */
    setenv("LP_NUM_THREADS", "4", 0);
#endif
    SDL_SetHint(SDL_HINT_RENDER_SCALE_QUALITY, "linear");
    SDL_SetHint(SDL_HINT_RENDER_VSYNC, "0");
    w->renderer = SDL_CreateRenderer(w->window, -1, SDL_RENDERER_ACCELERATED);
    if (!w->renderer) {
        PH_LOGW("no accelerated renderer (%s); using software rendering", SDL_GetError());
        w->renderer = SDL_CreateRenderer(w->window, -1, SDL_RENDERER_SOFTWARE);
    }
    if (!w->renderer)
        goto fail;
    {
        SDL_RendererInfo info;
        if (SDL_GetRendererInfo(w->renderer, &info) == 0)
            PH_LOGI("renderer %s (%s)", info.name,
                    (info.flags & SDL_RENDERER_ACCELERATED) ? "gpu" : "software");
    }
    w->workspace = ph_workspace_create();
    w->accessible_controls = calloc(PH_ACCESSIBILITY_MAX_CONTROLS, sizeof *w->accessible_controls);
#if defined(_WIN32) || defined(PH_HAVE_ATK)
    w->accessibility = ph_accessibility_attach(w->window, accessible_action, w);
#endif
#ifdef _WIN32
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    if (SDL_GetWindowWMInfo(w->window, &info) && info.subsystem == SDL_SYSWM_WINDOWS) {
        w->hwnd = info.info.win.window;
        HMODULE user32 = GetModuleHandleW(L"user32.dll");
        if (user32) {
            FARPROC arranged = GetProcAddress(user32, "IsWindowArranged");
            w->is_arranged = (BOOL (WINAPI *)(HWND))(void (WINAPI *)(void))arranged;
        }
        w->native_buttons = install_native_caption(w);
    }
#endif
    load_save_place(w);
    if (!ph_text_attach(w->renderer))
        goto fail;
    w->lockup = ph_ui_texture_from_rgba(w->renderer, ph_brand_lockup_light,
                                       ph_brand_lockup_w, ph_brand_lockup_h);
    w->lockup_on_dark = ph_ui_texture_from_rgba(w->renderer, ph_brand_lockup_dark,
                                               ph_brand_lockup_w, ph_brand_lockup_h);
    w->mark = ph_ui_texture_from_rgba(w->renderer, ph_titlebar_mark_light,
                                     PH_TITLEBAR_MARK_SIZE, PH_TITLEBAR_MARK_SIZE);
    w->mark_on_dark = ph_ui_texture_from_rgba(w->renderer, ph_titlebar_mark_dark,
                                             PH_TITLEBAR_MARK_SIZE, PH_TITLEBAR_MARK_SIZE);
#ifdef _WIN32
    if (!w->hwnd || !set_native_window_icons(w, GetDpiForWindow(w->hwnd)))
#endif
    {
        SDL_Surface *icon = SDL_CreateRGBSurfaceWithFormatFrom(
            (void *)ph_app_icon, ph_app_icon_size, ph_app_icon_size, 32, ph_app_icon_size * 4,
            SDL_PIXELFORMAT_RGBA32);
        if (icon) {
            SDL_SetWindowIcon(w->window, icon);
            SDL_FreeSurface(icon);
        }
    }
    place_waiting(w);
    if (SDL_SetWindowHitTest(w->window, hit_edges, w) != 0)
        PH_LOGW("window edges cannot resize: %s", SDL_GetError());
    ph_window_redraw(w);
    return w;

fail:
    PH_LOGE("couldn't create the window: %s", SDL_GetError());
    ph_window_destroy(w);
    return NULL;
}

void ph_window_show(ph_window *w)
{
    if (!w || !w->window)
        return;
    if (!w->code_open && w->share_checked && !w->companion_connected)
        w->startup_reconnect_until = SDL_GetTicks64() + STARTUP_RECONNECT_MS;
    ph_window_redraw(w);
    SDL_ShowWindow(w->window);
}

void ph_window_set_title(ph_window *w, const char *title)
{
    snprintf(w->title, sizeof w->title, "%s", title ? title : "");
#ifdef _WIN32
    if (w->hwnd)
        return;
#endif
    SDL_SetWindowTitle(w->window, w->title);
}

void ph_window_set_status(ph_window *w, bool mirroring, bool control_ready, const char *detail)
{
    if (w->mirroring == mirroring && w->control_ready == control_ready
        && !strcmp(w->control_detail, detail ? detail : ""))
        return;
    w->mirroring = mirroring;
    w->control_ready = control_ready;
    snprintf(w->control_detail, sizeof w->control_detail, "%s", detail ? detail : "");
    ph_window_redraw(w);
}

void ph_window_set_input_policy(ph_window *w, bool bluetooth_ready, ph_control_policy policy)
{
    if (w->bluetooth_ready == bluetooth_ready && w->input_policy.managed == policy.managed &&
        w->input_policy.enabled == policy.enabled && w->input_policy.screen_only == policy.screen_only &&
        w->input_policy.verified == policy.verified)
        return;
    w->bluetooth_ready = bluetooth_ready;
    w->input_policy = policy;
    ph_window_redraw(w);
}

void ph_window_set_detail(ph_window *w, const char *detail)
{
    if (!w)
        return;
    snprintf(w->notice, sizeof w->notice, "%s", detail ? detail : "");
    w->notice_until = SDL_GetTicks64() + 4500;
    ph_window_set_status(w, w->mirroring, w->control_ready, detail);
}

void ph_window_set_pull_hint(ph_window *w, const char *hint)
{
    if (!w)
        return;
    snprintf(w->pull_hint, sizeof w->pull_hint, "%s", hint ? hint : "");
    if (w->help_visible || w->settings_visible || w->pairing_visible || !w->has_picture)
        ph_window_redraw(w);
}

void ph_window_set_pairing_status(ph_window *w, ph_origin_start_status status)
{
    if (w && w->pairing_status != status) {
        w->pairing_status = status;
        ph_window_redraw(w);
    }
}

bool ph_window_take_new_code(ph_window *w)
{
    if (!w || !w->new_code)
        return false;
    w->new_code = false;
    return true;
}

ph_window_action ph_window_take_action(ph_window *w)
{
    ph_window_action action;

    if (!w)
        return PH_WINDOW_ACTION_NONE;
    action = w->pending_action;
    w->pending_action = PH_WINDOW_ACTION_NONE;
    return action;
}

bool ph_window_ctrl_is_command(const ph_window *w)
{
    return !w || w->ctrl_command;
}

bool ph_window_release_on_blur(const ph_window *w)
{
    return !w || w->release_blur;
}

bool ph_window_relative(const ph_window *w)
{
    return w && w->relative;
}

void ph_window_set_prefs(ph_window *w, bool ctrl_command, bool release_blur, bool relative)
{
    if (!w)
        return;
    w->ctrl_command = ctrl_command;
    w->release_blur = release_blur;
    w->relative = relative;
}

void ph_window_note_transfer(ph_window *w, const char *line)
{
    if (!w || !line || !line[0])
        return;
    if (w->transfer_count == 6) {
        memmove(w->transfer_lines, w->transfer_lines + 1, 5 * sizeof w->transfer_lines[0]);
        w->transfer_count = 5;
    }
    snprintf(w->transfer_lines[w->transfer_count], sizeof w->transfer_lines[0], "%s", line);
    w->transfer_count++;
    w->transfer_active[0] = 0;
    if (!w->transfers_open)
        w->transfers_unseen = true;
    ph_window_redraw(w);
}

void ph_window_set_live_state(ph_window *w, bool feed, bool paused, bool sound_on)
{
    if (!w || (w->feed_on == feed && w->paused == paused && w->sound_on == sound_on))
        return;
    w->feed_on = feed;
    w->paused = paused;
    w->sound_on = sound_on;
    if (w->settings_visible)
        ph_window_redraw(w);
}

void ph_window_set_sound_mode(ph_window *w, int mode)
{
    if (!w || w->sound_mode == mode)
        return;
    w->sound_mode = mode;
    ph_window_redraw(w);
}

int ph_window_take_sound_mode(ph_window *w)
{
    if (!w)
        return -1;
    int mode = w->picked_sound_mode;
    w->picked_sound_mode = -1;
    return mode;
}

bool ph_window_media_keys(const ph_window *w)
{
    return !w || w->media_keys;
}

void ph_window_set_media_keys(ph_window *w, bool on)
{
    if (w)
        w->media_keys = on;
}

bool ph_window_settings_target(ph_window *w, int row, int side, int *x, int *y)
{
    int width = 1, height = 1, top;

    if (!w || !x || !y || row < -1 || row >= SET_ROWS)
        return false;
    load_save_place(w);
    layout_size(w, &width, &height);
    if (row == -1) {
        SDL_Rect done = settings_done_box(width);
        *x = ph_display_units(done.x + done.w / 2, w->content_scale);
        *y = ph_display_units(done.y + done.h / 2, w->content_scale);
        return true;
    }
    top = settings_top() - w->modal_scroll;
    for (int i = 0; i <= row; i++) {
        if (!setting_visible(w, i))
            continue;
        setting_box b = setting_layout(w, width, i, &top);
        if (i == row) {
            SDL_Rect c = setting_rows[i].kind == SET_CHOICE ? (side ? b.right : b.left) : b.control;
            int cy = c.y + c.h / 2;
            *x = ph_display_units(c.x + c.w / 2, w->content_scale);
            *y = ph_display_units(cy, w->content_scale);
            return cy < height;
        }
    }
    return false;
}

void ph_window_set_phone_name(ph_window *w, const char *name)
{
    if (!w)
        return;
    if (!name)
        name = "";
    if (!strcmp(w->phone_label, name))
        return;
    snprintf(w->phone_label, sizeof w->phone_label, "%s", name);
    ph_window_redraw(w);
}

void ph_window_set_code_open(ph_window *w, bool open)
{
    if (!w || w->code_open == open)
        return;
    w->code_open = open;
    if (open)
        w->startup_reconnect_until = 0;
    else
        w->pairing_visible = false;
    ph_window_redraw(w);
}

void ph_window_set_pc_name(ph_window *w, const char *name)
{
    if (!w || !name)
        return;
    snprintf(w->pc_name, sizeof w->pc_name, "%s", name);
    ph_window_redraw(w);
}

bool ph_window_connect_target(ph_window *w, ph_window_target target, int *x, int *y)
{
    int width = 1, height = 1;
    connect_boxes g;
    SDL_Rect box;

    if (!w || !x || !y || w->has_picture)
        return false;
    layout_size(w, &width, &height);
    g = connect_layout(width, height, PH_WINDOW_BAR_PX);
    switch (target) {
    case PH_TARGET_COPY: box = g.copy; break;
    case PH_TARGET_NEW_CODE: box = g.fresh; break;
    case PH_TARGET_SETUP: box = g.setup; break;
    case PH_TARGET_HELP: box = g.help; break;
    case PH_TARGET_STATS: box = g.stats; break;
    default: box = g.gear; break;
    }
    *x = ph_display_units(box.x + box.w / 2, w->content_scale);
    *y = ph_display_units(box.y + box.h / 2, w->content_scale);
    return true;
}

/* The address, code and certificate fingerprint for typing on the iPhone. */
void ph_window_open_manual_pairing(ph_window *w)
{
    if (!ph_window_has_pairing(w) || !w->workspace)
        return;
    ph_workspace_open_manual_pairing(w->workspace);
    ph_window_open_pairing(w);
}

bool ph_window_has_pairing(const ph_window *w)
{
    return w && w->code_open && w->pull_hint[0];
}

static void set_settings(ph_window *w, bool open)
{
    if (w->settings_visible == open)
        return;
    if (open && mirror_chrome(w)) {
        int width, height;
        SDL_Rect bounds;
        layout_size(w, &width, &height);
        int previous = w->transfers_open ? TRANSFERS_W : 0;
        int available = usable_bounds(w->window, &bounds)
                            ? ph_display_units(bounds.w, 1.0f / w->content_scale) : 1280;
        w->settings_width = SDL_clamp(available - width + previous, 380, 760);
    }
    w->settings_visible = open;
    resize_for_panels(w);
    ph_window_redraw(w);
}

static void open_view(ph_window *w, ph_workspace_view page, bool settings, int section)
{
    int previous_section = ph_workspace_current_section(w->workspace);
    if (w->page != page || w->settings_visible != settings ||
        (settings && page == PH_WORKSPACE_HOME && previous_section != section)) {
        if (w->navigation_depth == SDL_arraysize(w->navigation)) {
            w->navigation_depth--;
            memmove(w->navigation, w->navigation + 1,
                    w->navigation_depth * sizeof w->navigation[0]);
        }
        size_t next = w->navigation_depth++;
        w->navigation[next].page = w->page;
        w->navigation[next].section = previous_section;
        w->navigation[next].settings = w->settings_visible;
    }
    w->page = page;
    if (page == PH_WORKSPACE_HOME && previous_section != section)
        ph_workspace_open_section(w->workspace, section);
    set_settings(w, settings);
    ph_window_redraw(w);
}

static void close_view(ph_window *w)
{
    if (w->navigation_depth) {
        size_t last = --w->navigation_depth;
        w->page = w->navigation[last].page;
        if (w->page == PH_WORKSPACE_HOME)
            ph_workspace_open_section(w->workspace, w->navigation[last].section);
        set_settings(w, w->navigation[last].settings);
    } else if (w->settings_visible || w->page != PH_WORKSPACE_HOME) {
        w->page = PH_WORKSPACE_HOME;
        set_settings(w, false);
    } else if (w->transfers_open) {
        toggle_transfers(w);
    }
    ph_window_redraw(w);
}

void ph_window_open_settings(ph_window *w)
{
    if (!w || (w->settings_visible && w->page == PH_WORKSPACE_HOME))
        return;
    open_view(w, PH_WORKSPACE_HOME, true, ph_workspace_current_section(w->workspace));
}

bool ph_window_open_send_target(ph_window *w, size_t files)
{
    if (!w || !w->workspace || !files || w->setup.visible || w->snip_open ||
        w->help_visible || w->diagnostics_visible)
        return false;
    ph_workspace_set_send_count(w->workspace, files);
    open_view(w, PH_WORKSPACE_SEND_TARGET, mirror_chrome(w) || w->settings_visible,
              ph_workspace_current_section(w->workspace));
    return true;
}

bool ph_window_send_target_open(const ph_window *w)
{
    return w && w->page == PH_WORKSPACE_SEND_TARGET;
}

bool ph_window_open_switch_prompt(ph_window *w, const char *phone, const char *active)
{
    if (!w || !w->workspace || w->setup.visible || w->snip_open || ph_window_send_target_open(w))
        return false;
    ph_workspace_set_switch_prompt(w->workspace, phone, active);
    if (w->page != PH_WORKSPACE_SWITCH_PHONE)
        open_view(w, PH_WORKSPACE_SWITCH_PHONE, mirror_chrome(w) || w->settings_visible,
                  ph_workspace_current_section(w->workspace));
    return true;
}

bool ph_window_switch_prompt_open(const ph_window *w)
{
    return w && w->page == PH_WORKSPACE_SWITCH_PHONE;
}

void ph_window_close_switch_prompt(ph_window *w)
{
    if (ph_window_switch_prompt_open(w))
        close_view(w);
}

/* Pages that ask one question over the live picture. */
static bool prompt_open(const ph_window *w)
{
    return ph_window_send_target_open(w) || ph_window_switch_prompt_open(w);
}

void ph_window_set_transfer_percent(ph_window *w, int percent)
{
    if (!w || w->transfer_percent == percent)
        return;
    w->transfer_percent = percent;
    if (w->transfers_open || !w->has_picture)
        ph_window_redraw(w);
}

bool ph_window_set_active_transfer(ph_window *w, const char *line)
{
    if (!w)
        return false;
    if (!line)
        line = "";
    if (!strcmp(w->transfer_active, line))
        return false;
    snprintf(w->transfer_active, sizeof w->transfer_active, "%s", line);
    ph_window_redraw(w);
    return true;
}

void ph_window_show_transfers(ph_window *w)
{
    if (!w || !w->has_picture || w->settings_visible || w->transfers_open)
        return;
    w->transfers_unseen = false;
    toggle_transfers(w);
}

void ph_window_set_transfer_identity(ph_window *w, uint64_t sending_id, uint64_t receiving_id)
{
    if (!w || (w->sending_id == sending_id && w->receiving_id == receiving_id))
        return;
    w->sending_id = sending_id;
    w->receiving_id = receiving_id;
    ph_window_redraw(w);
}

void ph_window_set_share_available(ph_window *w, bool available)
{
    if (!w) return;
    w->share_checked = true;
    w->share_available = available;
    if (!w->has_picture) ph_window_redraw(w);
}

void ph_window_set_clipboard_available(ph_window *w, bool available)
{
    if (!w || w->clipboard_available == available)
        return;
    w->clipboard_available = available;
    ph_window_redraw(w);
}

static void save_unread(ph_window *w)
{
    if (!w->unread_key[0])
        return;
    char value[16];
    snprintf(value, sizeof value, "%u", w->unread_files);
    if (!ph_config_write_line(w->unread_key, value))
        PH_LOGW("Could not save the unread file count");
}

void ph_window_set_history_profile(ph_window *w, const char *profile)
{
    if (!w)
        return;
    char key[sizeof w->unread_key] = "";
    if (profile && strlen(profile) == 64 && strspn(profile, "0123456789abcdef") == 64)
        snprintf(key, sizeof key, "unread-%s", profile);
    if (!strcmp(key, w->unread_key))
        return;
    w->sending_id = w->receiving_id = 0;
    if (w->workspace_action == PH_WORKSPACE_CANCEL_SEND ||
        w->workspace_action == PH_WORKSPACE_CANCEL_RECEIVE || w->workspace_action == PH_WORKSPACE_DEQUEUE) {
        w->workspace_action = PH_WORKSPACE_NONE;
        w->action_item = 0;
    }
    snprintf(w->unread_key, sizeof w->unread_key, "%s", key);
    char value[24];
    unsigned count;
    w->unread_files = key[0] && ph_config_read_line(key, value, sizeof value) &&
                              sscanf(value, "%u", &count) == 1
                          ? SDL_min(count, 999u)
                          : 0;
    w->transfers_unseen = w->unread_files > 0;
    ph_window_redraw(w);
}

static bool received_history_visible(const ph_window *w)
{
    Uint32 flags = SDL_GetWindowFlags(w->window);
    return (flags & SDL_WINDOW_INPUT_FOCUS) && !(flags & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED)) &&
           w->workspace_drawn && !w->setup.visible && !w->help_visible && !w->diagnostics_visible &&
           !w->snip_open && ph_workspace_received_list_visible(w->workspace);
}

void ph_window_note_received(ph_window *w, unsigned files)
{
    if (!w || !files || received_history_visible(w))
        return;
    w->unread_files = SDL_min(w->unread_files + SDL_min(files, 999u), 999u);
    w->transfers_unseen = true;
    save_unread(w);
    ph_window_redraw(w);
}

void ph_window_note_received_for(ph_window *w, const char *profile, unsigned files)
{
    if (!w || !profile || !files || strlen(profile) != 64 || strspn(profile, "0123456789abcdef") != 64)
        return;
    char key[sizeof w->unread_key];
    snprintf(key, sizeof key, "unread-%s", profile);
    if (!strcmp(key, w->unread_key)) {
        ph_window_note_received(w, files);
        return;
    }
    char value[24];
    unsigned count = 0;
    if (!ph_config_read_line(key, value, sizeof value) || sscanf(value, "%u", &count) != 1)
        count = 0;
    snprintf(value, sizeof value, "%u", SDL_min(SDL_min(count, 999u) + SDL_min(files, 999u), 999u));
    if (!ph_config_write_line(key, value))
        PH_LOGW("Could not save the unread file count");
}

static void mark_received_read(ph_window *w)
{
    if (!w->unread_files)
        return;
    w->unread_files = 0;
    w->transfers_unseen = false;
    save_unread(w);
}

void ph_window_open_received_history(ph_window *w)
{
    if (!w || !w->workspace)
        return;
    ph_workspace_open_history(w->workspace, true);
    w->diagnostics_visible = false;
    w->help_visible = false;
    open_view(w, PH_WORKSPACE_HISTORY, w->settings_visible || mirror_chrome(w),
              ph_workspace_current_section(w->workspace));
}

void ph_window_open_pairing(ph_window *w)
{
    if (!w || !w->workspace)
        return;
    w->diagnostics_visible = false;
    w->help_visible = false;
    w->page = PH_WORKSPACE_HOME;
    w->navigation_depth = 0;
    ph_workspace_open_pairing(w->workspace);
    set_settings(w, false);
    w->pairing_visible = w->has_picture;
    ph_window_redraw(w);
}

void ph_window_toggle_help(ph_window *w)
{
    if (w->workspace) {
        if (w->page == PH_WORKSPACE_HOME && ph_workspace_current_section(w->workspace) == 5 &&
            w->settings_visible)
            close_view(w);
        else
            open_view(w, PH_WORKSPACE_HOME, true, 5);
        return;
    }
    w->help_visible = !w->help_visible;
    w->modal_scroll = 0;
    ph_window_redraw(w);
}

void ph_window_set_check(ph_window *w, const ph_check_snapshot *check)
{
    if (!w || !check)
        return;
    ph_check_row before[PH_CHECK_ROWS], after[PH_CHECK_ROWS];
    ph_check_rows(&w->check, before);
    ph_check_rows(check, after);
    w->check = *check;
    bool showing = w->settings_visible && w->page == PH_WORKSPACE_HOME && w->workspace &&
                   ph_workspace_current_section(w->workspace) == 6;
    if (showing && memcmp(before, after, sizeof before))
        ph_window_redraw(w);
}

bool ph_window_reconnecting(const ph_window *w)
{
    return w && w->startup_reconnect_until != 0;
}

void ph_window_toggle_statistics(ph_window *w)
{
    if (!w->workspace || w->diagnostics_visible) {
        ph_window_toggle_diagnostics(w);
        return;
    }
    if (w->settings_visible && w->page == PH_WORKSPACE_HOME &&
        ph_workspace_current_section(w->workspace) == 6) {
        close_view(w);
        return;
    }
    open_view(w, PH_WORKSPACE_HOME, true, 6);
}

bool ph_window_help_visible(const ph_window *w)
{
    return w &&
           (w->help_visible || w->settings_visible || w->diagnostics_visible || w->pairing_visible ||
            (w->workspace_drawn && ph_workspace_owns_keyboard(w->workspace)) ||
            w->page != PH_WORKSPACE_HOME);
}

bool ph_window_inline_phone_shortcut(const ph_window *w, SDL_Scancode key, Uint16 modifiers)
{
    if (!w || !w->settings_visible || !mirror_chrome(w) || w->snip_open || prompt_open(w) ||
        ph_workspace_current_section(w->workspace) == PH_SETTINGS_HELP ||
        ph_workspace_owns_keyboard(w->workspace))
        return false;
    Uint16 held = modifiers & (KMOD_SHIFT | KMOD_CTRL | KMOD_ALT | KMOD_GUI);
    for (int i = 0; i < RAIL_ACTIONS; i++)
        if (i != RAIL_FULLSCREEN && key == action_shortcuts[i])
            return held == (key == SDL_SCANCODE_F4 || key == SDL_SCANCODE_F7 ? KMOD_NONE : KMOD_LALT);
    return false;
}

void ph_window_set_setup(ph_window *w, const ph_setup *setup)
{
    if (memcmp(&w->setup, setup, sizeof *setup) == 0)
        return;
    if (w->setup.step != setup->step || w->setup.visible != setup->visible ||
        w->setup.error != setup->error)
        w->modal_scroll = 0;
    w->setup = *setup;
    if (setup->visible)
        w->help_visible = false;
    ph_window_redraw(w);
}

ph_setup_action ph_window_setup_click(const ph_window *w, int x, int y)
{
    if (!w->setup.visible)
        return PH_SETUP_ACTION_NONE;
    int width, height;
    layout_size(w, &width, &height);
    if (width <= 0 || height <= 0)
        return PH_SETUP_ACTION_NONE;
    SDL_Point point = {ph_display_point(x, w->content_scale),
                       ph_display_point(y, w->content_scale)};
    SDL_Rect buttons[3];
    setup_buttons(width, height, PH_WINDOW_BAR_PX, buttons);
    if (SDL_PointInRect(&point, &buttons[0]))
        return PH_SETUP_ACTION_CLOSE;
    if (SDL_PointInRect(&point, &buttons[1]))
        return PH_SETUP_ACTION_BACK;
    if (SDL_PointInRect(&point, &buttons[2]))
        return ph_setup_primary_action(&w->setup);
    return PH_SETUP_ACTION_NONE;
}

void ph_window_toggle_diagnostics(ph_window *w)
{
    w->diagnostics_visible = !w->diagnostics_visible;
    ph_window_redraw(w);
}

void ph_window_set_metrics(ph_window *w, const ph_metrics_snapshot *metrics,
                           unsigned int queued_packets, uint64_t discarded_packets,
                           uint64_t superseded_frames)
{
    w->metrics = *metrics;
    w->queued_packets = queued_packets;
    w->discarded_packets = discarded_packets;
    w->superseded_frames = superseded_frames;
    if (!w->setup.visible && !w->help_visible &&
        (w->diagnostics_visible || (w->settings_visible && w->page == PH_WORKSPACE_HOME &&
                                    ph_workspace_current_section(w->workspace) == 6)))
        ph_window_redraw(w);
}

/* Letterboxed picture rectangle inside an area of the given size. */
static SDL_Rect fit_rect(int area_w, int area_h, int pic_w, int pic_h)
{
    SDL_Rect r = {0, 0, area_w, area_h};

    if (pic_w <= 0 || pic_h <= 0)
        return r;
    if ((long long)area_w * pic_h > (long long)area_h * pic_w) {
        r.w = (int)((long long)area_h * pic_w / pic_h);
        r.x = (area_w - r.w) / 2;
    } else {
        r.h = (int)((long long)area_w * pic_h / pic_w);
        r.y = (area_h - r.h) / 2;
    }
    return r;
}

static ph_window_insets frame_insets(SDL_Window *window)
{
    ph_window_insets insets = {0, 0, 0, 0};
    int top = 0, left = 0, bottom = 0, right = 0;

    if (window && (SDL_GetWindowFlags(window) & SDL_WINDOW_BORDERLESS))
        return insets;
    if (SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right) == 0 && top >= 0 &&
        left >= 0 && bottom >= 0 && right >= 0 && (top | left | bottom | right) != 0) {
        insets.top = top;
        insets.left = left;
        insets.bottom = bottom;
        insets.right = right;
        return insets;
    }
    /* Borders are often unknown until the window manager maps the window. */
#ifdef _WIN32
    insets.top = 32;
    insets.left = insets.right = insets.bottom = 8;
#else
    insets.top = 32;
#endif
    return insets;
}

static bool usable_bounds(SDL_Window *window, SDL_Rect *usable)
{
    int display = SDL_GetWindowDisplayIndex(window);

    if (display >= 0 && SDL_GetDisplayUsableBounds(display, usable) == 0)
        return true;
    *usable = (SDL_Rect){0, 0, 1280, 800};
    return false;
}

static void set_minimum_size(ph_window *w, SDL_Rect usable)
{
    int min_h = MIN_WINDOW_H;
    if (w->has_picture && w->rail_open)
        min_h = SDL_max(min_h, PH_WINDOW_BAR_PX + rail_height());
    SDL_SetWindowMinimumSize(
        w->window, SDL_min(ph_display_units(MIN_WINDOW_W, w->content_scale), SDL_max(1, usable.w)),
        SDL_min(ph_display_units(min_h, w->content_scale), SDL_max(1, usable.h)));
}

static void update_minimum_size(ph_window *w)
{
    SDL_Rect usable;
    usable_bounds(w->window, &usable);
    set_minimum_size(w, usable);
}

static void resize_to_display(ph_window *w, SDL_Rect usable, float ratio)
{
    int old_w, old_h;
    SDL_GetWindowSize(w->window, &old_w, &old_h);
    set_minimum_size(w, usable);
    if (system_placed(w))
        return;
    if (ratio == 1.0f && old_w <= usable.w && old_h <= usable.h)
        return;

    int old_x, old_y, x, y, min_w, min_h;
    SDL_GetWindowPosition(w->window, &old_x, &old_y);
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    const ph_window_insets insets = frame_insets(w->window);
    int width = SDL_clamp(ph_display_units(old_w, ratio), min_w, SDL_max(min_w, usable.w));
    int height = SDL_clamp(ph_display_units(old_h, ratio), min_h, SDL_max(min_h, usable.h));
    ph_chrome_place_client(width, height, usable.x, usable.y, usable.w, usable.h, &insets,
                           old_x, old_y, old_w, old_h, false, &x, &y);
    set_window_size(w, width, height);
    SDL_SetWindowPosition(w->window, x, y);
}

void ph_window_display_changed(ph_window *w)
{
    SDL_Rect usable;
    usable_bounds(w->window, &usable);
    resize_to_display(w, usable, 1.0f);
    ph_window_redraw(w);
}

static void refresh_content_scale(ph_window *w, Uint64 now)
{
    if (now < w->next_scale_check)
        return;
    w->next_scale_check = now + SCALE_POLL_MS;
    float scale = ph_display_content_scale(w->window);
    if (scale == w->content_scale)
        return;

    float ratio = scale / w->content_scale;
    w->content_scale = scale;
    w->settings_height_expansion = ph_display_units(w->settings_height_expansion, ratio);
    w->rail_expansion = ph_display_units(w->rail_expansion, ratio);
    w->pane_expansion = ph_display_units(w->pane_expansion, ratio);

    SDL_Rect usable;
    usable_bounds(w->window, &usable);
    resize_to_display(w, usable, ratio);
    ph_window_redraw(w);
}

static void place_waiting(ph_window *w)
{
    SDL_Rect usable;
    int client_w = ph_display_units(WAITING_W, w->content_scale);
    int client_h = ph_display_units(WAITING_H, w->content_scale);
    int x, y;

    usable_bounds(w->window, &usable);
    if (usable.w < 1)
        usable.w = client_w;
    if (usable.h < 1)
        usable.h = client_h;
    set_minimum_size(w, usable);
    ph_window_insets frame = frame_insets(w->window);
    client_w = SDL_min(client_w, SDL_max(1, usable.w - frame.left - frame.right));
    client_h = SDL_min(client_h, SDL_max(1, usable.h - frame.top - frame.bottom));
    ph_chrome_place_client(client_w, client_h, usable.x, usable.y, usable.w, usable.h, &frame,
                           0, 0, 0, 0, true, &x, &y);
    w->windowed_rail_open = false;
    w->windowed_settings_open = false;
    w->windowed_pane_width = 0;
    w->rail_expansion = 0;
    w->pane_expansion = 0;
    w->settings_height_expansion = 0;
    set_window_size(w, client_w, client_h);
    SDL_SetWindowPosition(w->window, x, y);
}

static void place_window(ph_window *w, int pic_w, int pic_h, bool center)
{
    SDL_Rect usable;
    ph_window_insets insets;
    int client_w, client_h, x, y, cur_x, cur_y, cur_w, cur_h;

    usable_bounds(w->window, &usable);
    insets = frame_insets(w->window);
    const float scale = w->content_scale;
    const int bar = ph_display_units(PH_WINDOW_BAR_PX, scale);
    {
        int limit_h = usable.h - bar;
        if (limit_h < 1)
            limit_h = 1;
        if (w->settings_visible && !w->settings_width)
            w->settings_width = SDL_min(720, ph_display_units(usable.w / 2, 1.0f / scale));
        int panels = SDL_min(ph_display_units(side_panels_w(w), scale),
                             SDL_max(0, usable.w - ph_display_units(160, scale)));
        ph_chrome_fit_client(ph_display_units(pic_w, scale), ph_display_units(pic_h, scale),
                             usable.w - panels, limit_h, &insets, &client_w, &client_h);
        client_w += panels;
        /* A pane may already be open when mirroring starts or the phone turns.
         * Track the space this fit allocated so closing the pane gives it back. */
        w->windowed_rail_open = rail_span(w) > 0;
        w->windowed_settings_open = mirror_chrome(w) && w->settings_visible;
        w->windowed_pane_width = mirror_chrome(w) ? windowed_side_pane_w(w) : 0;
        w->rail_expansion = w->windowed_rail_open ? SDL_min(panels, ph_display_units(RAIL_W, scale)) : 0;
        w->pane_expansion = panels - w->rail_expansion;
        w->settings_height_expansion = 0;
    }
    client_h += bar;
    if (w->settings_visible && mirror_chrome(w)) {
        int settings_h = SDL_min(ph_display_units(SETTINGS_MIN_H, scale),
                                 usable.h - insets.top - insets.bottom);
        w->settings_height_expansion = SDL_max(0, settings_h - client_h);
        client_h += w->settings_height_expansion;
    }
    set_minimum_size(w, usable);
    int min_w, min_h;
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    client_w = SDL_max(client_w, min_w);
    client_h = SDL_max(client_h, min_h);
    SDL_GetWindowPosition(w->window, &cur_x, &cur_y);
    SDL_GetWindowSize(w->window, &cur_w, &cur_h);
    ph_chrome_place_client(client_w, client_h, usable.x, usable.y, usable.w, usable.h, &insets,
                           cur_x, cur_y, cur_w, cur_h, center, &x, &y);
    set_window_size(w, client_w, client_h);
    SDL_SetWindowPosition(w->window, x, y);
}

static bool fit_window_to_picture(ph_window *w, int pic_w, int pic_h)
{
    if (system_placed(w))
        return false;

    bool first = w->fit_w == 0;
    bool turned = !first && ((pic_w > pic_h) != (w->fit_w > w->fit_h));

    w->fit_w = pic_w;
    w->fit_h = pic_h;
    w->pending_w = w->pending_h = 0;
    place_window(w, pic_w, pic_h, first || turned);
    int width, height;
    SDL_GetWindowSize(w->window, &width, &height);
    PH_LOGI("window: %dx%d picture, requested %dx%d window, actual %dx%d",
            pic_w, pic_h, w->sized_w, w->sized_h, width, height);
    return true;
}

/* After a resize from an edge, the other side follows so the phone keeps its shape. */
static void fit_aspect_after_resize(ph_window *w)
{
    int ww, wh, panels, content_w, content_h;
    bool width_moved;

    if (!w || !w->has_picture || w->pairing_visible || !w->texture ||
        w->screen.w < 2 || w->screen.h < 2 || system_placed(w))
        return;
    SDL_GetWindowSize(w->window, &ww, &wh);
    /* Settings that made the window taller than the picture keeps that height. */
    if (!ph_workspace_keep_aspect(w->workspace) || w->settings_height_expansion) {
        w->sized_w = ww;
        w->sized_h = wh;
        return;
    }
    if (ww == w->sized_w && wh == w->sized_h)
        return;
    panels = ph_display_units(side_panels_w(w), w->content_scale);
    int bar = ph_display_units(PH_WINDOW_BAR_PX, w->content_scale);
    width_moved = w->sized_w && abs(ww - w->sized_w) > abs(wh - w->sized_h);
    if (width_moved) {
        content_w = ww - panels;
        content_h = (int)lround((double)content_w * w->screen.h / w->screen.w);
        wh = content_h + bar;
    } else {
        content_h = wh - bar;
        content_w = (int)lround((double)content_h * w->screen.w / w->screen.h);
        ww = content_w + panels;
    }
    int min_w, min_h;
    SDL_Rect usable;
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    usable_bounds(w->window, &usable);
    if (ww < min_w || wh < min_h || ww > usable.w || wh > usable.h)
        return;
    {
        int cw, ch;
        SDL_GetWindowSize(w->window, &cw, &ch);
        if (abs(cw - ww) > 2 || abs(ch - wh) > 2)
            SDL_SetWindowSize(w->window, ww, wh);
    }
    w->sized_w = ww;
    w->sized_h = wh;
}

void ph_window_keep_aspect(ph_window *w)
{
    if (!w || !w->has_picture)
        return;
#ifdef _WIN32
    /* Native Windows drag sizing runs only in the system's WM_SIZING loop. */
    if (w->native_buttons)
        return;
#endif
    if (w->desktop_resize) {
        /* Leave geometry under the window manager's control until the drag ends. */
        w->aspect_resize_at = SDL_GetTicks64() + FRAME_RESIZE_SETTLE_MS;
        return;
    }
    fit_aspect_after_resize(w);
}

/* Leave a narrow window border so the inner edges of the phone remain usable. */
static SDL_HitTestResult hit_edges(SDL_Window *window, const SDL_Point *p, void *data)
{
    const ph_window *w = data;
    int ww, wh;
    bool left, right, top, bottom;

    if (!w || !p || (SDL_GetWindowFlags(window) &
               (SDL_WINDOW_MAXIMIZED | SDL_WINDOW_FULLSCREEN | SDL_WINDOW_FULLSCREEN_DESKTOP)))
        return SDL_HITTEST_NORMAL;
    SDL_GetWindowSize(window, &ww, &wh);
    if (p->x < 0 || p->y < 0 || p->x >= ww || p->y >= wh)
        return SDL_HITTEST_NORMAL;
    bool all_edges = native_caption(w) || w->desktop_resize;
    int edge = ph_display_units(all_edges ? RESIZE_EDGE_PX : 12, w->content_scale);
    right = p->x >= ww - edge;
    bottom = p->y >= wh - edge;
    if (!all_edges && mirror_chrome(w)) {
        if (right && bottom)
            return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
        if (right && p->y >= ph_display_units(PH_WINDOW_BAR_PX, w->content_scale))
            return SDL_HITTEST_RESIZE_RIGHT;
        return SDL_HITTEST_NORMAL;
    }
    left = p->x < edge;
    top = p->y < edge;
    if (top && left)
        return SDL_HITTEST_RESIZE_TOPLEFT;
    if (top && right)
        return SDL_HITTEST_RESIZE_TOPRIGHT;
    if (bottom && left)
        return SDL_HITTEST_RESIZE_BOTTOMLEFT;
    if (bottom && right)
        return SDL_HITTEST_RESIZE_BOTTOMRIGHT;
    if (top)
        return SDL_HITTEST_RESIZE_TOP;
    if (bottom)
        return SDL_HITTEST_RESIZE_BOTTOM;
    if (left)
        return SDL_HITTEST_RESIZE_LEFT;
    if (right)
        return SDL_HITTEST_RESIZE_RIGHT;
    return SDL_HITTEST_NORMAL;
}

static SDL_YUV_CONVERSION_MODE yuv_mode_for(const AVFrame *f)
{
    if (f->color_range == AVCOL_RANGE_JPEG || f->format == AV_PIX_FMT_YUVJ420P)
        return SDL_YUV_CONVERSION_JPEG;
    if (f->colorspace == AVCOL_SPC_BT470BG || f->colorspace == AVCOL_SPC_SMPTE170M)
        return SDL_YUV_CONVERSION_BT601;
    return SDL_YUV_CONVERSION_BT709; /* iPhone streams are BT.709 */
}

static void track_size(ph_window *w, int sw, int sh)
{
    if (!w->fit_w && fit_window_to_picture(w, sw, sh))
        return; /* first picture: fit right away if the window allows it */
    if (sw == w->fit_w && sh == w->fit_h) {
        w->pending_w = w->pending_h = 0;
    } else if (sw != w->pending_w || sh != w->pending_h) {
        w->pending_w = sw;
        w->pending_h = sh;
        w->pending_since = SDL_GetTicks64();
    }
}

bool ph_window_present(ph_window *w, const AVFrame *f, const ph_rect *screen)
{
    if (!w)
        return false;
    w->picture_presented = false;
    if (!f || !screen || !f->data[0] || !f->data[1] || !f->data[2] ||
        (f->format != AV_PIX_FMT_YUV420P && f->format != AV_PIX_FMT_YUVJ420P) ||
        screen->w <= 0 || screen->h <= 0 || screen->x < 0 || screen->y < 0 ||
        f->width < screen->w || f->height < screen->h ||
        screen->x > f->width - screen->w || screen->y > f->height - screen->h)
        return false;
    SDL_YUV_CONVERSION_MODE mode = yuv_mode_for(f);
    SDL_Texture *texture = w->texture;
    bool replace = !texture || f->width != w->tex_w || f->height != w->tex_h || mode != w->yuv_mode;
    if (replace) {
        SDL_SetYUVConversionMode(mode); /* applies to textures created after this call */
        texture = SDL_CreateTexture(w->renderer, SDL_PIXELFORMAT_IYUV, SDL_TEXTUREACCESS_STREAMING,
                                    f->width, f->height);
        if (!texture) {
            PH_LOGE("couldn't create a %dx%d video texture: %s", f->width, f->height,
                    SDL_GetError());
            if (w->texture)
                SDL_SetYUVConversionMode(w->yuv_mode);
            return false;
        }
    }
    if (SDL_UpdateYUVTexture(texture, NULL, f->data[0], f->linesize[0], f->data[1],
                             f->linesize[1], f->data[2], f->linesize[2]) != 0) {
        if (replace) {
            SDL_DestroyTexture(texture);
            if (w->texture)
                SDL_SetYUVConversionMode(w->yuv_mode);
        }
        return false;
    }
    if (replace) {
        if (w->texture)
            SDL_DestroyTexture(w->texture);
        w->texture = texture;
        w->tex_w = f->width;
        w->tex_h = f->height;
        w->yuv_mode = mode;
    }
    w->screen.x = screen->x;
    w->screen.y = screen->y;
    w->screen.w = screen->w;
    w->screen.h = screen->h;
    bool first_picture = !w->has_picture;
    w->has_picture = true;
    w->clear_after_snip = false;
    if (first_picture && w->rail_open)
        update_minimum_size(w);
    /* The window keeps its size while a snip holds the earlier picture. */
    if (!w->pairing_visible && !w->snip_open)
        track_size(w, screen->w, screen->h);
    ph_window_redraw(w);
    return true;
}

bool ph_window_picture_presented(const ph_window *w)
{
    return w && w->picture_presented;
}

void ph_window_tick(ph_window *w)
{
    const Uint64 now = SDL_GetTicks64();
    refresh_content_scale(w, now);
    /* Full screen and window-manager placement defer panel sizing until restore. */
    if (resize_for_panels(w))
        ph_window_redraw(w);
    if (w->aspect_resize_at && now >= w->aspect_resize_at) {
        if (SDL_GetGlobalMouseState(NULL, NULL) & SDL_BUTTON_LMASK) {
            w->aspect_resize_at = now + FRAME_RESIZE_SETTLE_MS;
        } else {
            w->aspect_resize_at = 0;
            fit_aspect_after_resize(w);
        }
    }
    int x = -1, y = -1;
    if (w->workspace_drawn && SDL_GetMouseFocus() == w->window &&
        !SDL_GetMouseState(&x, &y)) {
        x = ph_display_point(x, w->content_scale);
        y = ph_display_point(y, w->content_scale);
        int width, height;
        layout_size(w, &width, &height);
        if (over_fullscreen_chrome(w, width, x, y))
            x = y = -1;
    } else {
        x = y = -1;
    }
    if (ph_workspace_hover(w->workspace, x, y, now) && w->workspace_drawn)
        ph_window_redraw(w);
    if (w->startup_reconnect_until && now >= w->startup_reconnect_until) {
        w->startup_reconnect_until = 0;
        ph_window_redraw(w);
    }
    if (w->notice_until && now >= w->notice_until) {
        w->notice_until = 0;
        ph_window_redraw(w);
    }
    if (w->dark != ph_workspace_dark(w->workspace))
        ph_window_redraw(w);
    if (w->copied_until && now >= w->copied_until) {
        w->copied_until = 0;
        ph_window_redraw(w);
    }
    if (!w->pairing_visible && !w->snip_open && w->pending_w &&
        now - w->pending_since >= RESIZE_SETTLE_MS &&
        fit_window_to_picture(w, w->pending_w, w->pending_h)) {
        ph_window_redraw(w);
    }
}

static void stroke(SDL_Renderer *renderer, int x1, int y1, int x2, int y2)
{
    float sx, sy;
    SDL_RenderGetScale(renderer, &sx, &sy);
    if (sx < 0.5f)
        sx = 1;
    if (sy < 0.5f)
        sy = 1;
    SDL_RenderSetScale(renderer, 1, 1);
    SDL_RenderDrawLine(renderer, (int)lroundf(x1 * sx), (int)lroundf(y1 * sy),
                       (int)lroundf(x2 * sx), (int)lroundf(y2 * sy));
    SDL_RenderSetScale(renderer, sx, sy);
}

static void draw_action_icon(SDL_Renderer *renderer, int index, SDL_Rect box, SDL_Color ink)
{
    if (index == RAIL_FULLSCREEN) {
        int x = box.x + box.w / 2;
        int y = box.y + box.h / 2;
        SDL_SetRenderDrawColor(renderer, ink.r, ink.g, ink.b, ink.a);
        int edge = SDL_min(8, box.h / 2 - 1);
        int inner = edge * 3 / 8;
        for (int dx = -1; dx <= 1; dx += 2)
            for (int dy = -1; dy <= 1; dy += 2) {
                stroke(renderer, x + edge * dx, y + edge * dy, x + inner * dx, y + edge * dy);
                stroke(renderer, x + edge * dx, y + edge * dy, x + edge * dx, y + inner * dy);
            }
        return;
    }
    int size = SDL_min(22, box.h);
    SDL_Rect glyph = {box.x + (box.w - size) / 2, box.y + (box.h - size) / 2, size, size};
    ph_icon_draw(renderer, action_icons[index], glyph, ink);
}

/* One line, cut with "..." to fit. */
static void draw_line_fit(SDL_Renderer *renderer, const char *text, int x, int y, int width, int scale,
                          SDL_Color color)
{
    char buf[128];
    size_t n;

    snprintf(buf, sizeof buf, "%s", text);
    n = strlen(buf);
    if (ph_text_width(buf, scale) > width) {
        while (n > 0) {
            buf[--n] = 0;
            char probe[132];
            snprintf(probe, sizeof probe, "%s...", buf);
            if (ph_text_width(probe, scale) <= width) {
                snprintf(buf + n, sizeof buf - n, "...");
                break;
            }
        }
    }
    draw_text(renderer, buf, x, y, width + 8, scale, color);
}

static SDL_Color kind_color(const char *name)
{
    const char *dot = strrchr(name, '.');
    char ext[8] = "";

    if (dot) {
        size_t i;
        for (i = 0; i + 1 < sizeof ext && dot[1 + i]; i++)
            ext[i] = (char)((dot[1 + i] >= 'A' && dot[1 + i] <= 'Z') ? dot[1 + i] + 32 : dot[1 + i]);
        ext[i] = 0;
    }
    if (!strcmp(ext, "pdf")) return (SDL_Color){180, 35, 24, 255};
    if (!strcmp(ext, "zip") || !strcmp(ext, "7z") || !strcmp(ext, "rar"))
        return (SDL_Color){122, 90, 18, 255};
    if (!strcmp(ext, "m4a") || !strcmp(ext, "mp3") || !strcmp(ext, "wav") || !strcmp(ext, "aac"))
        return (SDL_Color){91, 62, 138, 255};
    if (!strcmp(ext, "jpg") || !strcmp(ext, "jpeg") || !strcmp(ext, "png") || !strcmp(ext, "heic")
        || !strcmp(ext, "gif") || !strcmp(ext, "mov") || !strcmp(ext, "mp4") || !strcmp(ext, "webp"))
        return (SDL_Color){47, 95, 138, 255};
    return (SDL_Color){74, 78, 85, 255};
}

static bool image_name(const char *name)
{
    const char *dot = name ? strrchr(name, '.') : NULL;
    char ext[8] = "";
    size_t i;

    if (!dot)
        return false;
    for (i = 0; i + 1 < sizeof ext && dot[1 + i]; i++)
        ext[i] = (char)((dot[1 + i] >= 'A' && dot[1 + i] <= 'Z') ? dot[1 + i] + 32 : dot[1 + i]);
    ext[i] = 0;
    return !strcmp(ext, "jpg") || !strcmp(ext, "jpeg") || !strcmp(ext, "png")
           || !strcmp(ext, "heic") || !strcmp(ext, "gif") || !strcmp(ext, "webp")
           || !strcmp(ext, "mov") || !strcmp(ext, "mp4") || !strcmp(ext, "m4v");
}

static void type_tag(const char *name, char *out, size_t len)
{
    const char *dot = name ? strrchr(name, '.') : NULL;
    size_t i = 0;

    if (!out || len < 2)
        return;
    if (!dot || !dot[1]) {
        snprintf(out, len, "FILE");
        return;
    }
    for (const char *p = dot + 1; *p && i + 1 < len && i < 4; p++, i++)
        out[i] = (char)((*p >= 'a' && *p <= 'z') ? *p - 32 : *p);
    out[i] = 0;
}

/* A page with its type on it. Pictures are a filled mark; other files name the type. */
static void file_tile(SDL_Renderer *renderer, int x, int y, const char *name)
{
    char tag[8];
    SDL_Color ink = kind_color(name);

    type_tag(name, tag, sizeof tag);
    if (image_name(name)) {
        rounded(renderer, (SDL_Rect){x, y, 26, 32}, 4, ink);
        return;
    }
    rounded(renderer, (SDL_Rect){x, y, 26, 32}, 4, (SDL_Color){213, 216, 221, 255});
    rounded(renderer, (SDL_Rect){x + 1, y + 1, 24, 30}, 3, color_on_ink);
    rounded(renderer, (SDL_Rect){x - 2, y + 18, 22, 12}, 2, ink);
    {
        int tw = ph_text_width(tag, PH_TEXT(8, PH_FONT_SEMIBOLD));
        draw_text(renderer, tag, x - 2 + (22 - tw) / 2, y + 19, 22, PH_TEXT(8, PH_FONT_SEMIBOLD),
                  color_on_ink);
    }
}

typedef struct transfer_row {
    const char *title;
    const char *sub;
    SDL_Color sub_color;
} transfer_row;

static transfer_row read_transfer(const char *line, const char *phone)
{
    transfer_row row = {line, "", color_muted};
    static char sent[96];

    if (!phone || !phone[0])
        phone = "iPhone";
    if (!strncmp(line, "Sent ", 5)) {
        row.title = line + 5;
        snprintf(sent, sizeof sent, "Sent to %.80s", phone);
        row.sub = sent;
    }
    else if (!strncmp(line, "Canceled ", 9)) { row.title = line + 9; row.sub = "Canceled"; }
    else if (!strncmp(line, "Could not send ", 15)) {
        row.title = line + 15;
        row.sub = "Could not send";
        row.sub_color = color_warn;
    } else if (!strncmp(line, "Received ", 9)) {
        static char sub[96];
        char label[64];

        row.title = line + 9;
        if (!ph_place_save_label(label, sizeof label))
            snprintf(label, sizeof label, "Downloads");
        snprintf(sub, sizeof sub, "From %.24s, in %.48s", phone, label);
        row.sub = sub;
    }
    return row;
}

static void dashed_box(SDL_Renderer *renderer, SDL_Rect box, int radius)
{
    SDL_SetRenderDrawColor(renderer, 196, 200, 206, 255);
    for (int x = box.x + radius; x < box.x + box.w - radius; x += 8) {
        int len = x + 4 > box.x + box.w - radius ? box.x + box.w - radius - x : 4;
        fill_px(renderer, x, box.y, len, 1);
        fill_px(renderer, x, box.y + box.h - 1, len, 1);
    }
    for (int y = box.y + radius; y < box.y + box.h - radius; y += 8) {
        int len = y + 4 > box.y + box.h - radius ? box.y + box.h - radius - y : 4;
        fill_px(renderer, box.x, y, 1, len);
        fill_px(renderer, box.x + box.w - 1, y, 1, len);
    }
}

static const char *const action_names[RAIL_ACTIONS] = {
    "Home", "App Switcher", "Control Center", "Notification Center", "Enter full screen", "Screenshot", "Screen snip",
    "Volume up", "Volume down", "Feed scrolling"
};
static const char *const action_keys[RAIL_ACTIONS] = {
    "Alt+H", "Alt+S", "Alt+C", "Alt+N", "Alt+Enter", "Alt+P", "F7", "Alt+Up", "Alt+Down", "F4"
};

static void draw_controls(ph_window *w, int x, int height, const chrome_colors *ui)
{
    int toolbar_height = height - PH_WINDOW_BAR_PX;
    rounded(w->renderer, (SDL_Rect){x, PH_WINDOW_BAR_PX, RAIL_W, toolbar_height}, 0, ui->toolbar);
    rounded(w->renderer, (SDL_Rect){x, PH_WINDOW_BAR_PX, 1, toolbar_height}, 0, ui->divider);
    rounded(w->renderer, (SDL_Rect){x + RAIL_W - 1, PH_WINDOW_BAR_PX, 1, toolbar_height}, 0, ui->divider);
    for (int i = 0; i < RAIL_ACTIONS; i++) {
        SDL_Rect box = action_box(x, i, height);
        bool hot = w->chrome_hover == CHROME_ACT + i;
        if (box.h < 3)
            continue;
        /* Fill the controls that toggle a mode so their active state is visible. */
        bool on = (i == RAIL_FULLSCREEN && fullscreen_mirror(w)) ||
                  (i == RAIL_FEED && w->feed_on) || (i == RAIL_SNIP && w->snip_open);
        if (on)
            rounded(w->renderer, box, 10, ui->accent);
        else if (hot)
            rounded(w->renderer, box, 10, ui->hover);
        if (i == RAIL_FULLSCREEN || i == RAIL_VOLUME_UP || i == RAIL_FEED)
            rounded(w->renderer, (SDL_Rect){x + 18, box.y - box.h / 5, RAIL_W - 36, 1}, 0, ui->divider);
        draw_action_icon(w->renderer, i, box, on ? ui->accent_text : ui->accent_line);
        if (!w->setup.visible && !w->diagnostics_visible) {
            accessible_chrome(w, box, CHROME_ACT + i, 0, action_names[i], action_keys[i],
                              false, i == RAIL_FULLSCREEN || i == RAIL_FEED || i == RAIL_SNIP, on);
            draw_chrome_focus(w, box, CHROME_ACT + i, ui->ink);
        }
    }
}

/* Hover label over the picture, left of the rail: "Home  Alt+H". */
static void draw_action_tip(ph_window *w, int x, int height, const chrome_colors *ui)
{
    int i = w->chrome_hover - CHROME_ACT;
    SDL_Rect box;
    int name_w, key_w, width;

    if (i < 0 || i >= RAIL_ACTIONS)
        return;
    if (x < 80)
        return;
    box = action_box(x, i, height);
    const char *name = i == RAIL_FEED ? (w->feed_on ? "Feed scrolling: On" : "Feed scrolling: Off")
                       : i == RAIL_FULLSCREEN && fullscreen_mirror(w) ? "Exit full screen"
                                      : action_names[i];
    name_w = ph_text_width(name, 1);
    key_w = ph_text_width(action_keys[i], 1);
    width = name_w + key_w + 34;
    int y = SDL_min(box.y + 7, height - 26);
    outline(w->renderer, (SDL_Rect){x - width - 6, y, width, 26}, 8, ui->divider, ui->hover);
    draw_text(w->renderer, name, x - width + 6, y + 3, name_w + 4, 1, ui->ink);
    draw_text(w->renderer, action_keys[i], x - key_w - 18, y + 3, key_w + 4, 1, ui->muted);
}

static void draw_transfers(ph_window *w, int width, int height)
{
    SDL_Renderer *r = w->renderer;
    transfer_boxes t = transfers_layout(w, width, height);
    int inner = t.width - 32;
    int y, list_end;

    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(w->workspace));
    int top = content_top(w);
    rounded(r, (SDL_Rect){t.x, top, t.width, height - top}, 0, colors->surface);
    draw_text(r, "Transfers", t.x + 16, top + 10, inner,
              PH_TEXT(15, PH_FONT_SEMIBOLD), colors->ink);
    rounded(r, (SDL_Rect){t.files.x - 3, t.files.y - 3, inner, t.files.h + 6}, 7, colors->raised);
    for (int i = 0; i < 2; i++) {
        SDL_Rect tab = i ? t.clip : t.files;
        const char *label = i ? "Clipboard" : "Files";
        bool selected = w->transfer_tab == i;
        if (selected)
            rounded(r, tab, 5, colors->selected);
        int font = PH_TEXT(12, selected ? PH_FONT_MEDIUM : PH_FONT_REGULAR);
        draw_text(r, label, tab.x + (tab.w - ph_text_width(label, font)) / 2, tab.y + 5,
                  tab.w - 8, font, selected ? colors->ink : colors->muted);
        if (!w->setup.visible && !w->diagnostics_visible) {
            int action = i ? CHROME_TAB_CLIP : CHROME_TAB_FILES;
            accessible_chrome(w, tab, action, 0, label, NULL, false, true, selected);
            draw_chrome_focus(w, tab, action, colors->ink);
        }
    }
    if (w->workspace || w->transfer_tab)
        return;
    y = t.files.y + t.files.h + 16;
    if (w->transfer_active[0]) {
        const char *name = !strncmp(w->transfer_active, "Sending ", 8) ? w->transfer_active + 8
                                                                       : w->transfer_active;
        Uint64 now = SDL_GetTicks64();
        int track = t.card.w - 28, seg = track / 3;
        int pos = (int)((now / 6) % (Uint64)(track + seg)) - seg;
        int a = pos < 0 ? 0 : pos, b = pos + seg > track ? track : pos + seg;
        char status[112];
        const char *phone = w->phone_label[0] ? w->phone_label : "iPhone";

        /* A known share fills the bar; otherwise a short piece travels along it. */
        if (w->transfer_percent >= 0) {
            a = 0;
            b = track * (w->transfer_percent > 100 ? 100 : w->transfer_percent) / 100;
            snprintf(status, sizeof status, "Sending to %.64s, %d%%", phone, w->transfer_percent);
        } else {
            snprintf(status, sizeof status, "Sending to %.64s", phone);
        }

        surface_card(r, t.card);
        file_tile(r, t.card.x + 14, t.card.y + 12, name);
        draw_line_fit(r, name, t.card.x + 52, t.card.y + 10, t.card.w - 52 - 76, 1, color_text);
        draw_text(r, status, t.card.x + 52, t.card.y + 30, t.card.w - 120, 1, color_muted);
        rounded(r, (SDL_Rect){t.card.x + 14, t.card.y + t.card.h - 14, track, 4}, 2, color_line);
        if (b > a)
            rounded(r, (SDL_Rect){t.card.x + 14 + a, t.card.y + t.card.h - 14, b - a, 4}, 2, color_text);
        y = t.card.y + t.card.h + 18;
    }

    list_end = t.drop.y - 12;
    if (t.drop.y < y + 60)
        list_end = height - 12;
    if (!w->transfer_count) {
        if (!w->transfer_active[0])
            draw_text(r, "Nothing sent yet. Share from the iPhone to save files in the folder from "
                         "Settings, or drop files here to send them to the iPhone.",
                      t.x + 16, y, inner, 1, color_muted);
    } else {
        int received[6], sent[6], nr = 0, ns = 0;
        const int *groups[2];
        int counts[2];
        const char *heads[2] = {"RECEIVED", "SENT"};

        for (int i = w->transfer_count - 1; i >= 0; i--) {
            if (!strncmp(w->transfer_lines[i], "Received ", 9))
                received[nr++] = i;
            else
                sent[ns++] = i;
        }
        groups[0] = received;
        groups[1] = sent;
        counts[0] = nr;
        counts[1] = ns;
        for (int g = 0; g < 2; g++) {
            if (!counts[g] || y + 44 > list_end)
                continue;
            draw_text(r, heads[g], t.x + 16, y, inner, 1, color_muted);
            y += 22;
            for (int n = 0; n < counts[g] && y + 44 <= list_end; n++) {
                transfer_row row = read_transfer(w->transfer_lines[groups[g][n]], w->phone_label);
                file_tile(r, t.x + 18, y + 4, row.title);
                draw_line_fit(r, row.title, t.x + 56, y + 2, inner - 44, 1, color_text);
                draw_text(r, row.sub, t.x + 56, y + 21, inner - 44, 1, row.sub_color);
                y += 48;
                if (n + 1 < counts[g])
                    paint(r, (SDL_Rect){t.x + 56, y - 4, inner - 40, 1}, 226, 228, 232, 255);
            }
            y += 8;
        }
    }

    if (t.drop.y >= y + 12 && t.drop.y > t.card.y + 40) {
        int cx = t.drop.x + t.drop.w / 2;
        dashed_box(r, t.drop, 10);
        SDL_SetRenderDrawColor(r, 92, 96, 104, 255);
        stroke(r, cx, t.drop.y + 16, cx, t.drop.y + 30);
        stroke(r, cx - 5, t.drop.y + 21, cx, t.drop.y + 16);
        stroke(r, cx + 5, t.drop.y + 21, cx, t.drop.y + 16);
        {
            const char *head = "Drop files to send to iPhone";
            const char *sub = "Pictures go to Photos, the rest to Files";
            draw_text(r, head, cx - ph_text_width(head, 1) / 2, t.drop.y + 38, inner, 1, color_text);
            draw_text(r, sub, cx - ph_text_width(sub, 1) / 2, t.drop.y + 60, inner, 1, color_muted);
        }
    }
}

static void draw_mirror_panels(ph_window *w, int width, int height)
{
    if (w->transfers_open && !w->settings_visible)
        draw_transfers(w, width, height);
    if (w->rail_open && chrome_visible(w)) {
        int x = rail_x(w, width);
        chrome_colors ui = chrome_theme(ph_workspace_dark(w->workspace));
        draw_controls(w, x, height, &ui);
        draw_action_tip(w, x, height, &ui);
    }
}

void ph_window_refresh_folder(ph_window *w)
{
    if (w) {
        load_save_place(w);
        ph_window_redraw(w);
    }
}
ph_workspace *ph_window_workspace(ph_window *w)
{
    return w ? w->workspace : NULL;
}

void ph_window_set_companion(ph_window *w, bool connected, bool recording, int volume)
{
    if (!w ||
        (w->companion_connected == connected && w->recording == recording && w->volume == volume))
        return;
    w->companion_connected = connected;
    if (connected)
        w->startup_reconnect_until = 0;
    w->recording = recording;
    w->volume = volume;
    ph_window_redraw(w);
}

void ph_window_set_incoming(ph_window *w, const char *name, uint64_t bytes, uint64_t total)
{
    if (!w)
        return;
    snprintf(w->incoming_file, sizeof w->incoming_file, "%s", name);
    w->incoming_bytes = bytes;
    w->incoming_size = total;
    ph_window_redraw(w);
}

void ph_window_set_receiving(ph_window *w, int done, int total)
{
    if (!w)
        return;
    w->receiving_done = done;
    w->receiving_total = total;
    ph_window_redraw(w);
}

ph_workspace_action ph_window_take_workspace_action(ph_window *w, uint64_t *item)
{
    if (!w)
        return PH_WORKSPACE_NONE;
    ph_workspace_action a = w->workspace_action;
    if (item)
        *item = w->action_item;
    w->workspace_action = PH_WORKSPACE_NONE;
    return a;
}

void ph_window_set_bluetooth_peer(ph_window *w, const char *name)
{
    if (!strcmp(w->bluetooth_peer, name))
        return;
    snprintf(w->bluetooth_peer, sizeof w->bluetooth_peer, "%s", name);
    ph_window_redraw(w);
}

static void draw_workspace(ph_window *w, SDL_Rect area, ph_workspace_view page)
{
    ph_workspace_live live = {.paired = !w->code_open,
                              .connected = w->companion_connected,
                              .waiting_for_phone = w->startup_reconnect_until != 0,
                              .mirroring = w->has_picture,
                              .controls = w->control_ready,
                              .paused = w->paused,
                              .feed = w->feed_on,
                              .toolbar = w->rail_open,
                              .ctrl_command = w->ctrl_command,
                              .media_keys = w->media_keys,
                              .release_blur = w->release_blur,
                              .relative = w->relative,
                              .sound = w->sound_on,
                              .sound_mode = w->sound_mode,
                              .recording = w->recording,
                              .share_checked = w->share_checked,
                              .share_available = w->share_available,
                              .pairing_status = w->pairing_status,
                              .clipboard_available = w->clipboard_available,
                              .always_on_top = (SDL_GetWindowFlags(w->window) & SDL_WINDOW_ALWAYS_ON_TOP) != 0,
                              .controls_connected = w->bluetooth_ready,
                              .phone_controls_managed = w->input_policy.managed,
                              .phone_controls_allowed = w->input_policy.enabled,
                              .phone_controls_verified = w->input_policy.verified,
                              .phone_controls_screen_only = w->input_policy.screen_only,
                              .metrics = w->metrics,
                              .modal = w->settings_visible || w->page != PH_WORKSPACE_HOME ||
                                       (area.x <= RAIL_W && w->has_picture),
                              .unread_files = w->unread_files,
                              .percent = w->transfer_percent,
                              .volume = w->volume,
                              .receiving_done = w->receiving_done,
                              .receiving_total = w->receiving_total,
                              .check = w->check};
    char second[40] = "", third[40] = "";
    if (w->input_policy.verified)
        snprintf(live.bluetooth_peer, sizeof live.bluetooth_peer, "%s", w->bluetooth_peer);
    if (sscanf(w->pull_hint, "%95s %39s %39s", live.address, second, third) >= 2)
        snprintf(live.code, sizeof live.code, "%s", strcmp(second, "code") == 0 ? third : second);
    if (!strncmp(live.address, "this-pc:", sizeof "this-pc:" - 1)) {
        live.address[0] = 0;
        live.code[0] = 0;
    }
    snprintf(live.phone, sizeof live.phone, "%s", w->phone_label);
    snprintf(live.pc, sizeof live.pc, "%s", w->pc_name);
    snprintf(live.folder, sizeof live.folder, "%s", w->save_label);
    snprintf(live.incoming_file, sizeof live.incoming_file, "%s", w->incoming_file);
    live.incoming_bytes = w->incoming_bytes;
    live.incoming_size = w->incoming_size;
    live.receiving_id = w->receiving_id;
    live.sending_id = w->sending_id;
    snprintf(live.active_file, sizeof live.active_file, "%s", w->transfer_active);
    snprintf(live.detail, sizeof live.detail, "%s", w->control_detail);
    ph_workspace_draw(w->workspace, w->renderer, area, page, &live);
    w->workspace_drawn = true;
}

/* ---- Screen snip */

enum { SNIP_FIRST, SNIP_SECOND, SNIP_THIRD, SNIP_BUTTONS };
#define SNIP_TEXT_FOOTER 86

static const char *snip_button_label(const ph_window *w, int button)
{
    static const char *const crop[] = {"Copy image", "Select text", "Cancel"};
    static const char *const text[] = {"Copy text", "Select all", "Back"};
    if (w->snip_words)
        return text[button];
    return button == SNIP_SECOND && w->snip_reading ? "Reading text…" : crop[button];
}

static SDL_Rect snip_view(const ph_window *w, int width, int height)
{
    int top = content_top(w);
    int footer = w->snip_words ? SNIP_TEXT_FOOTER : 0;
    SDL_Rect r = fit_rect(picture_column_w(w, width), height - top - footer,
                         w->snip.source.w, w->snip.source.h);
    r.y += top;
    return r;
}

static ph_rect snip_ph_rect(SDL_Rect r)
{
    return (ph_rect){r.x, r.y, r.w, r.h};
}

static bool snip_button_enabled(const ph_window *w, int button)
{
    if (w->snip_words)
        return button != SNIP_FIRST || w->snip_word_anchor >= 0;
    return button != SNIP_SECOND || (w->snip_text && !w->snip_reading && !w->snip.dragging);
}

/* The buttons sit under the selection, above it when there is no room, and
 * at the bottom of the picture before anything is chosen. */
static void snip_layout(const ph_window *w, int width, int height, SDL_Rect *view,
                        SDL_Rect buttons[SNIP_BUTTONS], SDL_Rect *bar)
{
    *view = snip_view(w, width, height);
    int font = PH_TEXT(12, PH_FONT_MEDIUM), total = 12;
    int widths[SNIP_BUTTONS];
    for (int i = 0; i < SNIP_BUTTONS; i++) {
        widths[i] = ph_text_width(snip_button_label(w, i), font) + 26;
        total += widths[i] + (i ? 6 : 0);
    }
    bar->w = total;
    bar->h = 44;
    int column = picture_column_w(w, width);
    int left = 6, right = column - 6;
    if (total <= view->w - 12) {
        left = view->x + 6;
        right = view->x + view->w - 6;
    }
    int top = view->y + 6, bottom = view->y + view->h - 6;
    if (w->snip_words) {
        bar->x = (column - bar->w) / 2;
        bar->y = height - bar->h - 6;
    } else if (ph_snip_has_selection(&w->snip)) {
        ph_rect sel = ph_snip_view_rect(&w->snip, snip_ph_rect(*view), w->snip.selection);
        bar->x = sel.x + sel.w - bar->w;
        bar->y = sel.y + sel.h + 8;
        if (bar->y + bar->h > bottom)
            bar->y = sel.y - 8 - bar->h;
        if (bar->y < top)
            bar->y = bottom - bar->h;
    } else {
        bar->x = view->x + (view->w - bar->w) / 2;
        bar->y = bottom - bar->h - 10;
    }
    bar->x = SDL_max(left, SDL_min(bar->x, right - bar->w));
    bar->y = SDL_max(top, bar->y);
    int x = bar->x + 6;
    for (int i = 0; i < SNIP_BUTTONS; i++) {
        buttons[i] = (SDL_Rect){x, bar->y + 6, widths[i], 32};
        x += widths[i] + 6;
    }
}

static void snip_dim(SDL_Renderer *renderer, SDL_Rect r)
{
    if (r.w > 0 && r.h > 0)
        paint(renderer, r, 0, 0, 0, 120);
}

static ph_rect snip_word_box(const ph_window *w, size_t i)
{
    ph_rect box = w->snip_words->words[i].box;
    ph_rect area = w->snip_text_area;
    if (box.x < 0 || box.y < 0 || box.w <= 0 || box.h <= 0 ||
        box.x > area.w - box.w || box.y > area.h - box.h)
        return (ph_rect){0};
    box.x += area.x;
    box.y += area.y;
    return box;
}

static void draw_snip_words(ph_window *w, SDL_Rect view)
{
    int first = SDL_min(w->snip_word_anchor, w->snip_word_end);
    int last = SDL_max(w->snip_word_anchor, w->snip_word_end);
    SDL_Color accent = ph_theme(w->dark)->accent;
    for (size_t i = 0; i < w->snip_words->count; i++) {
        ph_rect box = snip_word_box(w, i);
        if (!box.w)
            continue;
        ph_rect r = ph_snip_view_rect(&w->snip, snip_ph_rect(view), box);
        SDL_Rect outline = {r.x - 1, r.y - 1, r.w + 2, r.h + 2};
        bool selected = (int)i >= first && (int)i <= last;
        if (selected)
            paint(w->renderer, outline, accent.r, accent.g, accent.b, 115);
        SDL_SetRenderDrawBlendMode(w->renderer, SDL_BLENDMODE_BLEND);
        SDL_SetRenderDrawColor(w->renderer, 20, 24, 16, 150);
        SDL_RenderDrawRect(w->renderer, &outline);
        SDL_SetRenderDrawColor(w->renderer, accent.r, accent.g, accent.b, selected ? 255 : 180);
        SDL_Rect inner = {r.x, r.y, SDL_max(1, r.w), SDL_max(1, r.h)};
        SDL_RenderDrawRect(w->renderer, &inner);
        SDL_SetRenderDrawBlendMode(w->renderer, SDL_BLENDMODE_NONE);
    }
}

static void draw_snip(ph_window *w, int width, int height)
{
    SDL_Rect view, buttons[SNIP_BUTTONS], bar;
    snip_layout(w, width, height, &view, buttons, &bar);
    if (view.w <= 0 || view.h <= 0)
        return;
    if (w->snip_words) {
        draw_snip_words(w, view);
    } else if (ph_snip_has_selection(&w->snip)) {
        ph_rect s = ph_snip_view_rect(&w->snip, snip_ph_rect(view), w->snip.selection);
        snip_dim(w->renderer, (SDL_Rect){view.x, view.y, view.w, s.y - view.y});
        snip_dim(w->renderer, (SDL_Rect){view.x, s.y + s.h, view.w, view.y + view.h - s.y - s.h});
        snip_dim(w->renderer, (SDL_Rect){view.x, s.y, s.x - view.x, s.h});
        snip_dim(w->renderer, (SDL_Rect){s.x + s.w, s.y, view.x + view.w - s.x - s.w, s.h});
        paint(w->renderer, (SDL_Rect){s.x - 1, s.y - 1, s.w + 2, 2}, 255, 255, 255, 255);
        paint(w->renderer, (SDL_Rect){s.x - 1, s.y + s.h - 1, s.w + 2, 2}, 255, 255, 255, 255);
        paint(w->renderer, (SDL_Rect){s.x - 1, s.y - 1, 2, s.h + 2}, 255, 255, 255, 255);
        paint(w->renderer, (SDL_Rect){s.x + s.w - 1, s.y - 1, 2, s.h + 2}, 255, 255, 255, 255);
        const int k = 7;
        int cx[2] = {s.x - 3, s.x + s.w - k + 3}, cy[2] = {s.y - 3, s.y + s.h - k + 3};
        for (int i = 0; i < 4; i++)
            rounded(w->renderer, (SDL_Rect){cx[i & 1], cy[i >> 1], k, k}, 2, color_on_ink);
    } else {
        snip_dim(w->renderer, view);
        const char *hint = "Drag to choose an area";
        const char *keys = "Arrows move it · Ctrl+arrows resize it · Esc cancels";
        int hw = SDL_min(view.w - 24, SDL_max(ph_text_width(hint, PH_TEXT(14, PH_FONT_MEDIUM)),
                                              ph_text_width(keys, PH_TEXT(11, PH_FONT_REGULAR))) + 28);
        int hy = view.y + 18;
        int kh = text_height(keys, hw - 28, PH_TEXT(11, PH_FONT_REGULAR));
        SDL_Rect pill = {view.x + (view.w - hw) / 2, hy, hw, 34 + kh};
        rounded(w->renderer, pill, 10, color_stage_raised);
        draw_text(w->renderer, hint, pill.x + 14, pill.y + 8, hw - 28, PH_TEXT(14, PH_FONT_MEDIUM),
                  color_on_ink);
        draw_text(w->renderer, keys, pill.x + 14, pill.y + 28, hw - 28, PH_TEXT(11, PH_FONT_REGULAR),
                  color_stage_muted);
    }
    rounded(w->renderer, bar, 12, color_stage_raised);
    for (int i = 0; i < SNIP_BUTTONS; i++) {
        bool enabled = snip_button_enabled(w, i);
        bool primary = i == SNIP_FIRST && enabled;
        if (w->snip_focus == i + 1)
            rounded(w->renderer, (SDL_Rect){buttons[i].x - 2, buttons[i].y - 2, buttons[i].w + 4,
                                            buttons[i].h + 4}, 9, color_live);
        rounded(w->renderer, buttons[i], 7, primary ? color_on_ink : color_stage);
        const char *label = snip_button_label(w, i);
        int font = PH_TEXT(12, PH_FONT_MEDIUM);
        int tw = ph_text_width(label, font);
        draw_text(w->renderer, label, buttons[i].x + (buttons[i].w - tw) / 2,
                  buttons[i].y + (buttons[i].h - ph_text_line_height(font)) / 2, tw + 2, font,
                  primary ? color_stage : enabled ? color_on_ink : color_stage_muted);
        accessible_chrome(w, buttons[i], CHROME_SNIP_FIRST + i, w->snip.serial, label, NULL,
                          !enabled, false, false);
    }
    const char *note = w->snip_note[0] ? w->snip_note
                       : !w->snip_text ? "Text selection needs Tesseract on this PC." : NULL;
    if (note) {
        int font = PH_TEXT(11, PH_FONT_MEDIUM);
        int left = w->snip_words ? 6 : view.x + 6;
        int right = w->snip_words ? picture_column_w(w, width) - 6 : view.x + view.w - 6;
        int nw = SDL_min(right - left, ph_text_width(note, font) + 24);
        int nh = text_height(note, nw - 24, font) + 14;
        int x = w->snip_words ? bar.x + (bar.w - nw) / 2 : bar.x + bar.w - nw;
        SDL_Rect pill = {SDL_max(left, SDL_min(x, right - nw)), bar.y - nh - 6, nw, nh};
        if (!w->snip_words && pill.y < view.y + 6)
            pill.y = bar.y + bar.h + 6;
        rounded(w->renderer, pill, 8, color_stage);
        draw_text(w->renderer, note, pill.x + 12, pill.y + 7, nw - 24, font, color_on_ink);
    }
}

static void snip_changed(ph_window *w, unsigned before)
{
    if (w->snip.serial != before) {
        w->snip_note[0] = 0;
        w->snip_reading = false;
    }
}

static void snip_text_cursor(ph_window *w, bool on_word)
{
    if (on_word && !w->snip_text_cursor)
        w->snip_text_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_IBEAM);
    if (on_word && w->snip_text_cursor)
        SDL_SetCursor(w->snip_text_cursor);
    else if (w->snip_text_cursor && SDL_GetCursor() == w->snip_text_cursor)
        SDL_SetCursor(SDL_GetDefaultCursor());
}

static void snip_leave_text(ph_window *w)
{
    snip_text_cursor(w, false);
    ph_ocr_result_free(w->snip_words);
    w->snip_words = NULL;
    w->snip_word_drag = false;
    w->snip_word_anchor = w->snip_word_end = -1;
    w->snip_focus = 0;
    w->snip_note[0] = 0;
}

static int snip_pick_word(const ph_window *w, int x, int y, bool nearest)
{
    int pick = -1;
    int64_t best = INT64_MAX;
    for (size_t i = 0; i < w->snip_words->count; i++) {
        ph_rect r = snip_word_box(w, i);
        if (!r.w)
            continue;
        int dx = SDL_max(0, SDL_max(r.x - x, x - (r.x + r.w - 1)));
        int dy = SDL_max(0, SDL_max(r.y - y, y - (r.y + r.h - 1)));
        if (!dx && !dy)
            return (int)i;
        int64_t distance = (int64_t)dx * dx + (int64_t)dy * dy;
        if (nearest && distance < best) {
            pick = (int)i;
            best = distance;
        }
    }
    return pick;
}

static void snip_select_all_text(ph_window *w)
{
    w->snip_word_anchor = 0;
    w->snip_word_end = (int)w->snip_words->count - 1;
}

static void snip_request(ph_window *w, ph_snip_request request)
{
    ph_rect area = {0};
    if (request == PH_SNIP_COPY_IMAGE || request == PH_SNIP_READ_TEXT || request == PH_SNIP_COPY_ALL_TEXT) {
        ph_snip selection = w->snip;
        if (!ph_snip_has_selection(&selection))
            ph_snip_select_all(&selection);
        if (!ph_snip_crop(&selection, &area)) {
            ph_window_snip_note(w, "Choose a larger area.", false);
            return;
        }
    }
    w->snip_request = request;
    w->snip_request_serial = w->snip.serial;
    w->snip_request_area = area;
}

static void snip_activate(ph_window *w, int button)
{
    if (!snip_button_enabled(w, button))
        return;
    if (!w->snip_words) {
        snip_request(w, button == SNIP_FIRST ? PH_SNIP_COPY_IMAGE
                        : button == SNIP_SECOND ? PH_SNIP_READ_TEXT : PH_SNIP_CANCEL);
    } else if (button == SNIP_FIRST) {
        w->snip_copy_first = (size_t)SDL_min(w->snip_word_anchor, w->snip_word_end);
        w->snip_copy_end = (size_t)SDL_max(w->snip_word_anchor, w->snip_word_end) + 1;
        snip_request(w, PH_SNIP_COPY_SELECTED_TEXT);
    } else if (button == SNIP_SECOND) {
        snip_select_all_text(w);
    } else {
        snip_leave_text(w);
    }
}

/* Everything inside the picture belongs to the snip: nothing reaches the iPhone. */
static bool snip_event(ph_window *w, const SDL_Event *event)
{
    int width, height;
    layout_size(w, &width, &height);
    SDL_Rect view, buttons[SNIP_BUTTONS], bar;
    snip_layout(w, width, height, &view, buttons, &bar);
    unsigned before = w->snip.serial;
    switch (event->type) {
    case SDL_TEXTINPUT:
    case SDL_TEXTEDITING:
    case SDL_KEYUP:
        return true;
    case SDL_KEYDOWN: {
        SDL_Scancode key = event->key.keysym.scancode;
        SDL_Keymod mod = event->key.keysym.mod;
        bool ctrl = (mod & (KMOD_CTRL | KMOD_GUI)) != 0, shift = (mod & KMOD_SHIFT) != 0;
        int step = shift ? PH_SNIP_BIG_STEP : PH_SNIP_STEP;
        if (key == SDL_SCANCODE_ESCAPE || key == SDL_SCANCODE_F7)
            snip_request(w, PH_SNIP_CANCEL);
        else if (key == SDL_SCANCODE_TAB) {
            for (int tries = 0; tries < SNIP_BUTTONS; tries++) {
                w->snip_focus = shift ? (w->snip_focus <= 1 ? SNIP_BUTTONS : w->snip_focus - 1)
                                      : w->snip_focus % SNIP_BUTTONS + 1;
                if (snip_button_enabled(w, w->snip_focus - 1))
                    break;
            }
        } else if (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER ||
                   key == SDL_SCANCODE_SPACE)
            snip_activate(w, w->snip_focus ? w->snip_focus - 1 : SNIP_FIRST);
        else if (ctrl && key == SDL_SCANCODE_C) {
            if (w->snip_words && shift)
                snip_select_all_text(w);
            if (!w->snip_words && shift) {
                if (snip_button_enabled(w, SNIP_SECOND))
                    snip_request(w, PH_SNIP_COPY_ALL_TEXT);
            } else {
                snip_activate(w, SNIP_FIRST);
            }
        } else if (ctrl && key == SDL_SCANCODE_A) {
            if (w->snip_words)
                snip_select_all_text(w);
            else
                ph_snip_select_all(&w->snip);
        } else if (key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_RIGHT ||
                   key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN) {
            if (w->snip_words) {
                int delta = key == SDL_SCANCODE_LEFT || key == SDL_SCANCODE_UP ? -1 : 1;
                int end = w->snip_word_end + delta;
                w->snip_word_end = SDL_max(0, SDL_min(end, (int)w->snip_words->count - 1));
                if (!shift || w->snip_word_anchor < 0)
                    w->snip_word_anchor = w->snip_word_end;
            } else {
                int dx = key == SDL_SCANCODE_LEFT ? -step : key == SDL_SCANCODE_RIGHT ? step : 0;
                int dy = key == SDL_SCANCODE_UP ? -step : key == SDL_SCANCODE_DOWN ? step : 0;
                ph_snip_nudge(&w->snip, dx, dy, ctrl);
            }
        }
        snip_changed(w, before);
        ph_window_redraw(w);
        return true;
    }
    case SDL_MOUSEWHEEL:
        return true;
    case SDL_MOUSEMOTION:
    case SDL_MOUSEBUTTONDOWN:
    case SDL_MOUSEBUTTONUP:
        break;
    default:
        return false;
    }
    int x = event->type == SDL_MOUSEMOTION ? event->motion.x : event->button.x;
    int y = event->type == SDL_MOUSEMOTION ? event->motion.y : event->button.y;
    /* The title bar and the side panels keep working. */
    if (!w->snip.dragging && !w->snip_word_drag && !w->snip_press &&
        (y < content_top(w) || x >= picture_column_w(w, width))) {
        snip_text_cursor(w, false);
        return false;
    }
    SDL_Point point = {x, y};
    int fx, fy, old_word = w->snip_word_end;
    if (w->snip_words && event->type == SDL_MOUSEMOTION) {
        bool on_word = SDL_PointInRect(&point, &view) &&
                       ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy) &&
                       snip_pick_word(w, fx, fy, false) >= 0;
        snip_text_cursor(w, w->snip_word_drag || on_word);
    }
    if (event->type == SDL_MOUSEBUTTONDOWN && event->button.button == SDL_BUTTON_LEFT) {
        for (int i = 0; i < SNIP_BUTTONS; i++)
            if (SDL_PointInRect(&point, &buttons[i])) {
                w->snip_press = i + 1;
                return true;
            }
        if (!SDL_PointInRect(&point, &bar) &&
            ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy)) {
            if (w->snip_words) {
                int word = SDL_PointInRect(&point, &view) ? snip_pick_word(w, fx, fy, false) : -1;
                w->snip_word_anchor = w->snip_word_end = word;
                w->snip_word_drag = word >= 0;
                w->snip_note[0] = 0;
            } else {
                ph_snip_press(&w->snip, fx, fy);
                if (w->snip_reading && w->snip.serial == before)
                    w->snip.serial++;
            }
            w->snip_focus = 0;
        }
    } else if (event->type == SDL_MOUSEMOTION && w->snip_word_drag &&
               ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy)) {
        w->snip_word_end = snip_pick_word(w, fx, fy, true);
    } else if (event->type == SDL_MOUSEMOTION && w->snip.dragging &&
               ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy)) {
        ph_snip_drag(&w->snip, fx, fy);
    } else if (event->type == SDL_MOUSEBUTTONUP && event->button.button == SDL_BUTTON_LEFT) {
        if (w->snip_press) {
            int button = w->snip_press - 1;
            w->snip_press = 0;
            if (SDL_PointInRect(&point, &buttons[button]))
                snip_activate(w, button);
        } else if (w->snip_word_drag) {
            if (ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy))
                w->snip_word_end = snip_pick_word(w, fx, fy, true);
            w->snip_word_drag = false;
        } else if (w->snip.dragging &&
                   ph_snip_frame_point(&w->snip, snip_ph_rect(view), x, y, &fx, &fy)) {
            ph_snip_release(&w->snip, fx, fy);
        }
    }
    snip_changed(w, before);
    if (event->type != SDL_MOUSEMOTION || w->snip.serial != before || w->snip_word_end != old_word)
        ph_window_redraw(w);
    return true;
}

bool ph_window_open_snip(ph_window *w, const AVFrame *frame, const ph_rect *screen,
                         bool text_available)
{
    if (!w || !frame || !screen || w->snip_open || !frame->data[0])
        return false;
    ph_snip snip;
    if (!ph_snip_begin(&snip, frame->width, frame->height, *screen))
        return false;
    SDL_SetYUVConversionMode(yuv_mode_for(frame));
    SDL_Texture *texture = SDL_CreateTexture(w->renderer, SDL_PIXELFORMAT_IYUV,
                                             SDL_TEXTUREACCESS_STATIC, frame->width, frame->height);
    if (!texture)
        return false;
    if (SDL_UpdateYUVTexture(texture, NULL, frame->data[0], frame->linesize[0], frame->data[1],
                             frame->linesize[1], frame->data[2], frame->linesize[2]) != 0) {
        SDL_DestroyTexture(texture);
        return false;
    }
    w->snip = snip;
    w->snip_texture = texture;
    w->snip_open = true;
    w->snip_text = text_available;
    w->snip_reading = false;
    w->snip_focus = w->snip_press = 0;
    w->snip_note[0] = 0;
    w->snip_request = PH_SNIP_NONE;
    w->clear_after_snip = false;
    /* The picture needs the room: put away what covers it. */
    w->help_visible = false;
    w->diagnostics_visible = false;
    if (w->settings_visible)
        close_view(w);
    ph_window_redraw(w);
    return true;
}

void ph_window_close_snip(ph_window *w)
{
    if (!w || !w->snip_open)
        return;
    w->snip_open = false;
    w->snip_request = PH_SNIP_NONE;
    w->snip_reading = false;
    snip_leave_text(w);
    if (w->snip_texture)
        SDL_DestroyTexture(w->snip_texture);
    w->snip_texture = NULL;
    if (w->clear_after_snip) {
        w->clear_after_snip = false;
        ph_window_clear(w);
        return;
    }
    if (w->has_picture)
        track_size(w, w->screen.w, w->screen.h);
    ph_window_redraw(w);
}

bool ph_window_snip_active(const ph_window *w)
{
    return w && w->snip_open;
}

ph_snip_request ph_window_take_snip(ph_window *w, ph_rect *area, unsigned *serial)
{
    if (!w || !w->snip_open)
        return PH_SNIP_NONE;
    ph_snip_request request = w->snip_request;
    w->snip_request = PH_SNIP_NONE;
    if (serial)
        *serial = w->snip_request_serial;
    if (area && (request == PH_SNIP_COPY_IMAGE || request == PH_SNIP_READ_TEXT ||
                 request == PH_SNIP_COPY_ALL_TEXT))
        *area = w->snip_request_area;
    return request;
}

unsigned ph_window_snip_serial(const ph_window *w)
{
    return w ? w->snip.serial : 0;
}

void ph_window_snip_show_text(ph_window *w, ph_rect area, ph_ocr_result *result)
{
    if (!w || !w->snip_open) {
        ph_ocr_result_free(result);
        return;
    }
    snip_leave_text(w);
    w->snip_words = result;
    w->snip_text_area = area;
    ph_window_snip_note(w, "Drag over words or choose Select all", false);
}

char *ph_window_snip_selected_text(const ph_window *w)
{
    return w ? ph_ocr_result_text(w->snip_words, w->snip_copy_first, w->snip_copy_end) : NULL;
}

void ph_window_snip_note(ph_window *w, const char *note, bool reading)
{
    if (!w || !w->snip_open)
        return;
    snprintf(w->snip_note, sizeof w->snip_note, "%s", note ? note : "");
    w->snip_reading = reading;
    if (reading && w->snip_focus == SNIP_SECOND + 1)
        w->snip_focus = SNIP_FIRST + 1;
    ph_window_redraw(w);
}

void ph_window_redraw(ph_window *w)
{
    int out_w, out_h, top, width, height;
    bool drew_picture = false;
    w->picture_presented = false;
    w->accessible_count = 0;

    bool dark = ph_workspace_dark(w->workspace);
    if (w->dark != dark) {
        w->dark = dark;
#ifdef _WIN32
        if (w->hwnd) {
            BOOL dark_frame = dark;
            DwmSetWindowAttribute(w->hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark_frame, sizeof dark_frame);
        }
#endif
    }
    SDL_Color background = ph_theme(dark)->background;
    SDL_SetRenderDrawColor(w->renderer, background.r, background.g, background.b, background.a);
    SDL_RenderClear(w->renderer);
    if (SDL_GetRendererOutputSize(w->renderer, &out_w, &out_h) != 0)
        return;
    layout_size(w, &width, &height);
    if (width < 1 || height < 1) return;
    if (!fullscreen_mirror(w) || w->snip_open)
        w->fullscreen_chrome = false;
    int bar = content_top(w);
    top = bar_output_px(bar, height, out_h);
    if (((w->has_picture && w->texture) || (w->snip_open && w->snip_texture)) && !w->pairing_visible) {
        int pic_out_w = (int)(picture_column_w(w, width) * ((float)out_w / (float)width) + 0.5f);
        if (pic_out_w > 0) {
            /* A snip shows the frozen picture with the geometry it was taken with. */
            SDL_Rect source = w->snip_open ? (SDL_Rect){w->snip.source.x, w->snip.source.y,
                                                        w->snip.source.w, w->snip.source.h}
                                           : w->screen;
            SDL_Rect content = {0, top, pic_out_w, out_h - top};
            int footer = w->snip_words ? bar_output_px(SNIP_TEXT_FOOTER, height, out_h) : 0;
            SDL_Rect dst = fit_rect(pic_out_w, content.h - footer, source.w, source.h);
            paint(w->renderer, content, 11, 12, 13, 255);
            dst.y += top;
            drew_picture = dst.w > 0 && dst.h > 0 &&
                           SDL_RenderCopy(w->renderer, w->snip_open ? w->snip_texture : w->texture,
                                          &source, &dst) == 0;
        }
    }
    /* Draw chrome in window points so text, spacing and hit areas agree on
     * high-DPI displays. Video keeps its full physical-pixel output above. */
    SDL_RenderSetScale(w->renderer, (float)out_w / (float)width, (float)out_h / (float)height);
    w->workspace_drawn = false;
    SDL_Rect content = {0, bar, width, height - bar};
    if (w->snip_open)
        draw_snip(w, width, height);
    if ((!w->has_picture || !w->texture || w->pairing_visible) && w->workspace) {
        if (!w->settings_visible && !w->setup.visible && !w->diagnostics_visible)
            draw_workspace(w, content, w->page);
    } else if (!w->has_picture || !w->texture)
        draw_waiting(w, width, height, bar);
    if (mirror_chrome(w) && (w->rail_open || w->transfers_open))
        draw_mirror_panels(w, width, height);
    if (w->help_visible)
        draw_help(w, width, height, bar);
    if (w->diagnostics_visible && !w->help_visible && !w->setup.visible)
        draw_diagnostics(w, width, height, bar);
    if (w->setup.visible)
        draw_setup(w, width, height, bar);
    if (w->workspace && mirror_chrome(w) && !w->settings_visible && w->transfers_open) {
        transfer_boxes t = transfers_layout(w, width, height);
        int y = t.clip.y + t.clip.h + 8;
        draw_workspace(w, (SDL_Rect){t.x, y, t.width, height - y},
                       w->transfer_tab ? PH_WORKSPACE_CLIPBOARD : PH_WORKSPACE_FILES);
    }
    if (w->settings_visible && !w->help_visible && !w->setup.visible && !w->diagnostics_visible) {
        if (w->workspace) {
            if (mirror_chrome(w)) {
                content.x = picture_column_w(w, width) + rail_span(w);
                content.w = width - content.x;
            }
            draw_workspace(w, content,
                           w->page == PH_WORKSPACE_HOME ? PH_WORKSPACE_SETTINGS : w->page);
        } else
            draw_settings(w, width, height);
    }
    SDL_Rect divider = pane_divider(w, width, height);
    if (divider.w) {
        chrome_colors ui = chrome_theme(dark);
        int x = divider.x + divider.w / 2;
        bool engaged = w->chrome_hover == CHROME_DIVIDER || w->chrome_press == CHROME_DIVIDER;
        rounded(w->renderer, (SDL_Rect){x, divider.y, 1, divider.h}, 0, ui.divider);
        int grip_h = SDL_min(32, divider.h);
        rounded(w->renderer, (SDL_Rect){x - 1, divider.y + (divider.h - grip_h) / 2, 3, grip_h},
                1, engaged ? ui.ink : ui.muted);
    }
    if (w->notice_until && w->notice[0] && !w->setup.visible) {
        int tw = SDL_min(width - 40, ph_text_width(w->notice, PH_TEXT(12, PH_FONT_MEDIUM)) + 28);
        int th = ph_text_height(w->notice, tw - 24, PH_TEXT(12, PH_FONT_MEDIUM)) + 16;
        SDL_Rect toast = {(width - tw) / 2, height - th - 16, tw, th};
        rounded(w->renderer, toast, 8, color_stage_raised);
        draw_text(w->renderer, w->notice, toast.x + 12, toast.y + 8, tw - 24,
                  PH_TEXT(12, PH_FONT_MEDIUM), color_on_ink);
    }
    if (chrome_visible(w))
        draw_bar(w, width, height);
    SDL_RenderSetScale(w->renderer, 1, 1);
#if defined(_WIN32) || defined(PH_HAVE_ATK)
    if (w->accessible_controls && w->workspace_drawn && !w->setup.visible && !w->diagnostics_visible) {
        int count = ph_workspace_accessible_count(w->workspace);
        for (int i = 0; i < count && w->accessible_count < PH_ACCESSIBILITY_MAX_CONTROLS; i++) {
            ph_workspace_control *entry = &w->accessible_controls[w->accessible_count];
            if (ph_workspace_accessible_control(w->workspace, i, entry)) {
                if (w->chrome_focus)
                    entry->focused = false;
                w->accessible_count++;
            }
        }
    }
    ph_accessibility_update(w->accessibility, w->accessible_controls, w->accessible_count);
#endif
    SDL_RenderPresent(w->renderer);
    if (received_history_visible(w))
        mark_received_read(w);
    w->picture_presented = drew_picture && !w->help_visible && !w->diagnostics_visible &&
                           !w->setup.visible && !w->snip_open &&
                           !(SDL_GetWindowFlags(w->window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED));
}

void ph_window_pump_accessibility(ph_window *w)
{
#ifdef PH_HAVE_ATK
    if (w)
        ph_accessibility_pump(w->accessibility);
#else
    (void)w;
#endif
}

void ph_window_clear(ph_window *w)
{
    /* A snip keeps its frozen picture; the window clears when it closes. */
    if (w->snip_open) {
        w->clear_after_snip = true;
        return;
    }
    bool return_to_waiting = w->has_picture && !system_placed(w);
    w->has_picture = false;
    if (return_to_waiting)
        place_waiting(w);
    else if (w->rail_open)
        update_minimum_size(w);
    w->pairing_visible = false;
    w->fit_w = w->fit_h = w->pending_w = w->pending_h = 0;
    w->aspect_resize_at = 0;
    ph_window_redraw(w);
}

static bool pointer_preview(const ph_window *w)
{
    /* A side pane can retain keyboard focus after Settings closes. Its
     * hit area is separate from the live picture. */
    return mirror_chrome(w) && !prompt_open(w);
}

static bool picture_point(const ph_window *w, int x, int y, double *vx, double *vy,
                          bool allow_side_preview)
{
    int win_w, win_h;
    SDL_Rect r;
    const double point_x = (x + 0.5) / w->content_scale;
    const double point_y = (y + 0.5) / w->content_scale;

    if (!w->has_picture || w->setup.visible ||
        (ph_window_help_visible(w) && !(allow_side_preview && pointer_preview(w))))
        return false;
    int bar = content_top(w);
    if (point_y < bar)
        return false;
    layout_size(w, &win_w, &win_h);
    if (win_h - bar < 1 ||
        over_fullscreen_chrome(w, win_w, (int)point_x, (int)point_y))
        return false;
    win_w = picture_column_w(w, win_w);
    r = fit_rect(win_w, win_h - bar, w->screen.w, w->screen.h);
    r.y += bar;
    if (r.w <= 0 || r.h <= 0 || point_x < r.x || point_y < r.y ||
        point_x >= r.x + r.w || point_y >= r.y + r.h)
        return false;
    *vx = (point_x - r.x) / r.w;
    *vy = (point_y - r.y) / r.h;
    return true;
}

bool ph_window_to_video(const ph_window *w, int x, int y, double *vx, double *vy)
{
    return w->control_ready && picture_point(w, x, y, vx, vy, true);
}

bool ph_window_picture_point(const ph_window *w, int x, int y, double *vx, double *vy)
{
    return picture_point(w, x, y, vx, vy, false);
}

void ph_window_video_size(const ph_window *w, int *width, int *height)
{
    *width = w->has_picture ? w->screen.w : 0;
    *height = w->has_picture ? w->screen.h : 0;
}

unsigned int ph_window_id(const ph_window *w)
{
    return SDL_GetWindowID(w->window);
}

static void dispatch_workspace_action(ph_window *w)
{
    uint64_t item = 0;
    ph_workspace_action action = ph_workspace_take_action(w->workspace, &item);
    switch (action) {
    case PH_WORKSPACE_SETTINGS_OPEN:
        ph_window_open_settings(w);
        break;
    case PH_WORKSPACE_HISTORY_OPEN:
    case PH_WORKSPACE_CLIPBOARD_OPEN:
        open_view(w, action == PH_WORKSPACE_HISTORY_OPEN ? PH_WORKSPACE_HISTORY : PH_WORKSPACE_CLIPBOARD,
                  w->settings_visible || mirror_chrome(w), ph_workspace_current_section(w->workspace));
        break;
    case PH_WORKSPACE_CLOSE:
        if (ph_window_send_target_open(w))
            w->workspace_action = PH_WORKSPACE_CANCEL_DEVICE_SEND;
        else if (ph_window_switch_prompt_open(w))
            w->workspace_action = PH_WORKSPACE_SWITCH_DECLINE;
        close_view(w);
        break;
    case PH_WORKSPACE_SEND_TO_DEVICE:
    case PH_WORKSPACE_SWITCH_ACCEPT:
    case PH_WORKSPACE_SWITCH_DECLINE:
        close_view(w);
        w->workspace_action = action;
        break;
    case PH_WORKSPACE_STATS:
        ph_window_toggle_statistics(w);
        break;
    case PH_WORKSPACE_SETUP:
        push_shortcut(w, SDL_SCANCODE_F2, KMOD_NONE);
        break;
    case PH_WORKSPACE_NEW_CODE:
    case PH_WORKSPACE_FORGET:
        w->new_code = true;
        break;
    case PH_WORKSPACE_CONTROLS:
        w->pending_action = PH_WINDOW_ACTION_PAUSE;
        break;
    case PH_WORKSPACE_SOUND:
        w->pending_action = PH_WINDOW_ACTION_MUTE;
        break;
    case PH_WORKSPACE_SOUND_MODE:
        /* Settings lists PC, Both, iPhone: ph_sound_mode 2, 1, 0. */
        if (item <= 2) {
            w->picked_sound_mode = 2 - (int)item;
            w->sound_mode = w->picked_sound_mode;
            w->pending_action = PH_WINDOW_ACTION_SOUND_MODE;
        }
        break;
    case PH_WORKSPACE_FEED:
        w->pending_action = PH_WINDOW_ACTION_FEED;
        break;
    case PH_WORKSPACE_FOLDER:
        w->pending_action = PH_WINDOW_ACTION_PICK_FOLDER;
        break;
    case PH_WORKSPACE_POINTER:
        if (w->relative) {
            w->relative = false;
            w->pending_action = PH_WINDOW_ACTION_POINTER_MODE;
        }
        break;
    case PH_WORKSPACE_CTRL_COMMAND:
        w->ctrl_command = !w->ctrl_command;
        w->pending_action = PH_WINDOW_ACTION_SAVE;
        break;
    case PH_WORKSPACE_MEDIA:
        w->media_keys = !w->media_keys;
        w->pending_action = PH_WINDOW_ACTION_SAVE;
        break;
    case PH_WORKSPACE_RELEASE:
        w->release_blur = !w->release_blur;
        w->pending_action = PH_WINDOW_ACTION_SAVE;
        break;
    case PH_WORKSPACE_TOOLBAR:
        toggle_toolbar(w);
        break;
    case PH_WORKSPACE_QUIT:
        w->pending_action = PH_WINDOW_ACTION_QUIT;
        break;
    case PH_WORKSPACE_NONE:
        break;
    default:
        w->workspace_action = action;
        w->action_item = item;
        break;
    }
}

#ifdef _WIN32
#define CAPTION_STYLE (WS_CAPTION | WS_SYSMENU | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)

static LRESULT windows_client_hit(ph_window *w, POINT point)
{
    RECT client;
    int width, height;
    if (!GetClientRect(w->hwnd, &client) || !PtInRect(&client, point))
        return HTNOWHERE;
    layout_size(w, &width, &height);
    /* Round down so the last client pixel stays inside the resize border at high DPI. */
    int x = (int)((int64_t)point.x * width / client.right);
    int y = (int)((int64_t)point.y * height / client.bottom);
    SDL_Point local = {ph_display_units(x, w->content_scale), ph_display_units(y, w->content_scale)};
    switch (hit_edges(w->window, &local, w)) {
    case SDL_HITTEST_RESIZE_TOPLEFT: return HTTOPLEFT;
    case SDL_HITTEST_RESIZE_TOP: return HTTOP;
    case SDL_HITTEST_RESIZE_TOPRIGHT: return HTTOPRIGHT;
    case SDL_HITTEST_RESIZE_RIGHT: return HTRIGHT;
    case SDL_HITTEST_RESIZE_BOTTOMRIGHT: return HTBOTTOMRIGHT;
    case SDL_HITTEST_RESIZE_BOTTOM: return HTBOTTOM;
    case SDL_HITTEST_RESIZE_BOTTOMLEFT: return HTBOTTOMLEFT;
    case SDL_HITTEST_RESIZE_LEFT: return HTLEFT;
    default: break;
    }
    switch (chrome_at(w, width, height, x, y)) {
    case CHROME_MIN: return HTMINBUTTON;
    case CHROME_MAX: return HTMAXBUTTON; /* Windows owns the Snap flyout. */
    case CHROME_CLOSE: return HTCLOSE;
    case CHROME_DRAG: return HTCAPTION;
    default: return HTCLIENT;
    }
}

static int caption_chrome(WPARAM hit)
{
    switch (hit) {
    case HTMINBUTTON: return CHROME_MIN;
    case HTMAXBUTTON: return CHROME_MAX;
    case HTCLOSE: return CHROME_CLOSE;
    default: return CHROME_NONE;
    }
}

static void caption_hover(ph_window *w, int button)
{
    if (w->caption_hover != button) {
        w->caption_hover = button;
        InvalidateRect(w->hwnd, NULL, FALSE);
    }
}

static bool windows_minmax(ph_window *w, MINMAXINFO *limits)
{
    MONITORINFO monitor = {.cbSize = sizeof monitor};
    if (!GetMonitorInfoW(MonitorFromWindow(w->hwnd, MONITOR_DEFAULTTONEAREST), &monitor))
        return false;

    /* SDL's borderless defaults use the primary screen size. This window has
     * native overlapped styles and its entire outer rectangle is client area. */
    limits->ptMaxPosition = (POINT){monitor.rcWork.left - monitor.rcMonitor.left,
                                   monitor.rcWork.top - monitor.rcMonitor.top};
    limits->ptMaxSize = (POINT){monitor.rcWork.right - monitor.rcWork.left,
                               monitor.rcWork.bottom - monitor.rcWork.top};
    if (!(monitor.dwFlags & MONITORINFOF_PRIMARY)) {
        MONITORINFO primary = {.cbSize = sizeof primary};
        if (GetMonitorInfoW(MonitorFromPoint((POINT){0, 0}, MONITOR_DEFAULTTOPRIMARY), &primary)) {
            /* Windows expands primary-sized maxima for the destination monitor.
             * NCCALCSIZE clips the resulting client rectangle to the work area. */
            limits->ptMaxSize.x = SDL_min(limits->ptMaxSize.x, primary.rcMonitor.right - primary.rcMonitor.left);
            limits->ptMaxSize.y = SDL_min(limits->ptMaxSize.y, primary.rcMonitor.bottom - primary.rcMonitor.top);
        }
    }
    int min_w, min_h;
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    int dpi = (int)GetDpiForWindow(w->hwnd);
    if (min_w > 0)
        limits->ptMinTrackSize.x = MulDiv(min_w, dpi, 96);
    if (min_h > 0)
        limits->ptMinTrackSize.y = MulDiv(min_h, dpi, 96);
    return true;
}

static bool windows_size_mirror(ph_window *w, WPARAM edge, RECT *rect)
{
    if (!w->has_picture || !w->texture || w->pairing_visible || w->settings_height_expansion ||
        w->screen.w < 2 || w->screen.h < 2 || !ph_workspace_keep_aspect(w->workspace) || system_placed(w))
        return false;

    UINT dpi = GetDpiForWindow(w->hwnd);
    int bar = MulDiv(PH_WINDOW_BAR_PX, (int)dpi, 96);
    int panels = MulDiv(side_panels_w(w), (int)dpi, 96);
    int width = rect->right - rect->left, height = rect->bottom - rect->top;
    if (width <= panels || height <= bar)
        return false;

    /* Size the orthogonal side during an edge drag. On a corner drag, fit
     * inside both requested sides while keeping the opposite corner fixed. */
    bool width_drives = edge == WMSZ_LEFT || edge == WMSZ_RIGHT;
    if (edge != WMSZ_LEFT && edge != WMSZ_RIGHT && edge != WMSZ_TOP && edge != WMSZ_BOTTOM)
        width_drives = (int64_t)(width - panels) * w->screen.h <= (int64_t)(height - bar) * w->screen.w;
    if (width_drives)
        height = MulDiv(width - panels, w->screen.h, w->screen.w) + bar;
    else
        width = MulDiv(height - bar, w->screen.w, w->screen.h) + panels;

    int min_w, min_h;
    SDL_GetWindowMinimumSize(w->window, &min_w, &min_h);
    MONITORINFO monitor = {.cbSize = sizeof monitor};
    if (width < MulDiv(min_w, (int)dpi, 96) || height < MulDiv(min_h, (int)dpi, 96) ||
        (GetMonitorInfoW(MonitorFromRect(rect, MONITOR_DEFAULTTONEAREST), &monitor) &&
         (width > monitor.rcWork.right - monitor.rcWork.left || height > monitor.rcWork.bottom - monitor.rcWork.top)))
        return false;

    if (edge == WMSZ_LEFT || edge == WMSZ_TOPLEFT || edge == WMSZ_BOTTOMLEFT)
        rect->left = rect->right - width;
    else
        rect->right = rect->left + width;
    if (edge == WMSZ_TOP || edge == WMSZ_TOPLEFT || edge == WMSZ_TOPRIGHT)
        rect->top = rect->bottom - height;
    else
        rect->bottom = rect->top + height;
    return true;
}

static bool install_native_caption(ph_window *w)
{
    HWND window = w->hwnd;
    if (!SetWindowSubclass(window, native_caption_proc, 2, (DWORD_PTR)w))
        return false;
    LONG_PTR style = GetWindowLongPtrW(window, GWL_STYLE);
    SetWindowLongPtrW(window, GWL_STYLE, (style & ~(LONG_PTR)WS_POPUP) | CAPTION_STYLE);
    SetWindowPos(window, NULL, 0, 0, 0, 0,
                 SWP_FRAMECHANGED | SWP_NOSIZE | SWP_NOMOVE | SWP_NOACTIVATE | SWP_NOZORDER);
    return true;
}

static LRESULT CALLBACK native_caption_proc(HWND window, UINT message, WPARAM wp, LPARAM lp,
                                             UINT_PTR id, DWORD_PTR context)
{
    ph_window *w = (ph_window *)context;
    bool fullscreen = (SDL_GetWindowFlags(w->window) & SDL_WINDOW_FULLSCREEN) != 0;
    if (message == WM_NCDESTROY) {
        RemoveWindowSubclass(window, native_caption_proc, id);
        w->hwnd = NULL;
        w->native_buttons = false;
    } else if (message == WM_DPICHANGED) {
        set_native_window_icons(w, LOWORD(wp));
    } else if (message == WM_STYLECHANGING && wp == (WPARAM)GWL_STYLE && !fullscreen) {
        /* Keep SDL's borderless client coordinates and Windows' ordinary
         * top-level window behavior when leaving full screen. */
        STYLESTRUCT *style = (STYLESTRUCT *)lp;
        style->styleNew = (style->styleNew & ~(DWORD)WS_POPUP) | CAPTION_STYLE;
    } else if (!fullscreen && message == WM_GETMINMAXINFO && windows_minmax(w, (MINMAXINFO *)lp)) {
        return 0;
    } else if (!fullscreen && message == WM_NCCALCSIZE) {
        /* Draw the entire bar in SDL. A Direct3D backbuffer covers the system
         * glyphs in an extended frame, even when they are still clickable. */
        RECT *client = wp ? &((NCCALCSIZE_PARAMS *)lp)->rgrc[0] : (RECT *)lp;
        if (IsZoomed(window)) {
            MONITORINFO monitor = {.cbSize = sizeof monitor};
            HMONITOR display = MonitorFromRect(client, MONITOR_DEFAULTTONEAREST);
            RECT visible;
            if (GetMonitorInfoW(display, &monitor) && IntersectRect(&visible, client, &monitor.rcWork))
                *client = visible;
        }
        return 0;
    } else if (!fullscreen && message == WM_NCHITTEST) {
        POINT point = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (ScreenToClient(window, &point)) {
            LRESULT hit = windows_client_hit(w, point);
            if (hit != HTNOWHERE)
                return hit;
        }
    } else if (!fullscreen && message == WM_SYSCOMMAND && (wp & 0xfff0) == SC_SIZE) {
        /* Only the system's interactive sizing loop may constrain the window
         * to the phone aspect ratio. Snap can size it while arranging windows. */
        w->native_sizing = true;
        LRESULT result = DefSubclassProc(window, message, wp, lp);
        w->native_sizing = false;
        return result;
    } else if (!fullscreen && w->native_sizing && message == WM_SIZING &&
               windows_size_mirror(w, wp, (RECT *)lp)) {
        return TRUE;
    } else if (!fullscreen && message == WM_NCMOUSEMOVE) {
        TRACKMOUSEEVENT track = {sizeof track, TME_NONCLIENT | TME_LEAVE, window, 0};
        int button = caption_chrome(wp);
        if (button && !w->caption_hover)
            TrackMouseEvent(&track);
        caption_hover(w, button);
    } else if (!fullscreen && message == WM_NCLBUTTONDOWN && caption_chrome(wp)) {
        w->caption_press = caption_chrome(wp);
        caption_hover(w, w->caption_press);
        SetCapture(window);
        return 0;
    } else if (w->caption_press && (message == WM_MOUSEMOVE || message == WM_LBUTTONUP ||
                                    message == WM_NCLBUTTONUP)) {
        POINT point = {GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (message == WM_NCLBUTTONUP)
            ScreenToClient(window, &point);
        int hit = caption_chrome(windows_client_hit(w, point));
        int button = hit == w->caption_press ? hit : CHROME_NONE;
        caption_hover(w, button);
        if (message != WM_MOUSEMOVE) {
            w->caption_press = CHROME_NONE;
            if (GetCapture() == window)
                ReleaseCapture();
            UINT command = button == CHROME_MIN ? SC_MINIMIZE : button == CHROME_CLOSE ? SC_CLOSE :
                           button == CHROME_MAX ? (IsZoomed(window) ? SC_RESTORE : SC_MAXIMIZE) : 0;
            if (command)
                PostMessageW(window, WM_SYSCOMMAND, command, 0);
        }
        return 0;
    } else if (message == WM_CANCELMODE || message == WM_CAPTURECHANGED ||
               (message == WM_ACTIVATE && LOWORD(wp) == WA_INACTIVE)) {
        bool pressed = w->caption_press != CHROME_NONE;
        w->caption_press = CHROME_NONE;
        caption_hover(w, CHROME_NONE);
        if (pressed && message != WM_CAPTURECHANGED && GetCapture() == window)
            ReleaseCapture();
    } else if (message == WM_NCMOUSELEAVE) {
        caption_hover(w, CHROME_NONE);
    }
    return DefSubclassProc(window, message, wp, lp);
}

#endif

#if defined(_WIN32) || defined(PH_HAVE_ATK)
static bool accessible_action(void *context, const ph_workspace_control *control,
                              bool focus_only, const char *value)
{
    ph_window *w = context;
    if (SDL_GetWindowFlags(w->window) & (SDL_WINDOW_HIDDEN | SDL_WINDOW_MINIMIZED))
        return false;
    if (control->window_action) {
        for (int i = 0; i < w->accessible_count; i++) {
            const ph_workspace_control *current = &w->accessible_controls[i];
            if (!current->window_action || current->disabled || current->static_text ||
                current->action != control->action || current->revision != control->revision ||
                strcmp(current->name, control->name))
                continue;
            int action = current->action;
            w->chrome_focus = focus_only ? action : CHROME_NONE;
            if (w->snip_open && action >= CHROME_SNIP_FIRST && action <= CHROME_SNIP_THIRD)
                w->snip_focus = action - CHROME_SNIP_FIRST + 1;
            if (!focus_only)
                activate_chrome(w, action);
            ph_window_redraw(w);
            return true;
        }
        return false;
    }
    if (!w->workspace_drawn || w->setup.visible || w->diagnostics_visible ||
        !ph_workspace_accessible_invoke(w->workspace, control, focus_only, value))
        return false;
    w->chrome_focus = CHROME_NONE;
    dispatch_workspace_action(w);
    ph_window_redraw(w);
    return true;
}
#endif

static void set_pane_resize_hover(ph_window *w, bool hovered)
{
    if (hovered) {
        if (!w->pane_resize_cursor)
            w->pane_resize_cursor = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_SIZEWE);
        if (w->pane_resize_cursor)
            SDL_SetCursor(w->pane_resize_cursor);
        w->chrome_hover = CHROME_DIVIDER;
    } else if (w->chrome_hover == CHROME_DIVIDER) {
        if (w->pane_resize_cursor && SDL_GetCursor() == w->pane_resize_cursor)
            SDL_SetCursor(SDL_GetDefaultCursor());
        w->chrome_hover = CHROME_NONE;
    }
}

static bool pane_resize_event(ph_window *w, const SDL_Event *event)
{
    bool motion = event->type == SDL_MOUSEMOTION;
    bool press = event->type == SDL_MOUSEBUTTONDOWN && event->button.button == SDL_BUTTON_LEFT;
    bool release = event->type == SDL_MOUSEBUTTONUP && event->button.button == SDL_BUTTON_LEFT;
    bool dragging = w->chrome_press == CHROME_DIVIDER;
    if ((!motion && !press && !release) || (w->chrome_down && !dragging))
        return false;
    if (!dragging && motion && (event->motion.state & SDL_BUTTON_LMASK))
        return false;

    int width, height;
    layout_size(w, &width, &height);
    SDL_Point point = motion ? (SDL_Point){event->motion.x, event->motion.y}
                             : (SDL_Point){event->button.x, event->button.y};
    SDL_Rect divider = pane_divider(w, width, height);
    if (dragging) {
        if (divider.w) {
            int rail = rail_span(w);
            int *pane = w->settings_visible ? &w->full_settings_width : &w->full_transfers_width;
            *pane = SDL_clamp(width - point.x + w->drag_dx, min_pane_width(w),
                              max_pane_width(w, width - rail, height));
        }
        if (release) {
            w->chrome_down = false;
            w->chrome_press = CHROME_NONE;
            SDL_CaptureMouse(SDL_FALSE);
            divider = pane_divider(w, width, height);
            set_pane_resize_hover(w, SDL_PointInRect(&point, &divider));
        }
        ph_window_redraw(w);
        return true;
    }

    bool hovered = SDL_PointInRect(&point, &divider);
    if (hovered != (w->chrome_hover == CHROME_DIVIDER)) {
        set_pane_resize_hover(w, hovered);
        ph_window_redraw(w);
    }
    if (press && hovered) {
        w->chrome_down = true;
        w->chrome_press = CHROME_DIVIDER;
        w->drag_dx = point.x - (divider.x + divider.w / 2);
        SDL_CaptureMouse(SDL_TRUE);
        return true;
    }
    return motion && hovered;
}

static void activate_chrome(ph_window *w, int hit)
{
    if (hit == CHROME_SETUP_CLOSE)
        push_shortcut(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    else if (hit == CHROME_SETUP_BACK)
        push_shortcut(w, SDL_SCANCODE_BACKSPACE, KMOD_NONE);
    else if (hit == CHROME_SETUP_NEXT)
        push_shortcut(w, SDL_SCANCODE_RETURN, KMOD_NONE);
    else if (hit >= CHROME_SNIP_FIRST && hit <= CHROME_SNIP_THIRD)
        snip_activate(w, hit - CHROME_SNIP_FIRST);
    else if (hit == CHROME_MIN) {
        w->chrome_hover = CHROME_NONE;
        w->fullscreen_chrome = false;
        SDL_MinimizeWindow(w->window);
    } else if (hit == CHROME_STOP_RECORDING)
        w->workspace_action = PH_WORKSPACE_RECORD;
    else if (hit == CHROME_DISMISS_STATS)
        ph_window_toggle_diagnostics(w);
    else if (hit == CHROME_ACT + RAIL_FULLSCREEN ||
             (hit == CHROME_MAX && (SDL_GetWindowFlags(w->window) & SDL_WINDOW_FULLSCREEN))) {
        w->workspace_action = PH_WORKSPACE_FULLSCREEN;
        w->fullscreen_chrome = false;
        w->chrome_hover = CHROME_NONE;
    }
    else if (hit == CHROME_MAX)
        toggle_zoom(w->window);
    else if (hit == CHROME_COPY && w->pull_hint[0]) {
        if (SDL_SetClipboardText(w->pull_hint) == 0) w->copied_until = SDL_GetTicks64() + 1800;
        ph_window_redraw(w);
    }
    else if (hit == CHROME_NEW_CODE && w->pull_hint[0]) {
        w->new_code = true;
        ph_window_redraw(w);
    }
    else if (hit == CHROME_SETTINGS) {
        if (w->settings_visible && w->page == PH_WORKSPACE_HOME)
            close_view(w);
        else
            ph_window_open_settings(w);
        w->modal_scroll = 0;
        ph_window_redraw(w);
    }
    else if (hit >= CHROME_SET && hit < CHROME_SET + SET_ROWS * 2) {
        int row = (hit - CHROME_SET) / 2, side = (hit - CHROME_SET) % 2;
        switch (row) {
        case SET_POINTER:
            if (w->relative) {
                w->relative = false;
                w->pending_action = PH_WINDOW_ACTION_POINTER_MODE;
            }
            break;
        case SET_WHEEL:
            if (w->feed_on != (side == 1)) {
                w->feed_on = side == 1;
                w->pending_action = PH_WINDOW_ACTION_FEED;
            }
            break;
        case SET_PAUSE:
            w->paused = !w->paused;
            w->pending_action = PH_WINDOW_ACTION_PAUSE;
            break;
        case SET_GUIDE:
            push_shortcut(w, SDL_SCANCODE_F2, KMOD_NONE);
            break;
        case SET_CTRL:
            w->ctrl_command = !w->ctrl_command;
            w->pending_action = PH_WINDOW_ACTION_SAVE;
            break;
        case SET_MEDIA:
            w->media_keys = !w->media_keys;
            w->pending_action = PH_WINDOW_ACTION_SAVE;
            break;
        case SET_BLUR:
            w->release_blur = !w->release_blur;
            w->pending_action = PH_WINDOW_ACTION_SAVE;
            break;
        case SET_SOUND:
            w->sound_on = !w->sound_on;
            w->pending_action = PH_WINDOW_ACTION_MUTE;
            break;
        case SET_SAVE:
            if (side == 1)
                w->pending_action = PH_WINDOW_ACTION_PICK_FOLDER;
            else if (w->save_custom)
                w->pending_action = PH_WINDOW_ACTION_SAVE_DOWNLOADS;
            break;
        case SET_COPY:
            if (w->pull_hint[0] && SDL_SetClipboardText(w->pull_hint) == 0)
                w->copied_until = SDL_GetTicks64() + 1800;
            break;
        case SET_FORGET:
            w->pending_action = PH_WINDOW_ACTION_FORGET;
            break;
        case SET_QUIT:
            w->pending_action = PH_WINDOW_ACTION_QUIT;
            break;
        }
        ph_window_redraw(w);
    }
    else if (hit == CHROME_SETUP)
        push_shortcut(w, SDL_SCANCODE_F2, KMOD_NONE);
    else if (hit == CHROME_HELP)
        push_shortcut(w, SDL_SCANCODE_F1, KMOD_NONE);
    else if (hit == CHROME_STATS)
        push_shortcut(w, SDL_SCANCODE_F3, KMOD_NONE);
    else if (hit == CHROME_RAIL)
        toggle_toolbar(w);
    else if (hit == CHROME_TRANSFERS) {
        if (w->settings_visible && w->page == PH_WORKSPACE_HISTORY) {
            close_view(w);
        } else if (w->settings_visible) {
            open_view(w, PH_WORKSPACE_HISTORY, true, ph_workspace_current_section(w->workspace));
        } else {
            toggle_transfers(w);
        }
    }
    else if (hit == CHROME_TAB_FILES || hit == CHROME_TAB_CLIP) {
        w->transfer_tab = hit == CHROME_TAB_CLIP;
        ph_window_redraw(w);
    }
    else if (hit >= CHROME_ACT && hit < CHROME_ACT + RAIL_ACTIONS) {
        w->workspace_action = PH_WORKSPACE_PHONE_SHORTCUT;
        w->action_item = action_shortcuts[hit - CHROME_ACT];
    }
    else if (hit == CHROME_CLOSE) {
        if (w->workspace) {
            w->workspace_action = PH_WORKSPACE_HIDE;
            return;
        }
        SDL_Event quit;
        SDL_zero(quit);
        quit.type = SDL_QUIT;
        SDL_PushEvent(&quit);
    }
}

static bool modal_chrome_key(ph_window *w, const SDL_KeyboardEvent *event)
{
    SDL_Scancode key = event->keysym.scancode;
    if (key == SDL_SCANCODE_TAB && !(event->keysym.mod & (KMOD_CTRL | KMOD_ALT | KMOD_GUI))) {
        if (event->type == SDL_KEYDOWN && !event->repeat) {
            int actions[3], count = 0, focus = -1;
            for (int i = 0; i < w->accessible_count && count < (int)SDL_arraysize(actions); ++i) {
                const ph_workspace_control *item = &w->accessible_controls[i];
                bool target = w->setup.visible ? item->action >= CHROME_SETUP_CLOSE && item->action <= CHROME_SETUP_NEXT
                                               : item->action == CHROME_DISMISS_STATS;
                if (!target || item->disabled || item->static_text)
                    continue;
                if (w->chrome_focus == item->action)
                    focus = count;
                actions[count++] = item->action;
            }
            if (count) {
                int next = event->keysym.mod & KMOD_SHIFT ? (focus <= 0 ? count - 1 : focus - 1)
                                                         : (focus + 1) % count;
                w->chrome_focus = actions[next];
                ph_window_redraw(w);
            }
        }
        return true;
    }
    if (w->chrome_focus && (key == SDL_SCANCODE_RETURN || key == SDL_SCANCODE_KP_ENTER ||
                            key == SDL_SCANCODE_SPACE)) {
        if (event->type == SDL_KEYDOWN && !event->repeat) {
            int action = w->chrome_focus;
            w->chrome_focus = CHROME_NONE;
            activate_chrome(w, action);
            ph_window_redraw(w);
        }
        return true;
    }
    return false;
}

bool ph_window_chrome_event(ph_window *w, const SDL_Event *event)
{
    int win_w = 1, win_h = 1, x, y, hit;
    SDL_Event pointer;

    if (!w || !event)
        return false;
    if (event->type == SDL_WINDOWEVENT) {
        Uint8 state = event->window.event;
        bool cancel_press = state == SDL_WINDOWEVENT_FOCUS_LOST || state == SDL_WINDOWEVENT_MINIMIZED ||
                            state == SDL_WINDOWEVENT_HIDDEN;
        bool clear_hover = cancel_press || state == SDL_WINDOWEVENT_LEAVE;
        if (w->snip_open && clear_hover)
            snip_text_cursor(w, false);
        if (w->snip_open && cancel_press) {
            w->snip_word_drag = false;
            w->snip.dragging = false;
            w->snip_press = 0;
        }
        if (cancel_press)
            w->chrome_focus = CHROME_NONE;
        if (cancel_press && w->chrome_down) {
            w->chrome_down = w->chrome_drag = false;
            w->chrome_press = CHROME_NONE;
            SDL_CaptureMouse(SDL_FALSE);
        }
        if (clear_hover && (w->chrome_hover != CHROME_NONE || w->fullscreen_chrome)) {
            set_pane_resize_hover(w, false);
            w->chrome_hover = CHROME_NONE;
            w->fullscreen_chrome = false;
            if (state != SDL_WINDOWEVENT_MINIMIZED && state != SDL_WINDOWEVENT_HIDDEN)
                ph_window_redraw(w);
        }
        return false;
    }
    if (w->content_scale != 1.0f) {
        if (event->type == SDL_MOUSEMOTION) {
            pointer = *event;
            pointer.motion.x = ph_display_point(event->motion.x, w->content_scale);
            pointer.motion.y = ph_display_point(event->motion.y, w->content_scale);
            event = &pointer;
        } else if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP) {
            pointer = *event;
            pointer.button.x = ph_display_point(event->button.x, w->content_scale);
            pointer.button.y = ph_display_point(event->button.y, w->content_scale);
            event = &pointer;
        }
    }
    if (w->snip_open && snip_event(w, event))
        return true;
    if ((w->setup.visible || (w->diagnostics_visible && !w->help_visible)) &&
        (event->type == SDL_KEYDOWN || event->type == SDL_KEYUP) && modal_chrome_key(w, &event->key))
        return true;
    if (event->type == SDL_MOUSEBUTTONDOWN)
        w->chrome_focus = CHROME_NONE;
    if (w->settings_visible && mirror_chrome(w) &&
        (event->type == SDL_KEYDOWN || event->type == SDL_KEYUP) &&
        event->key.keysym.scancode == SDL_SCANCODE_RETURN && (event->key.keysym.mod & KMOD_LALT)) {
        if (event->type == SDL_KEYDOWN && !event->key.repeat)
            w->workspace_action = PH_WORKSPACE_FULLSCREEN;
        return true;
    }
    layout_size(w, &win_w, &win_h);
    bool over_chrome = false;
    bool over_header = false;
    if (fullscreen_mirror(w) && !w->snip_open) {
        if (event->type == SDL_MOUSEMOTION) {
            x = event->motion.x;
            y = event->motion.y;
            /* Enter at the top edge, then keep both bars available while using them. */
            bool reveal = x >= 0 && x < win_w && y >= 0 && y < win_h &&
                          ((y < FULLSCREEN_REVEAL_PX && !(event->motion.state & SDL_BUTTON_LMASK)) ||
                           over_fullscreen_chrome(w, win_w, x, y));
            if (reveal != w->fullscreen_chrome) {
                w->fullscreen_chrome = reveal;
                set_pane_resize_hover(w, false);
                w->chrome_hover = CHROME_NONE;
                ph_window_redraw(w);
            }
        } else if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP) {
            x = event->button.x;
            y = event->button.y;
        } else if (event->type == SDL_MOUSEWHEEL) {
#if SDL_VERSION_ATLEAST(2, 26, 0)
            x = event->wheel.mouseX;
            y = event->wheel.mouseY;
#else
            SDL_GetMouseState(&x, &y);
#endif
            x = ph_display_point(x, w->content_scale);
            y = ph_display_point(y, w->content_scale);
        } else {
            x = y = -1;
        }
        over_chrome = x >= 0 && x < win_w && y >= 0 && y < win_h &&
                      over_fullscreen_chrome(w, win_w, x, y);
        over_header = over_chrome && y < PH_WINDOW_BAR_PX;
        if (over_chrome && event->type == SDL_MOUSEWHEEL)
            return true;
    }
    if ((!over_header || w->chrome_press == CHROME_DIVIDER) && pane_resize_event(w, event))
        return true;
    if (w->pairing_visible && !w->settings_visible && !w->setup.visible &&
        w->page == PH_WORKSPACE_HOME && event->type == SDL_KEYDOWN &&
        event->key.keysym.scancode == SDL_SCANCODE_ESCAPE &&
        !ph_workspace_owns_keyboard(w->workspace)) {
        w->pairing_visible = false;
        ph_window_redraw(w);
        return true;
    }
    if (w->workspace_drawn && !over_chrome && !w->chrome_down &&
        ph_workspace_event(w->workspace, event, w->content_scale)) {
        dispatch_workspace_action(w);
        if (event->type == SDL_MOUSEMOTION && w->chrome_hover != CHROME_NONE) {
            w->chrome_hover = CHROME_NONE;
            ph_window_redraw(w);
        } else if (event->type != SDL_MOUSEMOTION) {
            ph_window_redraw(w);
        }
        return true;
    }
    if ((w->help_visible || w->setup.visible || (w->settings_visible && !w->workspace)) &&
        event->type == SDL_MOUSEWHEEL) {
        double amount = event->wheel.y;
#if SDL_VERSION_ATLEAST(2, 0, 18)
        if (event->wheel.preciseY != 0) amount = event->wheel.preciseY;
#endif
        if (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED) amount = -amount;
        if (amount > 20) amount = 20;
        if (amount < -20) amount = -20;
        w->modal_scroll -= (int)(amount * 40);
        ph_window_redraw(w);
        return true;
    }
    if ((w->help_visible || w->setup.visible) &&
        (event->type == SDL_KEYDOWN || event->type == SDL_KEYUP)) {
        SDL_Scancode key = event->key.keysym.scancode;
        if (key == SDL_SCANCODE_PAGEDOWN || key == SDL_SCANCODE_PAGEUP ||
            (w->help_visible && (key == SDL_SCANCODE_HOME || key == SDL_SCANCODE_END ||
                                key == SDL_SCANCODE_UP || key == SDL_SCANCODE_DOWN))) {
            if (event->type == SDL_KEYDOWN) {
                if (key == SDL_SCANCODE_HOME) w->modal_scroll = 0;
                else if (key == SDL_SCANCODE_END) w->modal_scroll = w->modal_max_scroll;
                else w->modal_scroll += key == SDL_SCANCODE_PAGEUP ? -240
                                          : key == SDL_SCANCODE_UP ? -40
                                          : key == SDL_SCANCODE_DOWN ? 40 : 240;
                ph_window_redraw(w);
            }
            return true;
        }
    }
    if (w->diagnostics_visible && !w->setup.visible && !w->help_visible) {
        if (event->type == SDL_KEYDOWN || event->type == SDL_KEYUP) {
            SDL_Scancode key = event->key.keysym.scancode;
            if (event->type == SDL_KEYDOWN && !event->key.repeat &&
                (key == SDL_SCANCODE_ESCAPE || key == SDL_SCANCODE_F3))
                ph_window_toggle_diagnostics(w);
            return true;
        }
        if (event->type == SDL_MOUSEWHEEL)
            return true;
        if (event->type == SDL_MOUSEMOTION && !w->chrome_drag &&
            chrome_at(w, win_w, win_h, event->motion.x, event->motion.y) == CHROME_NONE) {
            if (w->chrome_hover != CHROME_NONE) {
                w->chrome_hover = CHROME_NONE;
                ph_window_redraw(w);
            }
            return true;
        }
        if ((event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP) &&
            !w->chrome_down &&
            chrome_at(w, win_w, win_h, event->button.x, event->button.y) == CHROME_NONE)
            return true;
    }
    if (w->settings_visible && !w->workspace)
        load_save_place(w);
    if (event->type == SDL_MOUSEMOTION) {
        Uint32 held;
        x = event->motion.x;
        y = event->motion.y;
        if (w->chrome_drag) {
            int gx, gy;
            SDL_GetGlobalMouseState(&gx, &gy);
            SDL_SetWindowPosition(w->window, gx - w->drag_dx, gy - w->drag_dy);
            return true;
        }
        hit = chrome_at(w, win_w, win_h, x, y);
        if (hit != w->chrome_hover) {
            w->chrome_hover = hit;
            ph_window_redraw(w);
        }
        held = SDL_GetMouseState(NULL, NULL);
        if ((held & SDL_BUTTON_LMASK) && !w->chrome_down)
            return false;
        return hit != CHROME_NONE;
    }
    if (event->type != SDL_MOUSEBUTTONDOWN && event->type != SDL_MOUSEBUTTONUP)
        return false;
    x = event->button.x;
    y = event->button.y;
    hit = chrome_at(w, win_w, win_h, x, y);
    if (event->button.button != SDL_BUTTON_LEFT)
        return hit != CHROME_NONE;
    if (event->type == SDL_MOUSEBUTTONDOWN) {
        if (hit == CHROME_NONE)
            return false;
        w->chrome_down = true;
        w->chrome_press = hit;
        SDL_CaptureMouse(SDL_TRUE);
        if (hit == CHROME_DRAG && event->button.clicks >= 2) {
            w->chrome_drag = false;
            toggle_zoom(w->window);
        } else if (hit == CHROME_DRAG &&
                   (SDL_GetWindowFlags(w->window) & SDL_WINDOW_MAXIMIZED) == 0) {
            int gx, gy, wx, wy;
            SDL_GetGlobalMouseState(&gx, &gy);
            SDL_GetWindowPosition(w->window, &wx, &wy);
            w->drag_dx = gx - wx;
            w->drag_dy = gy - wy;
            w->chrome_drag = true;
        }
        return true;
    }
    if (!w->chrome_down)
        return false;
    w->chrome_down = false;
    w->chrome_drag = false;
    SDL_CaptureMouse(SDL_FALSE);
    int pressed = w->chrome_press;
    w->chrome_press = CHROME_NONE;
    if (hit == pressed)
        activate_chrome(w, hit);
    return true;
}

void ph_window_destroy(ph_window *w)
{
    if (!w)
        return;
#ifdef _WIN32
    if (w->native_buttons && w->hwnd)
        RemoveWindowSubclass(w->hwnd, native_caption_proc, 2);
#endif
#if defined(_WIN32) || defined(PH_HAVE_ATK)
    ph_accessibility_detach(w->accessibility);
#endif
    free(w->accessible_controls);
    if (w->pane_resize_cursor) {
        if (SDL_GetCursor() == w->pane_resize_cursor)
            SDL_SetCursor(SDL_GetDefaultCursor());
        SDL_FreeCursor(w->pane_resize_cursor);
    }
    ph_workspace_destroy(w->workspace);
    ph_ocr_result_free(w->snip_words);
    if (w->snip_text_cursor) {
        snip_text_cursor(w, false);
        SDL_FreeCursor(w->snip_text_cursor);
    }
    if (w->snip_texture)
        SDL_DestroyTexture(w->snip_texture);
    if (w->texture)
        SDL_DestroyTexture(w->texture);
    if (w->lockup)
        SDL_DestroyTexture(w->lockup);
    if (w->mark)
        SDL_DestroyTexture(w->mark);
    if (w->mark_on_dark)
        SDL_DestroyTexture(w->mark_on_dark);
    if (w->lockup_on_dark)
        SDL_DestroyTexture(w->lockup_on_dark);
    if (w->renderer) {
        ph_ui_release_drawing(w->renderer);
        ph_icon_release(w->renderer);
        ph_text_detach(w->renderer);
    }
    if (w->renderer)
        SDL_DestroyRenderer(w->renderer);
    if (w->window)
        SDL_DestroyWindow(w->window);
#ifdef _WIN32
    if (w->small_icon)
        DestroyIcon(w->small_icon);
    if (w->large_icon)
        DestroyIcon(w->large_icon);
#endif
    free(w);
}
