#include "ui/workspace.h"
#include "files/thumbs.h"
#include "ui/clipboard_preview.h"
#include "ui/control_icons.h"
#include "ui/display_scale.h"
#include "ui/drawing.h"
#include "ui/text.h"
#include "ui/theme.h"
#include "ui/vendor/qrcodegen.h"
#include "core/config.h"
#include "core/secure_link.h"
#include "core/upath.h"
#include "core/version.h"
#include <ctype.h>
#include <math.h>
#include <pthread.h>
#include <stdatomic.h>
#include <time.h>
#include "ui/settings_help.h"

typedef struct ui_hit {
    SDL_Rect box;
    int action;
    uint64_t id, revision;
    char name[96];
} ui_hit;
enum {
    UI_SECTION = 100,
    UI_THEME = 120,
    UI_FILTER = 130,
    UI_SELECT = 140,
    UI_COPY_ADDRESS,
    UI_COPY_CODE,
    UI_HISTORY,
    UI_SEARCH,
    UI_CLIP_CHECK,
    UI_CLIP_REMOVE,
    UI_CLIP_DELETE,
    UI_CLEAR,
    UI_CONFIRM,
    UI_CANCEL,
    UI_TRAY,
    UI_NOTIFY,
    UI_SYNC,
    UI_TO_PHONE,
    UI_TO_PC,
    UI_GUIDES,
    UI_SHORTCUTS,
    UI_DATE,
    UI_RENAME,
    UI_DISCONNECT,
    UI_FORGET,
    UI_REVIEW,
    UI_SELECT_DEVICE,
    UI_REJECT,
    UI_EDIT_DEVICE,
    UI_SECTION_MENU,
    UI_MANUAL_PAIRING,
    UI_HELP_GUIDE,
    UI_SIGN_IN,
    UI_KEEP_ASPECT,
    UI_CLIP_PHOTO,
    UI_STATUS_ROW, /* Read-only status, for focus and screen readers */
    UI_PAIRED_HOME,
    UI_PAIRING_DEVICE_PAGE
};
struct ph_workspace {
    ph_history *history;
    SDL_Renderer *renderer;
    SDL_Rect rect;
    ph_workspace_view view;
    ph_workspace_live live;
    ui_hit hits[PH_WORKSPACE_MAX_CONTROLS];
    ui_hit pressed, focused;
    struct {
        SDL_Rect box;
        char text[320];
    } tooltips[PH_WORKSPACE_MAX_CONTROLS];
    int tooltips_n;
    char hovered_tip[320];
    SDL_Point tip_anchor;
    Uint64 tip_since;
    bool tip_visible;
    int hits_n, section, filter, scroll, theme, confirm;
    uint64_t confirm_id; /* the history record a question is about */
    char confirm_file[256];
    int press_x, press_y; /* where the left button went down */
    int scroll_limit, detail_scroll, detail_scroll_limit;
    SDL_Rect detail_scroll_box;
    uint64_t revision;
    size_t cursor, anchor;
    ph_session_state sessions;
    size_t send_count;
    char switch_phone[64], switch_active[64];
    char device_id[129], edit_value[129];
    bool section_menu, date_menu;
    int date_range;
    struct {
        uint64_t id;
        ph_file_availability value;
    } availability[64];
    uint64_t selected, clip_selected[100];
    size_t clip_selected_n;
    struct {
        uint64_t id;
        SDL_Texture *texture;
        int width, height;
    } previews[24];
    /* File history pictures, by path and size; least recently drawn goes first. */
    struct {
        char path[1024];
        int side, width, height, media_width, media_height;
        ph_thumb_kind kind;
        double duration;
        SDL_Texture *texture;
        uint64_t used;
    } thumbs[32];
    uint64_t thumb_clock;
    bool history_open, editing, tray, notifications, sync, to_phone, to_pc, shortcuts;
    bool clipboard_preferences_failed;
    bool launch_at_sign_in, launch_managed, keep_aspect;
    bool saved_iphones_open;
    bool manual_pairing_pending; /* open Connect manually on the next pairing screen */
    int pairing_device_page;
    unsigned expanded_guides;
    char search[256];
    char clip_search[256], clip_matched_query[256];
    struct {
        uint64_t id;
        const char *match; /* Points into the entry while its ID is current. */
    } clip_matches[100];
    char error[128];
    ph_workspace_action action;
    uint64_t action_id;
    atomic_bool system_dark, stop;
    pthread_t theme_thread;
    bool theme_started;
    SDL_Color ink, muted, surface, background, border, selected_bg, positive;
    SDL_Color accent, accent_text, accent_line, text_selection;
};
static const char *pc_name(const ph_workspace *u)
{
    return u->live.pc[0] ? u->live.pc : "Porthole";
}

static const char *phone_name(const ph_workspace *u)
{
    return u->live.phone[0] ? u->live.phone : "iPhone";
}

static void clear_previews(ph_workspace *u)
{
    for (size_t i = 0; i < SDL_arraysize(u->previews); i++)
        if (u->previews[i].texture)
            SDL_DestroyTexture(u->previews[i].texture);
    memset(u->previews, 0, sizeof u->previews);
    for (size_t i = 0; i < SDL_arraysize(u->thumbs); i++)
        if (u->thumbs[i].texture)
            SDL_DestroyTexture(u->thumbs[i].texture);
    memset(u->thumbs, 0, sizeof u->thumbs);
}
static void color(SDL_Renderer *r, SDL_Color c)
{
    SDL_SetRenderDrawColor(r, c.r, c.g, c.b, c.a);
}
static void rect(ph_workspace *u, SDL_Rect b, SDL_Color c)
{
    color(u->renderer, c);
    SDL_RenderFillRect(u->renderer, &b);
}
static void rounded(ph_workspace *u, SDL_Rect b, int radius, SDL_Color c)
{
    ph_ui_round_rect(u->renderer, b, radius, c);
}
static int text(ph_workspace *u, const char *s, int x, int y, int width, int size, bool bold,
                SDL_Color c)
{
    return ph_text_draw(u->renderer, s, x, y, width,
                        PH_TEXT(size, bold ? PH_FONT_MEDIUM : PH_FONT_REGULAR), c);
}

static void tooltip(ph_workspace *u, SDL_Rect box, const char *label)
{
    if (u->tooltips_n >= (int)SDL_arraysize(u->tooltips) ||
        !SDL_IntersectRect(&box, &u->rect, &box))
        return;
    if (SDL_RenderIsClipEnabled(u->renderer)) {
        SDL_Rect clip;
        SDL_RenderGetClipRect(u->renderer, &clip);
        if (!SDL_IntersectRect(&box, &clip, &box))
            return;
    }
    int i = u->tooltips_n++;
    u->tooltips[i].box = box;
    snprintf(u->tooltips[i].text, sizeof u->tooltips[i].text, "%s", label);
}

static void fitted_text(ph_workspace *u, const char *s, int x, int y, int width, int font,
                        SDL_Color c)
{
    if (width < 12)
        return;
    char buf[320];
    size_t n = strcspn(s, "\r\n");
    bool truncated = s[n] != 0 || n >= sizeof buf - 4;
    if (n >= sizeof buf - 4) {
        n = sizeof buf - 4;
        while (n && ((unsigned char)s[n] & 192) == 128)
            n--;
    }
    memcpy(buf, s, n);
    buf[n] = 0;
    while (n && ph_text_width(buf, font) > width - (truncated ? ph_text_width("…", font) : 0)) {
        do {
            n--;
        } while (n && ((unsigned char)buf[n] & 192) == 128);
        truncated = true;
        buf[n] = 0;
    }
    if (truncated) {
        strcat(buf, "…");
        tooltip(u, (SDL_Rect){x, y, width, ph_text_line_height(font)}, s);
    }
    ph_text_draw(u->renderer, buf, x, y, width, font, c);
}
static void fitted_label(ph_workspace *u, const char *s, int x, int y, int width, int size,
                         bool bold, SDL_Color c)
{
    fitted_text(u, s, x, y, width, PH_TEXT(size, bold ? PH_FONT_MEDIUM : PH_FONT_REGULAR), c);
}
static void line(ph_workspace *u, int x, int y, int width)
{
    rect(u, (SDL_Rect){x, y, width, 1}, u->border);
}
static void card(ph_workspace *u, SDL_Rect b)
{
    rounded(u, b, 12, u->border);
    b.x++;
    b.y++;
    b.w -= 2;
    b.h -= 2;
    rounded(u, b, 11, u->surface);
}
static void hit(ph_workspace *u, SDL_Rect b, int action, uint64_t id, const char *name)
{
    SDL_Rect clipped;
    if (SDL_RenderIsClipEnabled(u->renderer)) {
        SDL_Rect viewport;
        SDL_RenderGetClipRect(u->renderer, &viewport);
        if (!SDL_IntersectRect(&b, &viewport, &clipped))
            return;
        b = clipped;
    }
    if (u->hits_n < (int)SDL_arraysize(u->hits) && SDL_IntersectRect(&b, &u->rect, &clipped)) {
        ui_hit *target = &u->hits[u->hits_n++];
        *target = (ui_hit){.box = clipped, .action = action, .id = id,
                           .revision = u->revision};
        snprintf(target->name, sizeof target->name, "%s", name);
    }
}

static bool same_hit(const ui_hit *a, const ui_hit *b)
{
    return a->action == b->action && a->id == b->id && a->revision == b->revision &&
           !strcmp(a->name, b->name);
}

static int focused_index(const ph_workspace *u)
{
    for (int i = 0; i < u->hits_n; i++)
        if (u->hits[i].action == u->focused.action && u->hits[i].id == u->focused.id &&
            u->hits[i].revision == u->focused.revision)
            return i;
    return -1;
}

static void action_button(ph_workspace *u, SDL_Rect b, const char *label, int action, uint64_t id,
                          bool primary, bool enabled, bool framed, int icon)
{
    SDL_Color bg = primary ? u->accent : u->surface, fg = primary ? u->accent_text : u->ink;
    if (!enabled) {
        bg = u->selected_bg;
        fg = u->muted;
    }
    if (framed) {
        if (primary && enabled)
            rounded(u, b, 7, bg);
        else {
            rounded(u, b, 7, u->border);
            rounded(u, (SDL_Rect){b.x + 1, b.y + 1, b.w - 2, b.h - 2}, 6, bg);
        }
    } else
        fg = enabled ? u->muted : u->border;
    int icon_space = icon < 0 ? 0 : 22;
    int font = PH_TEXT(12, PH_FONT_MEDIUM), tw = ph_text_width(label, font) + icon_space;
    int padding = SDL_max(4, (b.w - tw) / 2);
    if (icon >= 0) {
        SDL_Color glyph = !enabled ? fg : primary ? u->accent_text : u->accent_line;
        ph_icon_draw(u->renderer, (ph_control_icon)icon,
                     (SDL_Rect){b.x + padding, b.y + (b.h - 15) / 2, 15, 15}, glyph);
    }
    fitted_text(u, label, b.x + padding + icon_space, b.y + (b.h - ph_text_line_height(font)) / 2,
                b.w - padding - icon_space - 4, font, fg);
    if (enabled)
        hit(u, b, action, id, label);
}

static int button_icon(int action)
{
    switch (action) {
    case PH_WORKSPACE_SEND_FILES: return PH_ICON_PAPER_PLANE;
    case PH_WORKSPACE_SETTINGS_OPEN: return PH_ICON_GEAR;
    case PH_WORKSPACE_SETUP: return PH_ICON_SLIDERS;
    case PH_WORKSPACE_ADD_PHONE: return PH_ICON_PLUS;
    case PH_WORKSPACE_REVEAL:
    case PH_WORKSPACE_CAPTURES: return PH_ICON_FOLDER;
    case PH_WORKSPACE_FOLDER: return PH_ICON_PENCIL;
    case PH_WORKSPACE_CAPTURE: return PH_ICON_SHOT;
    case PH_WORKSPACE_RECORD: return PH_ICON_RECORD;
    case PH_WORKSPACE_CLIPBOARD_OPEN: return PH_ICON_CLIPBOARD;
    case PH_WORKSPACE_COPY_DIAGNOSTICS: return PH_ICON_COPY;
    case PH_WORKSPACE_CHECK_AGAIN:
    case PH_WORKSPACE_RETRY_PAIRING:
    case PH_WORKSPACE_RETRY:
    case PH_WORKSPACE_RESTART: return PH_ICON_TRANSFER;
    case PH_WORKSPACE_DEQUEUE:
    case UI_CLIP_REMOVE:
    case UI_FORGET: return PH_ICON_TRASH;
    case PH_WORKSPACE_CANCEL_SEND:
    case PH_WORKSPACE_CANCEL_RECEIVE: return PH_ICON_CLOSE;
    case UI_CLEAR: return PH_ICON_ERASER;
    case UI_RENAME: return PH_ICON_PENCIL;
    case UI_DISCONNECT: return PH_ICON_POWER;
    case UI_SELECT_DEVICE: return PH_ICON_CHECK;
    case UI_SECTION + PH_SETTINGS_DEVICES: return PH_ICON_DEVICES;
    case UI_HISTORY: return PH_ICON_HISTORY;
    default: return -1;
    }
}

static int button_width(const char *label, int action)
{
    return ph_text_width(label, PH_TEXT(12, PH_FONT_MEDIUM)) +
           (button_icon(action) >= 0 ? 22 : 0) + 22;
}

static void button(ph_workspace *u, SDL_Rect b, const char *label, int action, uint64_t id,
                   bool primary, bool enabled)
{
    bool framed = true;
    switch (action) {
    case UI_CLIP_CHECK:
    case UI_CLEAR:
    case UI_CLIP_REMOVE:
    case UI_HISTORY:
    case UI_RENAME:
    case UI_DISCONNECT:
    case UI_FORGET:
    case PH_WORKSPACE_CLIPBOARD_OPEN:
    case PH_WORKSPACE_COPY_DIAGNOSTICS:
    case PH_WORKSPACE_REVEAL:
        framed = primary;
        break;
    }
    int icon = button_icon(action);
    if (icon >= 0 && b.w < button_width(label, action) - 14)
        icon = -1;
    action_button(u, b, label, action, id, primary, enabled, framed, icon);
}

static void icon_button(ph_workspace *u, SDL_Rect box, ph_control_icon icon, const char *label,
                        int action, uint64_t id)
{
    ph_icon_draw(u->renderer, icon,
                 (SDL_Rect){box.x + (box.w - 16) / 2, box.y + (box.h - 16) / 2, 16, 16}, u->accent_line);
    tooltip(u, box, label);
    hit(u, box, action, id, label);
}

static void copy_button(ph_workspace *u, SDL_Rect b, const char *label, int action, bool enabled)
{
    ph_icon_draw(u->renderer, PH_ICON_COPY,
                 (SDL_Rect){b.x + (b.w - 18) / 2, b.y + (b.h - 18) / 2, 18, 18},
                 enabled ? u->accent_line : u->muted);
    tooltip(u, b, label);
    if (enabled)
        hit(u, b, action, 0, label);
}
static void close_button_for(ph_workspace *u, int x, int y, int action, uint64_t id)
{
    SDL_Rect b = {x, y, 28, 28};
    ph_icon_draw(u->renderer, PH_ICON_CLOSE, (SDL_Rect){x + 5, y + 5, 18, 18}, u->accent_line);
    const char *label = action == PH_WORKSPACE_CANCEL_SEND ? "Cancel send"
                        : action == PH_WORKSPACE_CANCEL_RECEIVE ? "Stop receiving"
                        : action == PH_WORKSPACE_DEQUEUE ? "Remove from the queue"
                                                        : "Close";
    tooltip(u, b, label);
    hit(u, b, action, id, label);
}
static void close_button(ph_workspace *u, int x, int y, int action)
{
    close_button_for(u, x, y, action, 0);
}
static void status_dot(ph_workspace *u, int x, int y, bool good)
{
    rounded(u, (SDL_Rect){x, y, 6, 6}, 3, good ? u->positive : u->muted);
}
static void toggle(ph_workspace *u, int x, int y, const char *name, bool on, int action,
                   bool enabled)
{
    SDL_Rect track = {x, y, 36, 21};
    SDL_Color knob = enabled ? u->muted : u->border;
    if (on && enabled) {
        rounded(u, track, 10, u->accent);
        knob = u->accent_text;
    } else {
        rounded(u, track, 10, knob);
        rounded(u, (SDL_Rect){x + 1, y + 1, 34, 19}, 9, u->surface);
    }
    rounded(u, (SDL_Rect){x + (on ? 17 : 2), y + 2, 17, 17}, 9, knob);
    if (enabled) {
        char label[96];
        snprintf(label, sizeof label, "%s (%s)", name, on ? "on" : "off");
        hit(u, (SDL_Rect){x - 8, y - 8, 52, 36}, action, 0, label);
    }
}
static bool system_preference(void)
{
#ifdef _WIN32
    DWORD light = 1, size = sizeof light;
    RegGetValueW(HKEY_CURRENT_USER,
                 L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize",
                 L"AppsUseLightTheme", RRF_RT_REG_DWORD, NULL, &light, &size);
    return light == 0;
#else
    const char *gtk = getenv("GTK_THEME");
    if (gtk && (strstr(gtk, "dark") || strstr(gtk, "Dark")))
        return true;
    FILE *pipe = popen("gsettings get org.gnome.desktop.interface color-scheme 2>/dev/null", "r");
    char value[256] = "";
    if (pipe) {
        if (!fgets(value, sizeof value, pipe))
            value[0] = 0;
        pclose(pipe);
    }
    if (strstr(value, "prefer-dark"))
        return true;
    if (strstr(value, "prefer-light"))
        return false;
    pipe = popen("gsettings get org.cinnamon.desktop.interface gtk-theme 2>/dev/null", "r");
    if (pipe) {
        if (!fgets(value, sizeof value, pipe))
            value[0] = 0;
        pclose(pipe);
    }
    return strstr(value, "Dark") || strstr(value, "dark");
#endif
}
static void *watch_theme(void *data)
{
    ph_workspace *u = data;
    while (!atomic_load(&u->stop)) {
        atomic_store(&u->system_dark, system_preference());
        for (int i = 0; i < 80 && !atomic_load(&u->stop); i++)
            SDL_Delay(25);
    }
    return NULL;
}
bool ph_workspace_dark(ph_workspace *u)
{
    return u && (u->theme == 1 || (u->theme == 2 && atomic_load(&u->system_dark)));
}
static void palette(ph_workspace *u)
{
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
    u->ink = colors->ink;
    u->muted = colors->muted;
    u->surface = colors->surface;
    u->background = colors->background;
    u->border = colors->border;
    u->selected_bg = colors->selected;
    u->positive = colors->positive;
    u->accent = colors->accent;
    u->accent_text = colors->accent_text;
    u->accent_line = colors->accent_line;
    u->text_selection = colors->text_selection;
}
static const char clipboard_save_failure[] =
    "Could not save clipboard settings. Sync is paused until you save or restart.";

static bool save_preferences(ph_workspace *u)
{
    char value[96];
    /* Older versions saved their default On even without a clipboard choice. */
    snprintf(value, sizeof value, "%d %d %d %d %d %d %d clipboard-v1", u->theme, u->tray,
             u->notifications, u->sync, u->to_phone, u->to_pc, u->keep_aspect);
    return ph_config_write_line("desktop-preferences", value);
}
ph_workspace *ph_workspace_create(void)
{
    ph_workspace *u = calloc(1, sizeof *u);
    char value[96], clipboard_version[16] = "";
    int theme = 2, tray = 1, notify = 1, sync = 0, to = 1, from = 1, keep_aspect = 1;
    if (!u)
        return NULL;
    if (ph_config_read_line("desktop-preferences", value, sizeof value))
        if (sscanf(value, "%d %d %d %d %d %d %d %15s", &theme, &tray, &notify, &sync,
                   &to, &from, &keep_aspect, clipboard_version) < 6)
            theme = 2;
    u->theme = theme >= 0 && theme <= 2 ? theme : 2;
    u->tray = tray != 0;
    u->notifications = notify != 0;
    u->sync = !strcmp(clipboard_version, "clipboard-v1") && sync == 1 &&
              (to == 0 || to == 1) && (from == 0 || from == 1);
    u->to_phone = to == 1;
    u->to_pc = from == 1;
    u->keep_aspect = keep_aspect != 0;
    u->launch_at_sign_in = ph_config_launch_at_sign_in();
    u->launch_managed = ph_config_launch_managed();
    atomic_init(&u->stop, false);
    atomic_init(&u->system_dark, false);
    const char *driver = SDL_GetCurrentVideoDriver();
    if (!driver || strcmp(driver, "dummy"))
        u->theme_started = pthread_create(&u->theme_thread, NULL, watch_theme, u) == 0;
    palette(u);
    return u;
}
void ph_workspace_destroy(ph_workspace *u)
{
    if (u) {
        atomic_store(&u->stop, true);
        if (u->theme_started)
            pthread_join(u->theme_thread, NULL);
        clear_previews(u);
        free(u);
    }
}
void ph_workspace_refresh_files(ph_workspace *u)
{
    if (u)
        memset(u->availability, 0, sizeof u->availability);
}
void ph_workspace_set_history(ph_workspace *u, ph_history *h)
{
    if (u) {
        clear_previews(u);
        u->history = h;
        u->revision++;
        u->selected = 0;
        u->clip_selected_n = 0;
        u->clip_search[0] = u->clip_matched_query[0] = 0;
        memset(u->clip_matches, 0, sizeof u->clip_matches);
        u->scroll = 0;
        u->pressed = (ui_hit){0};
        u->focused = (ui_hit){0};
        u->error[0] = 0;
        u->confirm = 0;
        u->confirm_id = 0;
        if (u->action == PH_WORKSPACE_CANCEL_SEND || u->action == PH_WORKSPACE_CANCEL_RECEIVE ||
            u->action == PH_WORKSPACE_DEQUEUE) {
            u->action = PH_WORKSPACE_NONE;
            u->action_id = 0;
        }
        if (u->editing) {
            SDL_StopTextInput();
            u->editing = false;
        }
        ph_workspace_refresh_files(u);
    }
}
static ph_file_availability availability(ph_workspace *u, const ph_file_entry *f)
{
    size_t slot = f->id % 64;
    if (u->availability[slot].id != f->id) {
        u->availability[slot].id = f->id;
        u->availability[slot].value = ph_history_file_availability(f);
    }
    return u->availability[slot].value;
}
bool ph_workspace_tray(const ph_workspace *u)
{
    return u && u->tray;
}
bool ph_workspace_notifications(const ph_workspace *u)
{
    return !u || u->notifications;
}
bool ph_workspace_keep_aspect(const ph_workspace *u)
{
    return !u || u->keep_aspect;
}
bool ph_workspace_clip_send(const ph_workspace *u)
{
    return u && !u->clipboard_preferences_failed && u->sync && u->to_phone;
}
bool ph_workspace_clip_receive(const ph_workspace *u)
{
    return u && !u->clipboard_preferences_failed && u->sync && u->to_pc;
}
int ph_workspace_current_section(const ph_workspace *u)
{
    return u ? u->section : -1;
}
void ph_workspace_open_section(ph_workspace *u, int section)
{
    if (u) {
        u->section = section;
        u->focused = (ui_hit){0};
        u->expanded_guides = 0;
        u->section_menu = false;
        u->scroll = 0;
        if (u->editing)
            SDL_StopTextInput();
        u->editing = false;
        u->cursor = 0;
        u->anchor = 0;
        u->search[0] = 0;
    }
}

void ph_workspace_open_history(ph_workspace *u, bool received)
{
    if (!u)
        return;
    ph_workspace_refresh_files(u);
    u->history_open = true;
    u->selected = 0;
    u->filter = received ? 2 : 0;
    u->date_range = 0;
    u->date_menu = false;
    u->scroll = 0;
    u->search[0] = 0;
}

bool ph_workspace_received_list_visible(const ph_workspace *u)
{
    return u && u->view == PH_WORKSPACE_HISTORY && u->filter != 1 && !u->selected && !u->confirm &&
           !u->date_menu && !u->date_range && !u->editing && !u->scroll && !u->search[0];
}

static void queue(ph_workspace *u, ph_workspace_action action, uint64_t id)
{
    u->action = action;
    u->action_id = id;
}
static void size_text(uint64_t bytes, char out[40])
{
    if (bytes >= 1073741824)
        snprintf(out, 40, "%.1f GB", (double)bytes / 1073741824);
    else if (bytes >= 1048576)
        snprintf(out, 40, "%.1f MB", (double)bytes / 1048576);
    else if (bytes < 1024)
        snprintf(out, 40, "%u B", (unsigned)bytes);
    else
        snprintf(out, 40, "%.0f KB", (double)bytes / 1024);
}
static void timestamp(int64_t stamp, char out[40])
{
    time_t value = (time_t)stamp;
    struct tm t;
#ifdef _WIN32
    localtime_s(&t, &value);
#else
    localtime_r(&value, &t);
#endif
    strftime(out, 40, "%d %b %Y · %H:%M", &t);
}
static const char *find_text(const char *haystack, const char *needle)
{
    if (!needle[0])
        return haystack;
    for (; *haystack; haystack++) {
        size_t n = 0;
        while (needle[n] && haystack[n] &&
               tolower((unsigned char)haystack[n]) == tolower((unsigned char)needle[n]))
            n++;
        if (!needle[n])
            return haystack;
    }
    return NULL;
}

static bool contains(const char *haystack, const char *needle)
{
    return find_text(haystack, needle) != NULL;
}

static char *search_field(ph_workspace *u)
{
    return u->view == PH_WORKSPACE_CLIPBOARD ? u->clip_search : u->search;
}
enum { QR_BUFFER = qrcodegen_BUFFER_LEN_FOR_VERSION(8) };

/* The pairing QR code's side in modules, or 0 while there is nothing to show yet. */
static int qr_encode(const ph_workspace *u, uint8_t code[QR_BUFFER])
{
    uint8_t tmp[QR_BUFFER];
    char uri[240];
    const char *pin = ph_tls_fingerprint();
    if (!u->live.code[0] || !*pin)
        return 0;
    snprintf(uri, sizeof uri, "porthole://%s/%s?pin=%s", u->live.address, u->live.code, pin);
    if (!qrcodegen_encodeText(uri, tmp, code, qrcodegen_Ecc_MEDIUM, 1, 8, qrcodegen_Mask_AUTO,
                              true))
        return 0;
    return qrcodegen_getSize(code);
}

/* The largest QR box up to `space` whose white frame hugs the code: modules land on whole
 * output pixels, so a box that isn't a multiple of them would only add blank margin. */
static int qr_size(ph_workspace *u, int space)
{
    uint8_t code[QR_BUFFER];
    int n = qr_encode(u, code);
    float sx, sy;
    SDL_RenderGetScale(u->renderer, &sx, &sy);
    float s = SDL_min(sx, sy);
    int scale = n && s > 0 ? (int)((space - 5) * s) / (n + 8) : 0;
    if (scale < 1)
        return space;
    /* Four modules of quiet zone each side, the 1-point border, and a point for rounding. */
    return SDL_min(space, (int)ceilf(scale * (n + 8) / s) + 3);
}

static void qr(ph_workspace *u, SDL_Rect box)
{
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
    rounded(u, box, 9, colors->badge_border);
    box = (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2};
    rounded(u, box, 8, (SDL_Color){255, 255, 255, 255});

    uint8_t code[QR_BUFFER];
    if (!qr_encode(u, code))
        return;
    float sx, sy;
    SDL_RenderGetScale(u->renderer, &sx, &sy);
    int left = (int)lroundf(box.x * sx), top = (int)lroundf(box.y * sy);
    int width = (int)lroundf((box.x + box.w) * sx) - left;
    int height = (int)lroundf((box.y + box.h) * sy) - top;
    int n = qrcodegen_getSize(code), scale = SDL_min(width, height) / (n + 8);
    if (scale < 1)
        return;
    int x = left + (width - scale * n) / 2, y = top + (height - scale * n) / 2;
    /* Keep a white margin and a dark foreground regardless of the app theme. */
    color(u->renderer, ph_light_theme.positive);
    SDL_FRect modules[64];
    int count = 0;
    for (int cy = 0; cy < n; cy++)
        for (int cx = 0; cx < n; cx++)
            if (qrcodegen_getModule(code, cx, cy)) {
                modules[count++] = ph_ui_pixel_rect(x + cx * scale, y + cy * scale,
                                                    scale, scale, sx, sy);
                if (count == (int)SDL_arraysize(modules)) {
                    SDL_RenderFillRectsF(u->renderer, modules, count);
                    count = 0;
                }
            }
    if (count)
        SDL_RenderFillRectsF(u->renderer, modules, count);
}
static size_t previous_char(const char *s, size_t at)
{
    if (at)
        do {
            at--;
        } while (at && ((unsigned char)s[at] & 192) == 128);
    return at;
}

static size_t next_char(const char *s, size_t at)
{
    if (s[at])
        do {
            at++;
        } while (((unsigned char)s[at] & 192) == 128);
    return at;
}

static int text_span_width(const char *s, size_t bytes, int font)
{
    char part[256];
    if (bytes >= sizeof part)
        return 0;
    memcpy(part, s, bytes);
    part[bytes] = 0;
    return ph_text_width(part, font);
}

static void entry_box(ph_workspace *u, SDL_Rect box, const char *value, const char *label,
                      int action)
{
    bool search = action == UI_SEARCH;
    if (search) {
        rounded(u, box, 8, u->border);
        rounded(u, (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, 7, u->surface);
        ph_icon_draw(u->renderer, PH_ICON_SEARCH,
                     (SDL_Rect){box.x + 12, box.y + 11, 16, 16}, u->accent_line);
    } else {
        rounded(u, box, 7, u->selected_bg);
    }
    int x = box.x + (search ? 39 : 10);
    int width = box.x + box.w - x - 10;
    int label_y = box.y + (box.h - ph_text_line_height(PH_TEXT(12, PH_FONT_REGULAR))) / 2;
    if (u->editing && action == (u->confirm ? UI_EDIT_DEVICE : UI_SEARCH)) {
        int font = PH_TEXT(12, PH_FONT_REGULAR);
        size_t start = 0, cursor = SDL_min(u->cursor, strlen(value));
        while (start < cursor && text_span_width(value + start, cursor - start, font) > width - 2)
            start = next_char(value, start);
        size_t lo = SDL_max(start, SDL_min(u->cursor, u->anchor));
        size_t hi = SDL_max(u->cursor, u->anchor);
        if (lo < hi) {
            int from = text_span_width(value + start, lo - start, font);
            int to = text_span_width(value + start, hi - start, font);
            rect(u, (SDL_Rect){x + from, box.y + 7, SDL_min(to, width) - from, box.h - 14},
                 u->text_selection);
        }
        fitted_label(u, value + start, x, label_y, width, 12, false, u->ink);
        int at = x + text_span_width(value + start, cursor - start, font);
        rect(u, (SDL_Rect){at, box.y + 7, 1, box.h - 14}, u->ink);
        SDL_SetTextInputRect(&box);
    } else {
        fitted_label(u, value[0] ? value : label, x, label_y, width, 12, false,
                     value[0] ? u->ink : u->muted);
    }
    hit(u, box, action, 0, label);
}

static void search_box(ph_workspace *u, SDL_Rect box)
{
    entry_box(u, box, u->search,
              u->view == PH_WORKSPACE_HISTORY ? "Search files or locations" : "Search", UI_SEARCH);
}

static void file_badge(ph_workspace *u, SDL_Rect box, const char *name)
{
    const char *extension = strrchr(name, '.');
    size_t length = extension ? strlen(++extension) : 0;
    char type[6];
    if (length > 0 && length < sizeof type) {
        for (size_t i = 0; i < length; i++) {
            if (!SDL_isalnum((unsigned char)extension[i])) {
                length = 0;
                break;
            }
            type[i] = (char)SDL_toupper((unsigned char)extension[i]);
        }
    } else
        length = 0;
    type[length] = 0;
    rounded(u, box, 5, u->border);
    rounded(u, (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, 4, u->surface);
    if (!length) {
        ph_icon_draw(u->renderer, PH_ICON_FILE,
                     (SDL_Rect){box.x + 7, box.y + 10, 20, 20}, u->accent_line);
        return;
    }
    SDL_Color fill = !strcmp(type, "PDF") ? (SDL_Color){153, 52, 48, 255}
                                         : u->selected_bg;
    SDL_Color ink = !strcmp(type, "PDF") ? (SDL_Color){255, 255, 255, 255}
                                        : u->ink;
    int points = 9;
    while (points > 6 && ph_text_width(type, PH_TEXT(points, PH_FONT_SEMIBOLD)) > box.w - 8)
        points--;
    int font = PH_TEXT(points, PH_FONT_SEMIBOLD);
    int width = ph_text_width(type, font);
    rounded(u, (SDL_Rect){box.x + 3, box.y + box.h - 18, box.w - 6, 13}, 2, fill);
    ph_text_draw(u->renderer, type, box.x + (box.w - width) / 2, box.y + box.h - 17,
                 box.w - 4, font, ink);
}

static time_t history_cutoff(const ph_workspace *u)
{
    if (!u->date_range)
        return 0;
    time_t now = time(NULL);
    struct tm *local = localtime(&now);
    if (!local)
        return 0;
    struct tm day = *local;
    day.tm_hour = day.tm_min = day.tm_sec = 0;
    day.tm_isdst = -1;
    if (u->date_range == 2)
        day.tm_mday -= 6;
    return mktime(&day);
}

static bool file_matches(const ph_workspace *u, const ph_file_entry *f, time_t cutoff)
{
    return f->time >= cutoff && (u->filter != 1 || !f->incoming) &&
           (u->filter != 2 || f->incoming) &&
           (contains(f->name, u->search) || contains(f->path, u->search));
}

static int history_row_count(const ph_workspace *u, int limit, time_t cutoff)
{
    int count = 0;
    for (size_t i = 0; i < ph_history_file_count(u->history) && count < limit; i++)
        if (file_matches(u, ph_history_file(u->history, i), cutoff))
            count++;
    return count;
}

static void history_empty(ph_workspace *u, SDL_Rect rows, ph_control_icon icon,
                          const char *heading, const char *hint)
{
    if (rows.h < 66)
        return;
    int x = rows.x + 12, y = rows.y;
    ph_icon_badge(u->renderer, icon, (SDL_Rect){x, y + 17, 38, 38}, 9, ph_workspace_dark(u));
    fitted_label(u, heading, x + 52, y + 15, rows.w - 76, 13, true, u->ink);
    text(u, hint, x + 52, y + 37, rows.w - 76, 11, false, u->muted);
}

static SDL_Rect history_header(ph_workspace *u, const char *title, const char *subtitle,
                               bool panel)
{
    SDL_Rect b = u->rect;
    int pad = panel ? 12 : b.w < 600 ? 20 : 32;
    b.x += pad;
    b.w -= 2 * pad;
    close_button(u, b.x + b.w - 28, b.y + (panel ? 9 : 24), PH_WORKSPACE_CLOSE);
    text(u, title, b.x, b.y + (panel ? 12 : 28), b.w - 40, panel ? 18 : 27, true, u->ink);
    if (panel)
        fitted_label(u, subtitle, b.x, b.y + 40, b.w, 12, false, u->muted);
    else
        text(u, subtitle, b.x, b.y + 68, b.w, 12, false, u->muted);
    return b;
}

/* A file's own picture: the thumbnail File Explorer shows (a photo, a
 * video's frame, a page), made in the background and kept as a texture. */
typedef struct file_picture {
    SDL_Texture *texture;
    int width, height, media_width, media_height;
    ph_thumb_kind kind;
    double duration;
} file_picture;

static file_picture picture_of(ph_workspace *u, const ph_file_entry *f, int side)
{
    file_picture p = {.kind = ph_thumbs_kind_of(f->name)};
    if (!f->path[0] || availability(u, f) != PH_FILE_PRESENT)
        return p;
    size_t slot = 0;
    for (size_t i = 0; i < SDL_arraysize(u->thumbs); i++) {
        if (u->thumbs[i].side == side && !strcmp(u->thumbs[i].path, f->path)) {
            u->thumbs[i].used = ++u->thumb_clock;
            return (file_picture){u->thumbs[i].texture, u->thumbs[i].width, u->thumbs[i].height,
                                  u->thumbs[i].media_width, u->thumbs[i].media_height,
                                  u->thumbs[i].kind, u->thumbs[i].duration};
        }
        if (u->thumbs[i].used < u->thumbs[slot].used)
            slot = i;
    }
    ph_thumb made;
    if (!ph_thumbs_take(f->path, side, &made))
        return p;
    if (u->thumbs[slot].texture)
        SDL_DestroyTexture(u->thumbs[slot].texture);
    memset(&u->thumbs[slot], 0, sizeof u->thumbs[slot]);
    SDL_Texture *texture = NULL;
    if (made.rgba && made.width > 0 && made.height > 0) {
        texture = SDL_CreateTexture(u->renderer, SDL_PIXELFORMAT_RGBA32, SDL_TEXTUREACCESS_STATIC,
                                    made.width, made.height);
        if (texture) {
            SDL_UpdateTexture(texture, NULL, made.rgba, made.width * 4);
            SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
        }
    }
    free(made.rgba);
    snprintf(u->thumbs[slot].path, sizeof u->thumbs[slot].path, "%s", f->path);
    u->thumbs[slot].side = side;
    u->thumbs[slot].texture = texture;
    u->thumbs[slot].width = texture ? made.width : 0;
    u->thumbs[slot].height = texture ? made.height : 0;
    u->thumbs[slot].media_width = made.media_width;
    u->thumbs[slot].media_height = made.media_height;
    u->thumbs[slot].kind = made.kind;
    u->thumbs[slot].duration = made.duration;
    u->thumbs[slot].used = ++u->thumb_clock;
    return (file_picture){texture, u->thumbs[slot].width, u->thumbs[slot].height, made.media_width,
                          made.media_height, made.kind, made.duration};
}

/* Fills box (cropped, for a row) or fits inside it (the preview). */
static bool draw_picture(ph_workspace *u, SDL_Rect box, const file_picture *p, bool fill)
{
    if (!p->texture || p->width <= 0 || p->height <= 0 || box.w <= 0 || box.h <= 0)
        return false;
    SDL_Rect src = {0, 0, p->width, p->height}, dst = box;
    bool wider = (int64_t)p->width * box.h > (int64_t)p->height * box.w;
    if (fill && wider) {
        src.w = SDL_max(1, p->height * box.w / box.h);
        src.x = (p->width - src.w) / 2;
    } else if (fill) {
        src.h = SDL_max(1, p->width * box.h / box.w);
        src.y = (p->height - src.h) / 2;
    } else if (wider) {
        dst.h = SDL_max(1, p->height * box.w / p->width);
        dst.y += (box.h - dst.h) / 2;
    } else {
        dst.w = SDL_max(1, p->width * box.h / p->height);
        dst.x += (box.w - dst.w) / 2;
    }
    SDL_RenderCopy(u->renderer, p->texture, &src, &dst);
    return true;
}

/* 4:12, or 2:18:40 past an hour. */
static void clock_text(double seconds, char out[24])
{
    long total = (long)(seconds + 0.5);
    if (total >= 3600)
        snprintf(out, 24, "%ld:%02ld:%02ld", total / 3600, total / 60 % 60, total % 60);
    else
        snprintf(out, 24, "%ld:%02ld", total / 60, total % 60);
}

static void duration_badge(ph_workspace *u, SDL_Rect box, double seconds, int size)
{
    char label[24];
    clock_text(seconds, label);
    int font = PH_TEXT(size, PH_FONT_SEMIBOLD);
    int width = ph_text_width(label, font) + 8, height = size + 7;
    SDL_Rect pill = {box.x + box.w - width - 3, box.y + box.h - height - 3, width, height};
    rounded(u, pill, 4, (SDL_Color){24, 26, 30, 235});
    ph_text_draw(u->renderer, label, pill.x + 4, pill.y + 2, width, font, (SDL_Color){255, 255, 255, 255});
}

/* A row's picture; the type badge only when Windows has no thumbnail. */
static void file_thumb(ph_workspace *u, SDL_Rect box, const ph_file_entry *f)
{
    file_picture p = picture_of(u, f, 96);
    if (!p.texture) {
        file_badge(u, (SDL_Rect){box.x + (box.w - 34) / 2, box.y + (box.h - 40) / 2, 34, 40}, f->name);
        return;
    }
    rounded(u, box, 6, u->border);
    draw_picture(u, (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, &p, true);
    if (p.kind == PH_THUMB_VIDEO && p.duration > 0)
        duration_badge(u, box, p.duration, 8);
}

/* Video · 1920 × 1080 · 4 min 12 s, and the like. */
static void kind_text(const file_picture *p, const char *name, char *out, size_t capacity)
{
    static const char *const kinds[] = {"File", "Image", "Video", "Audio"};
    char length[48] = "";
    if (p->duration > 0) {
        long total = (long)(p->duration + 0.5);
        if (total >= 3600)
            snprintf(length, sizeof length, " · %ld h %ld min", total / 3600, total / 60 % 60);
        else if (total >= 60)
            snprintf(length, sizeof length, " · %ld min %ld s", total / 60, total % 60);
        else
            snprintf(length, sizeof length, " · %ld s", total);
    }
    if (p->kind == PH_THUMB_OTHER) {
        const char *dot = strrchr(name, '.');
        char type[12] = "";
        for (size_t i = 0; dot && dot[i + 1] && i + 1 < sizeof type; i++)
            type[i] = (char)SDL_toupper((unsigned char)dot[i + 1]), type[i + 1] = 0;
        snprintf(out, capacity, type[0] ? "%s file" : "File", type);
    } else if (p->media_width > 0 && p->media_height > 0)
        snprintf(out, capacity, "%s · %d × %d%s", kinds[p->kind], p->media_width, p->media_height,
                 p->kind == PH_THUMB_AUDIO ? "" : length);
    else
        snprintf(out, capacity, "%s%s", kinds[p->kind], length);
}

static const int clear_history_width = 108;

static void draw_file_rows(ph_workspace *u, SDL_Rect b, bool full)
{
    bool compact_filters = full && b.w < 310;
    const char *filters[] = {compact_filters ? "All" : "All transfers", "Sent", "Received"};
    int x = b.x, y = b.y;
    bool recent = u->view == PH_WORKSPACE_HOME;
    if (recent) {
        const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
        static const int widths[] = {33, 41, 65};
        const char *labels[] = {"All", "Sent", "Received"};
        fitted_label(u, "File transfers", x, y + 6, b.w - 160, 16, true, u->ink);
        int fx = x + b.w - 153;
        rounded(u, (SDL_Rect){fx, y, 153, 32}, 7, u->surface);
        fx += 3;
        for (int i = 0; i < 3; i++) {
            SDL_Rect tab = {fx, y + 3, widths[i], 26};
            bool selected = u->filter == i;
            if (selected)
                rounded(u, tab, 4, colors->badge);
            int font = PH_TEXT(12, selected ? PH_FONT_MEDIUM : PH_FONT_REGULAR);
            int label_width = ph_text_width(labels[i], font);
            fitted_text(u, labels[i], tab.x + (tab.w - label_width) / 2, y + 8,
                        tab.w, font, selected ? u->accent_line : u->muted);
            hit(u, tab, UI_FILTER + i, 0, labels[i]);
            fx += widths[i] + 3;
        }
    } else {
        int tabs = SDL_min(full ? b.w - clear_history_width - 8 : b.w, 270);
        for (int i = 0; i < 3; i++) {
            int share = compact_filters ? (i == 2 ? 40 : 30) : (i ? 28 : 44);
            int width = tabs * share / 100;
            fitted_label(u, filters[i], x, y + 8, width - 4, b.w < 310 ? 10 : 12, u->filter == i,
                         u->filter == i ? u->ink : u->muted);
            hit(u, (SDL_Rect){x, y, width, 34}, UI_FILTER + i, 0, filters[i]);
            if (u->filter == i)
                rect(u, (SDL_Rect){x, y + 32, width - 5, 2}, u->accent_line);
            x += width;
        }
    }
    if (full) {
        button(u, (SDL_Rect){b.x + b.w - clear_history_width, y, clear_history_width, 30},
               "Clear history", UI_CLEAR, 0, false,
               ph_history_file_count(u->history) > 0);
    }
    line(u, b.x, y + 34, b.w);
    y += 44;
    SDL_Rect clip = {b.x, y, b.w, SDL_max(0, b.h - 44)};
    SDL_Rect parent;
    if (SDL_RenderIsClipEnabled(u->renderer)) {
        SDL_RenderGetClipRect(u->renderer, &parent);
        if (!SDL_HasIntersection(&clip, &parent))
            return;
        SDL_IntersectRect(&clip, &parent, &clip);
    }
    SDL_RenderSetClipRect(u->renderer, &clip);
    int cy = y - u->scroll;
    bool any = false;
    time_t cutoff = full ? history_cutoff(u) : 0;
    for (size_t i = 0; i < ph_history_file_count(u->history); i++) {
        const ph_file_entry *f = ph_history_file(u->history, i);
        if (!file_matches(u, f, cutoff))
            continue;
        any = true;
        if (cy + 66 > y && cy < y + clip.h) {
            SDL_Rect row = {b.x, cy, b.w, 66};
            if (u->selected == f->id)
                rounded(u, row, 6, u->selected_bg);
            char when[40], size[40], sub[200];
            timestamp(f->time, when);
            size_text(f->bytes, size);
            const char *who = f->device[0] ? f->device : phone_name(u);
            snprintf(sub, sizeof sub, "%s · %s %.128s", size, f->incoming ? "From" : "To", who);
            int right = ph_text_width(when, PH_TEXT(10, PH_FONT_MONO)) + 18;
            file_thumb(u, (SDL_Rect){b.x + 2, cy + 11, 44, 44}, f);
            bool queued = !f->incoming && f->state == PH_TRANSFER_QUEUED;
            bool cancellable = queued || (f->state == PH_TRANSFER_ACTIVE &&
                               f->id == (f->incoming ? u->live.receiving_id : u->live.sending_id));
            fitted_label(u, f->name, b.x + 58, cy + 12, b.w - right - 66 - (cancellable ? 34 : 0), 13, true,
                         u->ink);
            ph_icon_draw(u->renderer, f->incoming ? PH_ICON_RECEIVE : PH_ICON_SEND,
                         (SDL_Rect){b.x + 58, cy + 35, 13, 13}, u->accent_line);
            fitted_label(u, sub, b.x + 76, cy + 35, b.w - right - 84, 10, false, u->muted);
            const char *state = f->state == PH_TRANSFER_COMPLETE
                                    ? (f->incoming ? "Received" : "Sent")
                                : f->state == PH_TRANSFER_CHANGED  ? "Source changed"
                                : f->state == PH_TRANSFER_FAILED   ? "Failed"
                                : f->state == PH_TRANSFER_CANCELED ? "Canceled"
                                : f->state == PH_TRANSFER_PAUSED   ? "Paused"
                                : f->state == PH_TRANSFER_ACTIVE   ? "Transferring"
                                                                   : "Queued";
            ph_file_availability state_on_disk = availability(u, f);
            const char *detail = state_on_disk == PH_FILE_MISSING ? "File not found"
                                 : state_on_disk == PH_FILE_LOCATION_UNAVAILABLE
                                     ? "Location unavailable" : when;
            int edge = b.x + b.w - 10;
            int state_width = ph_text_width(state, PH_TEXT(11, PH_FONT_REGULAR));
            int detail_font = PH_TEXT(10, detail == when ? PH_FONT_MONO : PH_FONT_REGULAR);
            int detail_width = ph_text_width(detail, detail_font);
            fitted_label(u, state, edge - SDL_min(state_width, right - 10), cy + 12,
                         right - 10, 11, false,
                         f->state == PH_TRANSFER_COMPLETE ? u->positive : u->muted);
            fitted_text(u, detail, edge - SDL_min(detail_width, right - 10), cy + 35,
                        right - 10, detail_font, u->muted);
            hit(u, row, UI_SELECT, f->id, f->name);
            /* The file going to the iPhone now can be stopped from its row,
             * however it started (sent, retried, or continued by itself). */
            if (cancellable)
                close_button_for(u, edge - SDL_min(state_width, right - 10) - 34, cy + 6,
                                 queued ? PH_WORKSPACE_DEQUEUE
                                 : f->incoming ? PH_WORKSPACE_CANCEL_RECEIVE : PH_WORKSPACE_CANCEL_SEND,
                                 f->id);
            line(u, b.x + 12, cy + 65, b.w - 24);
        }
        cy += 66;
    }
    SDL_RenderSetClipRect(u->renderer, NULL);
    if (!any) {
        bool filtered = u->search[0] || (full && u->date_range);
        const char *heading = filtered ? "No matching transfers"
                              : u->filter == 2 ? "No received transfers"
                              : u->filter == 1 ? "No sent transfers" : "No file transfers yet";
        const char *hint = filtered ? "Try a different search or date range."
                           : u->filter == 2 ? "Files received from your iPhone appear here."
                           : u->filter == 1 ? "Files sent to your iPhone appear here."
                           : "Sent and received files appear here.";
        ph_control_icon icon = filtered ? PH_ICON_SEARCH
                               : u->filter == 2 ? PH_ICON_RECEIVE
                               : u->filter == 1 ? PH_ICON_SEND : PH_ICON_FILE;
        history_empty(u, clip, icon, heading, hint);
    }
    u->scroll_limit = SDL_max(cy + u->scroll - y - clip.h, 0);
}
static const ph_file_entry *selected_file(ph_workspace *u)
{
    for (size_t i = 0; i < ph_history_file_count(u->history); i++) {
        const ph_file_entry *f = ph_history_file(u->history, i);
        if (f->id == u->selected)
            return f;
    }
    return NULL;
}
static void draw_file_detail(ph_workspace *u, SDL_Rect b)
{
    const ph_file_entry *f = selected_file(u);
    if (!f)
        return;
    b.h = SDL_min(b.h, 660);
    card(u, b);
    int x = b.x + 18, width = b.w - 36;
    close_button(u, b.x + b.w - 38, b.y + 10, UI_CANCEL);

    ph_file_availability state = availability(u, f);
    bool can_locate = state == PH_FILE_MISSING || state == PH_FILE_LOCATION_UNAVAILABLE;
    bool queued = !f->incoming && f->state == PH_TRANSFER_QUEUED;
    bool ongoing = queued || (f->state == PH_TRANSFER_ACTIVE &&
                   f->id == (f->incoming ? u->live.receiving_id : u->live.sending_id));
    bool retry = !f->incoming && state == PH_FILE_PRESENT &&
                 (f->state == PH_TRANSFER_CHANGED || f->state == PH_TRANSFER_FAILED ||
                  f->state == PH_TRANSFER_PAUSED || f->state == PH_TRANSFER_CANCELED);

    enum { BUTTON_HEIGHT = 34, BUTTON_GAP = 8 };
    bool two_columns = width >= 280;
    int rows = (can_locate || two_columns ? 1 : 2) + (two_columns || (!ongoing && !retry) ? 1 : 2);
    int actions_top = b.y + b.h - 16 - rows * (BUTTON_HEIGHT + BUTTON_GAP) + BUTTON_GAP;
    SDL_Rect body = {x, b.y + 43, width, SDL_max(0, actions_top - b.y - 55)};
    u->detail_scroll_box = body;
    SDL_RenderSetClipRect(u->renderer, &body);

    file_picture p = picture_of(u, f, 480);
    int y = body.y - u->detail_scroll;
    if (p.texture && p.width > 0 && p.height > 0) {
        int max_height = SDL_clamp(body.h - 136, 100, 252);
        int frame_w = width;
        int frame_h = SDL_max(1, width * p.height / p.width);
        if (frame_h > max_height) {
            frame_w = SDL_min(width, SDL_max(1, max_height * p.width / p.height));
            frame_h = max_height;
        }
        SDL_Rect picture = {x + (width - frame_w) / 2, y, frame_w, frame_h};
        draw_picture(u, picture, &p, false);
        if (p.kind == PH_THUMB_VIDEO && p.duration > 0)
            duration_badge(u, picture, p.duration, 10);
        y += frame_h + 12;
    } else {
        file_badge(u, (SDL_Rect){x + (width - 46) / 2, y + 3, 46, 56}, f->name);
        y += 70;
    }

    SDL_Rect heading = {x, y, width, 42}, clip = {0};
    SDL_IntersectRect(&heading, &body, &clip);
    SDL_RenderSetClipRect(u->renderer, &clip);
    int title_end = text(u, f->name, x, y, width, 15, true, u->ink);
    SDL_RenderSetClipRect(u->renderer, &body);
    y = SDL_min(title_end, y + heading.h) + 4;
    char who[200];
    const char *phone = f->device[0] ? f->device : phone_name(u);
    if (queued)
        snprintf(who, sizeof who, u->live.connected ? "Queued for %.150s" : "Waiting for %.150s · Open Porthole", phone);
    else
        snprintf(who, sizeof who, "%s %.150s", f->incoming ? "Received from" : "Sent to", phone);
    y = text(u, who, x, y, width, 12, false,
             f->state == PH_TRANSFER_COMPLETE ? u->positive : u->muted) + 12;

    char kind[120], size[40], date[40];
    kind_text(&p, f->name, kind, sizeof kind);
    size_text(f->bytes, size);
    timestamp(f->time, date);
    const char *labels[] = {"Kind", "Size", "When", "On this PC"};
    const char *values[] = {kind, size, date, f->path[0] ? f->path : "Location not recorded"};
    for (size_t i = 0; i < SDL_arraysize(labels); i++) {
        text(u, labels[i], x, y, 78, 11, false, u->muted);
        y = SDL_max(y + 16, text(u, values[i], x + 86, y, width - 86, 11, false, u->ink)) + 5;
    }
    if (f->incoming && f->state == PH_TRANSFER_PAUSED)
        y = text(u, "Retry from your iPhone to resume this transfer.", x, y + 5, width, 12, false,
                 u->muted);
    if (can_locate) {
        y = text(u, state == PH_FILE_MISSING ? "File not found" : "Location unavailable", x, y + 6,
                 width, 13, true, u->ink) + 5;
        y = text(u, state == PH_FILE_MISSING ? "The file may have been moved, renamed, or deleted."
                                             : "Reconnect the drive or locate the file.",
                 x, y, width, 12, false, u->muted);
    }
    u->detail_scroll_limit = SDL_max(0, y + u->detail_scroll - body.y - body.h);
    u->detail_scroll = SDL_min(u->detail_scroll, u->detail_scroll_limit);
    SDL_RenderSetClipRect(u->renderer, NULL);
    if (u->detail_scroll_limit > 0 && body.h > 0) {
        int handle = SDL_max(16, body.h * body.h / (u->detail_scroll_limit + body.h));
        int offset = SDL_min(u->detail_scroll, u->detail_scroll_limit) * (body.h - handle) /
                     u->detail_scroll_limit;
        rounded(u, (SDL_Rect){x + width + 6, body.y + offset, 3, handle}, 1, u->border);
    }

    int first = two_columns ? (width - BUTTON_GAP) / 2 : width;
    int second = two_columns ? width - BUTTON_GAP - first : width;
    y = actions_top;
    if (can_locate) {
        action_button(u, (SDL_Rect){x, y, width, BUTTON_HEIGHT}, "Locate file…", PH_WORKSPACE_LOCATE,
                      f->id, false, true, false, PH_ICON_FOLDER);
    } else {
        action_button(u, (SDL_Rect){x, y, first, BUTTON_HEIGHT}, "Open", PH_WORKSPACE_OPEN_FILE,
                      f->id, false, state == PH_FILE_PRESENT, false, PH_ICON_FILE);
        if (!two_columns)
            y += BUTTON_HEIGHT + BUTTON_GAP;
        action_button(u, (SDL_Rect){two_columns ? x + first + BUTTON_GAP : x, y, second, BUTTON_HEIGHT},
                      "Show in folder", PH_WORKSPACE_REVEAL, f->id, false, state == PH_FILE_PRESENT,
                      false, PH_ICON_FOLDER);
    }
    y += BUTTON_HEIGHT + BUTTON_GAP;
    if (ongoing || retry) {
        const char *label = ongoing ? (f->incoming ? "Stop receiving" : "Cancel transfer")
                            : f->state == PH_TRANSFER_CHANGED ? "Restart transfer"
                            : f->state == PH_TRANSFER_CANCELED ? "Send again" : "Retry transfer";
        int action = queued ? PH_WORKSPACE_DEQUEUE
                     : ongoing ? (f->incoming ? PH_WORKSPACE_CANCEL_RECEIVE : PH_WORKSPACE_CANCEL_SEND)
                     : f->state == PH_TRANSFER_CHANGED ? PH_WORKSPACE_RESTART : PH_WORKSPACE_RETRY;
        action_button(u, (SDL_Rect){x, y, first, BUTTON_HEIGHT}, label, action, f->id, false,
                      ongoing || u->live.connected, false, button_icon(action));
        if (!two_columns)
            y += BUTTON_HEIGHT + BUTTON_GAP;
    }
    bool beside = two_columns && (ongoing || retry);
    button(u, (SDL_Rect){beside ? x + first + BUTTON_GAP : x, y, beside ? second : width, BUTTON_HEIGHT},
           "Remove from history", UI_CLIP_REMOVE, f->id, false, true);
}
static void history_page(ph_workspace *u)
{
    const char *dates[] = {"All time", "Today", "Last 7 days"};
    const char *subtitle = u->rect.w < 460 ? "Transfers for this iPhone."
        : "All recorded transfers for this iPhone, including previous days.";
    SDL_Rect b = history_header(u, "File history", subtitle, false);
    search_box(u, (SDL_Rect){b.x, b.y + 104, b.w - 130, 36});
    SDL_Rect date = {b.x + b.w - 118, b.y + 104, 118, 36};
    button(u, date, dates[u->date_range], UI_DATE, 0, false, true);
    ph_icon_draw(u->renderer, PH_ICON_DOWN,
                 (SDL_Rect){date.x + date.w - 22, date.y + 11, 14, 14}, u->accent_line);
    int detail = u->selected && u->rect.w >= 740 ? SDL_clamp(b.w * 38 / 100, 290, 400) : 0;
    int remaining = b.h - 184;
    int matches = history_row_count(u, SDL_max(1, remaining / 66), history_cutoff(u));
    int list_height = SDL_min(remaining, matches ? 64 + matches * 66 : 157);
    SDL_Rect list = {b.x, b.y + 160, b.w - detail - (detail ? 20 : 0), list_height};
    if (!u->selected || detail) {
        card(u, list);
        SDL_Rect rows = {list.x + 14, list.y + 10, list.w - 28, list.h - 20};
        draw_file_rows(u, rows, true);
    }
    if (detail)
        draw_file_detail(u, (SDL_Rect){list.x + list.w + 20, list.y, detail, remaining});
    else if (u->selected)
        draw_file_detail(u, (SDL_Rect){b.x, b.y + 160, b.w, remaining});
    if (u->date_menu) {
        SDL_Rect menu = {date.x, date.y + date.h + 5, date.w, 110};
        card(u, menu);
        for (size_t i = 0; i < SDL_arraysize(dates); i++) {
            SDL_Rect option = {menu.x + 5, menu.y + 5 + (int)i * 33, menu.w - 10, 32};
            if ((int)i == u->date_range)
                rounded(u, option, 6, u->selected_bg);
            text(u, dates[i], option.x + 10, option.y + 8, option.w - 20, 12, false, u->ink);
            hit(u, option, UI_DATE, i + 1, dates[i]);
        }
    }
}
static bool clip_checked(const ph_workspace *u, uint64_t id)
{
    for (size_t i = 0; i < u->clip_selected_n; i++)
        if (u->clip_selected[i] == id)
            return true;
    return false;
}

static const char *clipboard_match(ph_workspace *u, size_t index, const ph_clip_entry *item)
{
    if (!u->clip_search[0])
        return "";
    if (item->kind != 'T')
        return NULL;
    if (index >= SDL_arraysize(u->clip_matches))
        return find_text((const char *)item->data, u->clip_search);
    if (u->clip_matches[index].id != item->id) {
        u->clip_matches[index].id = item->id;
        u->clip_matches[index].match = find_text((const char *)item->data, u->clip_search);
    }
    return u->clip_matches[index].match;
}

static void refresh_clipboard_search(ph_workspace *u)
{
    if (strcmp(u->clip_search, u->clip_matched_query)) {
        memcpy(u->clip_matched_query, u->clip_search, sizeof u->clip_search);
        memset(u->clip_matches, 0, sizeof u->clip_matches);
        u->clip_selected_n = 0;
        u->scroll = 0;
    }
}

static bool clipboard_ready(const ph_workspace *u)
{
    return (ph_workspace_clip_send(u) || ph_workspace_clip_receive(u)) &&
           u->live.connected && u->live.clipboard_available;
}

static const char *clipboard_status(const ph_workspace *u, bool short_label)
{
    if (u->clipboard_preferences_failed)
        return short_label ? "Paused" : clipboard_save_failure;
    if (!u->sync || (!u->to_pc && !u->to_phone))
        return short_label ? "Off" : "Clipboard sync is off";
    if (!u->live.connected)
        return short_label ? "Disconnected" : "Reconnect your iPhone to sync";
    if (!u->live.clipboard_available)
        return short_label ? "Unavailable" : "Enable clipboard sync on your iPhone";
    if (!u->to_pc)
        return "PC to iPhone";
    if (!u->to_phone)
        return "iPhone to PC";
    return short_label ? "Enabled" : "Clipboard sync is on";
}

static void image_preview(const ph_clip_entry *item, char *label, size_t capacity)
{
    char bytes[40];
    size_text(item->size, bytes);
    uint32_t width, height;
    if (ph_clipboard_png_size(item->data, item->size, &width, &height)) {
        snprintf(label, capacity, "Image · %u × %u · %s", (unsigned)width, (unsigned)height, bytes);
    } else {
        snprintf(label, capacity, "Image · %s", bytes);
    }
}

static void draw_clipboard_thumbnail(ph_workspace *u, const ph_clip_entry *item, SDL_Rect box)
{
    size_t slot = item->id % SDL_arraysize(u->previews);
    if (u->previews[slot].id != item->id) {
        if (u->previews[slot].texture)
            SDL_DestroyTexture(u->previews[slot].texture);
        u->previews[slot].id = item->id;
        u->previews[slot].texture = ph_clipboard_thumbnail(u->renderer, item->data, item->size);
        if (u->previews[slot].texture)
            SDL_QueryTexture(u->previews[slot].texture, NULL, NULL,
                             &u->previews[slot].width, &u->previews[slot].height);
    }
    file_picture preview = {.texture = u->previews[slot].texture,
                            .width = u->previews[slot].width, .height = u->previews[slot].height};
    rounded(u, box, 6, u->border);
    if (!draw_picture(u, (SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2}, &preview, true)) {
        rounded(u, box, 6, u->selected_bg);
        ph_icon_draw(u->renderer, PH_ICON_FILE,
                     (SDL_Rect){box.x + (box.w - 21) / 2, box.y + (box.h - 21) / 2, 21, 21},
                     u->accent_line);
    }
}

static void clipboard_row(ph_workspace *u, SDL_Rect row, const ph_clip_entry *item,
                          const char *match, bool stacked, bool send)
{
    enum { ICON_W = 32, GAP = 5 };
    int send_width = SDL_clamp(row.w - 2 * (ICON_W + GAP) - 10, 60, 130);
    bool checked = clip_checked(u, item->id);
    if (checked)
        rounded(u, row, 6, u->selected_bg);

    SDL_Rect check = {row.x + 3, row.y + 24, 16, 16};
    rounded(u, check, 4, checked ? u->accent : u->muted);
    if (checked)
        ph_icon_draw(u->renderer, PH_ICON_CHECK, check, u->accent_text);
    else
        rounded(u, (SDL_Rect){check.x + 1, check.y + 1, 14, 14}, 3, u->surface);

    SDL_Rect tile = {row.x + 28, row.y + 10, 44, 44};
    if (item->kind == 'P') {
        draw_clipboard_thumbnail(u, item, tile);
    } else {
        rounded(u, tile, 7, u->selected_bg);
        ph_icon_draw(u->renderer, PH_ICON_CLIPBOARD,
                     (SDL_Rect){tile.x + 12, tile.y + 12, 20, 20}, u->accent_line);
    }
    int right = row.x + row.w - 4;
    int actions = right - 2 * (ICON_W + GAP) - send_width;
    int label_x = tile.x + tile.w + 12;
    int label_right = stacked ? right : actions - 12;
    int label_width = label_right - label_x;
    char preview[200], when[40], details[180];
    if (item->kind == 'T') {
        const char *start = (const char *)item->data;
        if (u->clip_search[0] && match - start >= 30)
            snprintf(preview, sizeof preview, "…%.184s", match);
        else
            snprintf(preview, sizeof preview, "%.190s", start);
    } else {
        image_preview(item, preview, sizeof preview);
    }
    timestamp(item->time, when);
    snprintf(details, sizeof details, "From %s · %s", item->incoming ? phone_name(u) : pc_name(u), when);
    fitted_label(u, preview, label_x, row.y + 13, label_width, 13, true, u->ink);
    fitted_label(u, details, label_x, row.y + 35, label_width, 11, false, u->muted);
    hit(u, (SDL_Rect){row.x, row.y, label_right - row.x, 58}, UI_CLIP_CHECK, item->id,
        checked ? "Deselect clipboard item" : "Select clipboard item");
    if (item->kind == 'P') {
        tooltip(u, tile, "Open the photo, or drag it to a folder or app");
        hit(u, tile, UI_CLIP_PHOTO, item->id, "Open the photo, or drag it to a folder or app");
    }

    int y = row.y + (stacked ? 57 : 18);
    icon_button(u, (SDL_Rect){actions, y, ICON_W, 28}, PH_ICON_COPY, "Copy",
                PH_WORKSPACE_CLIP_COPY, item->id);
    SDL_Rect send_box = {actions + ICON_W + GAP, y, send_width, 28};
    if (send_width < 119)
        tooltip(u, send_box, "Send to iPhone");
    action_button(u, send_box, send_width < 119 ? "Send" : "Send to iPhone",
                  PH_WORKSPACE_CLIP_SEND, item->id, false, send, false, PH_ICON_PAPER_PLANE);
    icon_button(u, (SDL_Rect){right - ICON_W, y, ICON_W, 28}, PH_ICON_TRASH, "Delete",
                UI_CLIP_REMOVE, item->id);
}

static void clipboard_page(ph_workspace *u)
{
    char subtitle[150];
    snprintf(subtitle, sizeof subtitle, "Up to 100 recent items stored on %s.", pc_name(u));
    bool panel = u->live.mirroring && !u->live.modal;
    SDL_Rect b = history_header(u, "Clipboard history", subtitle, panel);
    bool ready = clipboard_ready(u);
    bool compact = b.w < 480 || b.h < 460;
    int status_y = b.y + (panel ? 67 : compact ? 94 : 112);
    status_dot(u, b.x, status_y + 6, ready);
    fitted_label(u, clipboard_status(u, false), b.x + 13, status_y, b.w - 13, 12, false,
                 ready ? u->positive : u->muted);
    entry_box(u, (SDL_Rect){b.x, status_y + 25, b.w, 36}, u->clip_search,
              "Search clipboard history", UI_SEARCH);

    size_t total = ph_history_clip_count(u->history);
    refresh_clipboard_search(u);
    size_t matches = 0;
    for (size_t i = 0; i < total; i++)
        if (clipboard_match(u, i, ph_history_clip(u->history, i)))
            matches++;
    size_t kept = 0;
    for (size_t i = 0; i < u->clip_selected_n; i++)
        for (size_t j = 0; j < total; j++)
            if (ph_history_clip(u->history, j)->id == u->clip_selected[i]) {
                u->clip_selected[kept++] = u->clip_selected[i];
                break;
            }
    u->clip_selected_n = kept;

    bool stacked = b.w < 550;
    bool split_toolbar = matches && b.w < 492;
    int toolbar_height = split_toolbar ? 78 : 44;
    int offset = status_y + 72 - b.y;
    int available = SDL_max(0, b.h - offset - 18);
    int row_height = stacked ? 94 : 66;
    int content = matches ? (int)matches * row_height : 93;
    SDL_Rect list = {b.x, b.y + offset, b.w, SDL_min(available, 20 + toolbar_height + content)};
    if (list.h <= toolbar_height + 10)
        return;
    card(u, list);
    SDL_Rect rows = {list.x + 14, list.y + 10, list.w - 28, list.h - 20};
    int y = rows.y, right = rows.x + rows.w;
    char count[48];
    if (kept)
        snprintf(count, sizeof count, "%zu of %zu selected", kept, matches);
    else
        snprintf(count, sizeof count, "%zu %s", matches,
                 u->clip_search[0] ? (matches == 1 ? "match" : "matches")
                                   : (matches == 1 ? "item" : "items"));
    int select_width = rows.w < 212 ? 79 : 87;
    int count_width = ph_text_width(count, PH_TEXT(12, PH_FONT_MEDIUM));
    text(u, count, rows.x, y + 8, count_width + 2, 12, true, u->ink);
    button(u, (SDL_Rect){right - clear_history_width, y, clear_history_width, 30},
           "Clear history", UI_CLEAR, 0, false, total > 0);
    if (matches) {
        int select_x = split_toolbar ? rows.x : rows.x + count_width + 17;
        int select_y = split_toolbar ? y + 34 : y;
        button(u, (SDL_Rect){select_x, select_y, select_width, 30},
               kept == matches ? "Deselect all" : "Select all", UI_CLIP_CHECK, 0, false, true);
        if (kept) {
            int delete_width = rows.w < 212 ? 112 : 123;
            int delete_x = right - delete_width - (split_toolbar ? 0 : clear_history_width + 8);
            action_button(u, (SDL_Rect){delete_x, select_y, delete_width, 30},
                          "Delete selected", UI_CLIP_DELETE, 0, false, true, false, PH_ICON_TRASH);
        }
    }
    line(u, rows.x, y + toolbar_height - 10, rows.w);
    rows.y += toolbar_height;
    rows.h -= toolbar_height;
    if (!matches) {
        history_empty(u, rows, PH_ICON_CLIPBOARD,
                      u->clip_search[0] ? "No matching text" : "No clipboard items",
                      u->clip_search[0] ? "Try a different search." : "Copied text and images appear here.");
        return;
    }

    SDL_RenderSetClipRect(u->renderer, &rows);
    int row_y = rows.y - u->scroll;
    for (size_t i = 0; i < total; i++) {
        const ph_clip_entry *item = ph_history_clip(u->history, i);
        const char *match = clipboard_match(u, i, item);
        if (!match)
            continue;
        if (row_y + row_height <= rows.y) {
            row_y += row_height;
            continue;
        }
        if (row_y >= rows.y + rows.h)
            break;
        SDL_Rect row = {rows.x, row_y, rows.w, row_height};
        row_y += row_height;
        clipboard_row(u, row, item, match, stacked, ready && u->to_phone);
        if (i + 1 < total)
            line(u, row.x + 12, row.y + row.h - 1, row.w - 24);
    }
    SDL_RenderSetClipRect(u->renderer, NULL);
    u->scroll_limit = SDL_max(content - rows.h, 0);
}
static int incoming_progress(ph_workspace *u, int x, int y, int width)
{
    if (!u->live.incoming_file[0])
        return y;
    char done[40], total[40], label[128];
    size_text(u->live.incoming_bytes, done);
    size_text(u->live.incoming_size, total);
    ph_icon_draw(u->renderer, PH_ICON_RECEIVE, (SDL_Rect){x, y + 4, 21, 21}, u->positive);
    fitted_label(u, u->live.incoming_file, x + 32, y, width - 68, 13, true, u->ink);
    if (u->live.receiving_id)
        close_button_for(u, x + width - 28, y - 4, PH_WORKSPACE_CANCEL_RECEIVE, u->live.receiving_id);
    snprintf(label, sizeof label, "Receiving · %s of %s", done, total);
    text(u, label, x + 32, y + 21, width - 32, 11, false, u->muted);
    rounded(u, (SDL_Rect){x, y + 43, width, 4}, 2, u->border);
    int filled = u->live.incoming_size
                     ? (int)(width * ((double)u->live.incoming_bytes / u->live.incoming_size))
                     : 0;
    if (filled > 0)
        rounded(u, (SDL_Rect){x, y + 43, SDL_min(width, filled), 4}, 2, u->positive);
    return y + 54;
}

static int transfer_progress(ph_workspace *u, int x, int y, int width)
{
    if (u->live.active_file[0]) {
        char progress[16];
        int percent = SDL_clamp(u->live.percent, 0, 100);
        snprintf(progress, sizeof progress, "%d%%", percent);
        fitted_label(u, u->live.active_file, x, y, width - 82, 12, true, u->ink);
        if (u->live.percent >= 0)
            text(u, progress, x + width - 76, y, 40, 11, false, u->muted);
        if (u->live.sending_id)
            close_button_for(u, x + width - 28, y - 7, PH_WORKSPACE_CANCEL_SEND, u->live.sending_id);
        rounded(u, (SDL_Rect){x, y + 23, width, 4}, 2, u->border);
        if (percent)
            rounded(u, (SDL_Rect){x, y + 23, width * percent / 100, 4}, 2, u->ink);
        y += 38;
    }
    if (u->live.incoming_file[0])
        return incoming_progress(u, x, y, width);
    if (u->live.receiving_total > 0) {
        char label[160];
        snprintf(label, sizeof label, "Receiving from %.64s · %d of %d saved",
                 u->live.phone[0] ? u->live.phone : "iPhone", u->live.receiving_done, u->live.receiving_total);
        fitted_label(u, label, x, y, width, 12, true, u->ink);
        y += 28;
    }
    return y;
}

static const char *history_button_label(const ph_workspace *u, char label[32])
{
    if (!u->live.unread_files)
        return "File history";
    snprintf(label, 32, "History (%u new)", u->live.unread_files);
    return label;
}

static int files_panel(ph_workspace *u, bool show_history)
{
    SDL_Rect b = u->rect;
    int inset = b.h < 220 ? 4 : 12;
    int x = b.x + 12, y = b.y + inset, width = b.w - 24;
    if (u->view == PH_WORKSPACE_FILES) {
        close_button(u, b.x + b.w - 39, y + 1, PH_WORKSPACE_CLOSE);
        width -= 32;
    } else {
        text(u, "File transfers", x, y, width, 18, true, u->ink);
        y += 34;
    }
    int cell = (width - 12) / 3;
    char history_name[32];
    button(u, (SDL_Rect){x, y, cell, 30}, "Send files", PH_WORKSPACE_SEND_FILES, 0,
           true, u->live.connected || u->live.paired);
    button(u, (SDL_Rect){x + cell + 6, y, cell, 30}, history_button_label(u, history_name),
           UI_HISTORY, 0, false, true);
    button(u, (SDL_Rect){x + 2 * (cell + 6), y, cell, 30}, "Open folder", PH_WORKSPACE_REVEAL, 0,
           false, true);
    y += 44;
    width = b.w - 24;
    if (u->view == PH_WORKSPACE_HOME && !u->live.connected)
        y = text(u, "Files will send when you open Porthole on your iPhone.",
                 x, y, width, 12, false, u->muted) + 12;
    y = transfer_progress(u, x, y, width);
    if (show_history && b.y + b.h > y + 90)
        draw_file_rows(u, (SDL_Rect){x, y, width, b.y + b.h - y - 12}, false);
    return y + 12;
}

enum { HOME_SETTINGS_WIDTH = 89, HOME_SAVED_IPHONES_WIDTH = 128 };

static int home_settings_width(bool saved)
{
    return HOME_SETTINGS_WIDTH + (saved ? HOME_SAVED_IPHONES_WIDTH : 0);
}

static void home_settings_links(ph_workspace *u, int right, int y, int height, bool saved)
{
    int settings_x = right - HOME_SETTINGS_WIDTH;
    if (saved)
        action_button(u, (SDL_Rect){settings_x - HOME_SAVED_IPHONES_WIDTH, y,
                                    HOME_SAVED_IPHONES_WIDTH, height}, "Saved iPhones",
                      PH_WORKSPACE_SAVED_IPHONES, 0, false, true, false, PH_ICON_DEVICES);
    action_button(u, (SDL_Rect){settings_x, y, HOME_SETTINGS_WIDTH, height}, "Settings",
                  PH_WORKSPACE_SETTINGS_OPEN, 0, false, true, false, PH_ICON_GEAR);
}

static int pairing_actions(ph_workspace *u, int x, int y, int width, bool saved)
{
    int small = width < 350 ? 74 : 104;
    int guide = SDL_min(150, width - small - HOME_SETTINGS_WIDTH - 12);
    bool split = guide + small + home_settings_width(saved) + 12 > width;
    button(u, (SDL_Rect){x, y, guide, 34}, "Set up controls", PH_WORKSPACE_SETUP, 0, false, true);
    button(u, (SDL_Rect){x + guide + 6, y, small, 34}, "Devices",
           UI_SECTION + PH_SETTINGS_DEVICES, 0, false, true);
    y += split ? 38 : 0;
    home_settings_links(u, x + width, y, 34, saved);
    return y + 51;
}

static void connection_status(ph_workspace *u, SDL_Rect box, bool spacious)
{
    const char *names[] = {"Wi-Fi connection", "Screen sharing", "Mouse and keyboard",
                           "Clipboard sync"};
    const char *details[] = {"Available on your local network", "Start a broadcast from the iPhone app",
                             "Inactive until screen sharing or Bluetooth setup",
                             "Available after your iPhone connects"};
    const char *states[] = {"Ready", u->live.share_checked && !u->live.share_available
                                        ? "Unavailable" : "Waiting",
                            "Inactive", "Waiting"};
    const ph_control_icon icons[] = {
        PH_ICON_CONNECTION_WIFI, PH_ICON_MONITOR, PH_ICON_MOUSE, PH_ICON_CLIPBOARD
    };
    int x = box.x + 17, y = box.y + (spacious ? 27 : 34);
    text(u, "CONNECTION STATUS", box.x, box.y, box.w, 10, true, u->muted);
    const int heights[] = {spacious ? 75 : 62, spacious ? 75 : 62,
                           spacious ? 100 : 87, spacious ? 75 : 62};
    card(u, (SDL_Rect){box.x, y, box.w, box.y + box.h - y});
    for (int i = 0; i < 4; i++) {
        if (i)
            line(u, box.x + 1, y, box.w - 2);
        int dy = spacious ? 5 : 0;
        ph_icon_badge(u->renderer, icons[i], (SDL_Rect){x, y + 14 + dy, 32, 32}, 8, ph_workspace_dark(u));
        text(u, names[i], x + 44, y + 12 + dy, box.w - 145, 13, true, u->ink);
        int sw = ph_text_width(states[i], PH_TEXT(11, PH_FONT_REGULAR));
        int right = box.x + box.w - 16;
        status_dot(u, right - sw - 11, y + 18 + dy, i == 0);
        text(u, states[i], right - sw, y + 13 + dy, sw + 2, 11, false,
             i == 0 ? u->positive : u->muted);
        text(u, details[i], x + 44, y + 34 + dy, box.w - 76, 12, false, u->muted);
        if (i == 2)
            action_button(u, (SDL_Rect){x + 39, y + 56 + dy, 108, 26}, "Set up controls",
                          PH_WORKSPACE_SETUP, 0, false, true, false, -1);
        y += heights[i];
    }
}

static int sharing_hint(ph_workspace *u, int x, int y, int width)
{
    ph_icon_badge(u->renderer, PH_ICON_INFO, (SDL_Rect){x, y, 20, 20}, 5, ph_workspace_dark(u));
    const char *parts[] = {"Screen sharing: ", "select ", "Share screen ",
                           "on your iPhone, then ", "Start Broadcast", "."};
    int fonts[] = {PH_TEXT(12, PH_FONT_MEDIUM), PH_TEXT(12, PH_FONT_REGULAR)};
    int total = 0;
    for (size_t i = 0; i < SDL_arraysize(parts); i++)
        total += ph_text_width(parts[i], fonts[i % 2]);
    if (total + 27 <= width) {
        int left = x + 25;
        for (size_t i = 0; i < SDL_arraysize(parts); i++) {
            int advance = ph_text_width(parts[i], fonts[i % 2]);
            ph_text_draw(u->renderer, parts[i], left, y, advance + 2, fonts[i % 2],
                         i % 2 ? u->muted : u->ink);
            left += advance;
        }
        y += ph_text_line_height(fonts[0]);
    } else
        y = text(u, "Screen sharing: select Share screen on your iPhone, then Start Broadcast.",
                 x + 25, y, width - 25, 12, false, u->muted);
    return text(u, "File transfers and clipboard sync are available without screen sharing.",
                x + 25, y, width - 25, 12, false, u->muted);
}

static void pairing_field(ph_workspace *u, SDL_Rect box, const char *label, const char *value,
                          int action)
{
    bool code = action == PH_WORKSPACE_COPY_CODE;
    int font = PH_TEXT(code ? 18 : 13, PH_FONT_MONO_MEDIUM);
    char formatted[12];
    if (code && strlen(value) == 8) {
        snprintf(formatted, sizeof formatted, "%.4s %.4s", value, value + 4);
        value = formatted;
    }
    bool available = code ? u->live.code[0] != 0 : u->live.address[0] != 0;
    text(u, label, box.x + 12, box.y + 16, 78, 12, false, u->muted);
    int width = SDL_min(ph_text_width(value, font) + 1, box.w - 123);
    fitted_text(u, value, box.x + box.w - 44 - width,
                box.y + (box.h - ph_text_line_height(font)) / 2, width, font, u->ink);
    copy_button(u, (SDL_Rect){box.x + box.w - 36, box.y + 10, 28, 30},
                code ? "Copy connection code" : "Copy address", action, available);
}

/* Scanning carries the address, code and certificate fingerprint inside the QR code. Typing
 * needs all three, so they live together in the Connect manually dialog. */
static void manual_pairing_link(ph_workspace *u, int x, int y, int space, int height)
{
    const char *label = "Connect manually";
    int width = SDL_min(space, ph_text_width(label, PH_TEXT(12, PH_FONT_MEDIUM)) + 12);
    action_button(u, (SDL_Rect){x, y, width, height}, label, UI_MANUAL_PAIRING, 0, false,
                  u->live.code[0] != 0, false, -1);
}

static const char manual_pairing_steps[] =
    "In the Porthole iPhone app, tap Connect manually, then enter these details.";

static int manual_pairing_height(int width)
{
    return 58 + ph_text_height(manual_pairing_steps, width - 44, PH_TEXT(13, PH_FONT_REGULAR)) +
           14 + 100 + 18 + ph_text_line_height(PH_TEXT(11, PH_FONT_REGULAR)) + 6 +
           4 * ph_text_line_height(PH_TEXT(13, PH_FONT_MONO_MEDIUM)) + 24;
}

static void manual_pairing(ph_workspace *u, SDL_Rect box)
{
    int x = box.x + 22, width = box.w - 44;
    text(u, "Connect manually", x, box.y + 22, box.w - 70, 19, true, u->ink);
    int y = text(u, manual_pairing_steps, x, box.y + 58, width, 13, false, u->muted) + 14;
    rounded(u, (SDL_Rect){x, y, width, 100}, 8, u->border);
    rounded(u, (SDL_Rect){x + 1, y + 1, width - 2, 98}, 7, u->surface);
    line(u, x + 1, y + 50, width - 2);
    pairing_field(u, (SDL_Rect){x, y, width, 50}, "Address",
                  u->live.address[0] ? u->live.address : "Starting…", PH_WORKSPACE_COPY_ADDRESS);
    pairing_field(u, (SDL_Rect){x, y + 50, width, 50}, "Code", u->live.code,
                  PH_WORKSPACE_COPY_CODE);
    y = text(u, "Certificate fingerprint (SHA-256)", x, y + 118, width - 48, 11, false,
             u->muted) + 6;
    const char *pin = ph_tls_fingerprint();
    if (strlen(pin) != 64)
        return;
    /* Groups of four are easier to compare and type; the iPhone ignores the spaces. */
    int font = PH_TEXT(13, PH_FONT_MONO_MEDIUM), top = y;
    for (int row = 0; row < 4; row++) {
        const char *p = pin + 16 * row;
        char groups[24];
        snprintf(groups, sizeof groups, "%.4s %.4s %.4s %.4s", p, p + 4, p + 8, p + 12);
        ph_text_draw(u->renderer, groups, x, y, width - 48, font, u->ink);
        y += ph_text_line_height(font);
    }
    copy_button(u, (SDL_Rect){x + width - 36, top + (y - top - 30) / 2, 28, 30},
                "Copy certificate fingerprint", UI_COPY_CODE, true);
}

static int saved_phone_count(const ph_workspace *u)
{
    int count = 0;
    for (int i = 0; i < u->sessions.count; i++)
        count += u->sessions.devices[i].companion;
    return count;
}

static void pairing_saved_phones(ph_workspace *u, int count)
{
    SDL_Rect b = u->rect;
    int pad = b.w < 450 ? 16 : 32;
    int width = SDL_min(b.w - 2 * pad, 840);
    int x = b.x + (b.w - width) / 2;
    close_button(u, x + width - 28, b.y + pad, UI_PAIRED_HOME);
    int y = text(u, "Saved iPhones", x, b.y + pad, width - 36, 26, true, u->ink) + 10;
    int footer = b.y + b.h - pad - 34;
    int row_height = b.h < 400 ? 44 : 52;
    int per_page = SDL_max(1, (footer - y - 4) / row_height);
    bool paged = count > per_page;
    if (paged)
        per_page = SDL_max(1, (footer - y - 38) / row_height);
    int pages = (count + per_page - 1) / per_page;
    int page = SDL_clamp(u->pairing_device_page, 0, pages - 1);
    u->pairing_device_page = page;
    int first = page * per_page;
    int visible = SDL_min(count - first, per_page);
    card(u, (SDL_Rect){x, y, width, visible * row_height + 2});
    int row = y + 1;
    int phone_index = 0;
    bool dark = ph_workspace_dark(u);
    for (int i = 0; i < u->sessions.count; i++) {
        const ph_session_device *device = &u->sessions.devices[i];
        if (!device->companion)
            continue;
        if (phone_index++ < first)
            continue;
        if (phone_index > first + visible)
            break;
        if (row > y + 1)
            line(u, x + 1, row, width - 2);
        const char *name = device->name[0] ? device->name : "iPhone";
        bool online = device->connected || device->screen_sharing;
        const char *status = device->connected ? "Connected"
                            : device->screen_sharing ? "Screen sharing" : "Disconnected";
        int middle = row + row_height / 2;
        int action_x = x + width - 96;
        ph_icon_badge(u->renderer, PH_ICON_PHONE, (SDL_Rect){x + 12, middle - 15, 30, 30}, 8, dark);
        fitted_label(u, name, x + 52, middle - 17, action_x - x - 60, 13, true, u->ink);
        status_dot(u, x + 52, middle + 7, online);
        fitted_label(u, status, x + 63, middle + 1, action_x - x - 70, 11, false,
                     online ? u->positive : u->muted);
        const char *action = online ? "Select" : "Connect";
        fitted_label(u, action, action_x + 6, middle - 9, 62, 12, true, u->accent_line);
        ph_icon_draw(u->renderer, PH_ICON_CHEVRON,
                     (SDL_Rect){x + width - 22, middle - 6, 12, 12}, u->accent_line);
        SDL_Rect box = {x + 1, row, width - 2, row_height};
        char label[160];
        snprintf(label, sizeof label, "%s %s, %s", action, name, status);
        hit(u, box, UI_SELECT_DEVICE, i + 1, label);
        row += row_height;
    }
    if (paged) {
        char label[32]; /* room for two full ints, so -Wformat-truncation stays quiet */
        snprintf(label, sizeof label, "%d of %d", page + 1, pages);
        int pager = row + 4;
        if (page > 0)
            button(u, (SDL_Rect){x, pager, 80, 27}, "Previous",
                   UI_PAIRING_DEVICE_PAGE, page - 1, false, true);
        if (page + 1 < pages)
            button(u, (SDL_Rect){x + width - 80, pager, 80, 27}, "Next",
                   UI_PAIRING_DEVICE_PAGE, page + 1, false, true);
        int label_width = ph_text_width(label, PH_TEXT(11, PH_FONT_REGULAR));
        fitted_label(u, label, x + (width - label_width) / 2, pager + 6, label_width + 2,
                     11, false, u->muted);
    }
    action_button(u, (SDL_Rect){x, footer, 135, 34}, "Pair iPhone", PH_WORKSPACE_ADD_PHONE,
                  0, false, true, false, PH_ICON_PLUS);
    home_settings_links(u, x + width, footer, 34, false);
}

/* What to do on the iPhone, beside the QR code it points at. */
static const char *const scan_step_text[] = {"Open Porthole on your iPhone.", "Tap Scan QR code.",
                                             "Scan this code to connect."};
enum { SCAN_STEP_INDENT = 34, SCAN_STEP_GAP = 12 };

static int scan_steps_height(int width)
{
    int font = PH_TEXT(13, PH_FONT_REGULAR), height = 0;
    for (size_t i = 0; i < SDL_arraysize(scan_step_text); i++)
        height += SDL_max(22, ph_text_height(scan_step_text[i], width - SCAN_STEP_INDENT, font)) +
                  (i ? SCAN_STEP_GAP : 0);
    return height;
}

static void scan_steps(ph_workspace *u, int x, int y, int width)
{
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
    int font = PH_TEXT(13, PH_FONT_REGULAR), number_font = PH_TEXT(11, PH_FONT_SEMIBOLD);
    int line_height = ph_text_line_height(font);
    for (size_t i = 0; i < SDL_arraysize(scan_step_text); i++) {
        SDL_Rect dot = {x, y + (line_height - 22) / 2, 22, 22};
        rounded(u, dot, 11, colors->badge_border);
        rounded(u, (SDL_Rect){dot.x + 1, dot.y + 1, 20, 20}, 10, colors->badge);
        char number[2] = {(char)('1' + i), 0};
        ph_text_draw(u->renderer, number, dot.x + (22 - ph_text_width(number, number_font)) / 2,
                     dot.y + (22 - ph_text_line_height(number_font)) / 2, 20, number_font,
                     u->accent_line);
        int end = ph_text_draw(u->renderer, scan_step_text[i], x + SCAN_STEP_INDENT, y,
                               width - SCAN_STEP_INDENT, font, u->ink);
        y = SDL_max(end, y + 22) + SCAN_STEP_GAP;
    }
}

static void wide_pairing(ph_workspace *u, int x, int y, int width, bool spacious, bool saved)
{
    int gap = 24, pair_width = (width - gap) * 57 / 100, pad = spacious ? 26 : 22;
    SDL_Rect pair = {x, y, pair_width, spacious ? 352 : 307},
             status = {x + pair_width + gap, y, width - pair_width - gap, pair.h};
    card(u, pair);
    /* Scanning is the whole pairing step, so the QR code gets the room and the steps sit
     * beside it. The address and code are only for typing, which also needs the fingerprint:
     * they live in Connect manually. */
    int q = qr_size(u, SDL_clamp(pair_width - 300, 150, pair.h - 2 * pad));
    int dx = x + pad + q + 24;
    int dw = pair.x + pair.w - pad - dx;
    int new_code = spacious ? 86 : 100, row = spacious ? 39 : 34;
    int steps_height = scan_steps_height(dw);
    int column = SDL_max(q, 54 + 18 + steps_height + 18 + row);
    int top = y + (pair.h - column) / 2;
    qr(u, (SDL_Rect){x + pad, top + (column - q) / 2, q, q});
    text(u, "COMPUTER NAME", dx, top + 4, dw, 11, true, u->muted);
    fitted_label(u, pc_name(u), dx, top + 22, dw, 23, true, u->ink);
    int buttons = top + column - row;
    scan_steps(u, dx, top + 54 + (buttons - top - 54 - steps_height) / 2, dw);
    button(u, (SDL_Rect){dx, buttons, new_code, row},
           "New code", PH_WORKSPACE_NEW_CODE, 0, false,
           u->live.code[0] != 0);
    manual_pairing_link(u, dx + new_code + 8, buttons, dw - new_code - 8, row);
    connection_status(u, status, spacious);
    int end = sharing_hint(u, x, y + pair.h + 24, width);
    int footer = SDL_max(end + 14, u->rect.y + u->rect.h - 41 - u->scroll);
    if (spacious)
        line(u, u->rect.x, footer - 4, u->rect.w);
    home_settings_links(u, x + width, footer, 34, saved);
    u->scroll_limit = SDL_max(0, end + 56 + u->scroll - u->rect.y - u->rect.h);
}

static void paired_features(ph_workspace *u, SDL_Rect box)
{
    const char *names[] = {"Screen sharing", "Mouse and keyboard", "Clipboard sync"};
    const char *states[] = {u->live.mirroring ? "Active"
                              : !u->live.connected ? "Disconnected"
                              : u->live.share_checked && !u->live.share_available ? "Unavailable"
                                                                                 : "Off",
                            u->live.controls && !u->live.paused ? "Active" : "Inactive",
                            clipboard_status(u, true)};
    const bool active[] = {u->live.mirroring, u->live.controls && !u->live.paused,
                           clipboard_ready(u)};
    const ph_control_icon icons[] = {PH_ICON_MONITOR, PH_ICON_MOUSE, PH_ICON_CLIPBOARD};
    bool stacked = box.w < 518;
    bool dark = ph_workspace_dark(u);
    line(u, box.x, box.y, box.w);
    for (int i = 0; i < 3; i++) {
        SDL_Rect row = stacked ? (SDL_Rect){box.x, box.y + i * box.h / 3, box.w, box.h / 3}
                               : (SDL_Rect){box.x + i * box.w / 3, box.y,
                                            (i + 1) * box.w / 3 - i * box.w / 3, box.h};
        int right = row.x + row.w - (stacked ? 12 : 15);
        const char *label = names[i];
        int state_width = ph_text_width(states[i], PH_TEXT(11, PH_FONT_REGULAR));
        bool compact = stacked || row.w < 190;
        int badge = compact ? 24 : 30;
        int left = row.x + (compact ? 10 : 14);
        int label_x = left + badge + (compact ? 6 : 9);
        int title_y = row.y + (stacked ? (row.h - 18) / 2 : 10);
        if (i) {
            if (stacked)
                line(u, row.x + 1, row.y, row.w - 2);
            else
                rect(u, (SDL_Rect){row.x, row.y + 1, 1, row.h - 2}, u->border);
        }
        ph_icon_badge(u->renderer, icons[i],
                      (SDL_Rect){left, row.y + (row.h - badge) / 2, badge, badge}, 7, dark);
        int state_x = stacked ? right - 17 - state_width : label_x + 9;
        int label_right = stacked ? state_x - 16 : right - 12;
        fitted_label(u, label, label_x, title_y, label_right - label_x, 12, true, u->ink);
        int state_y = stacked ? title_y + 1 : row.y + 31;
        status_dot(u, state_x - 9, state_y + 5, active[i]);
        fitted_label(u, states[i], state_x, state_y, right - state_x - 12, 11, false,
                     active[i] ? u->positive : u->muted);
        ph_icon_draw(u->renderer, PH_ICON_CHEVRON,
                     (SDL_Rect){right - 8, row.y + (row.h - 11) / 2, 11, 11}, u->accent_line);
        hit(u, row,
            i == 2 ? PH_WORKSPACE_CLIPBOARD_OPEN : UI_SECTION + (i == 0 ? 1 : 2), 0, names[i]);
    }
}

static void device_header(ph_workspace *u, SDL_Rect box, int face_h, int features_h)
{
    bool compact = box.w < 520;
    bool online = u->live.connected;
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
    card(u, box);
    SDL_Rect face = {box.x + 1, box.y + 1, box.w - 2, face_h};
    rounded(u, (SDL_Rect){face.x, face.y, face.w, face.h + 9}, 11, colors->raised);
    rect(u, (SDL_Rect){face.x, face.y + face.h, face.w, 9}, u->surface);

    int art_size = compact ? 68 : SDL_min(100, face_h - 24);
    int art_x = face.x + (compact ? 13 : 24);
    int art_y = compact ? face.y + 7 : face.y + (face.h - art_size) / 2;
    rounded(u, (SDL_Rect){art_x, art_y, art_size, art_size}, art_size / 2, colors->badge_border);
    rounded(u, (SDL_Rect){art_x + 1, art_y + 1, art_size - 2, art_size - 2}, art_size / 2 - 1,
            colors->badge);
    int phone_w = compact ? 34 : art_size / 2, phone_h = art_size - (compact ? 9 : 16);
    SDL_Rect phone = {art_x + (art_size - phone_w) / 2, art_y + (art_size - phone_h) / 2, phone_w, phone_h};
    rounded(u, phone, 10, u->accent_line);
    rounded(u, (SDL_Rect){phone.x + 2, phone.y + 2, phone.w - 4, phone.h - 4}, 8, u->background);
    int center = phone.x + phone.w / 2;
    rounded(u, (SDL_Rect){center - 5, phone.y + 6, 10, 3}, 2, u->muted);
    rounded(u, (SDL_Rect){center - 7, phone.y + phone.h - 7, 14, 2}, 1, u->muted);
    ph_icon_draw(u->renderer, online ? PH_ICON_CONNECTION_WIFI : PH_ICON_PHONE,
                 (SDL_Rect){center - 9, phone.y + (phone.h - 18) / 2, 18, 18},
                 u->accent_line);

    int x = art_x + art_size + (compact ? 13 : 24);
    int y = compact ? face.y + 11 : face.y + (face.h - 62) / 2;
    int right = face.x + face.w - 15;
    SDL_Rect send = {compact ? face.x + 13 : right - 118,
                     compact ? face.y + face.h - 39 : face.y + (face.h - 44) / 2,
                     118, 34};
    int width = (compact ? right : send.x - 14) - x;
    fitted_text(u, phone_name(u), x, y, width, PH_TEXT(compact ? 27 : 36, PH_FONT_SEMIBOLD), u->ink);
    int status_y = y + (compact ? 37 : 46);
    const char *status = online ? "Connected via Wi-Fi"
        : u->live.waiting_for_phone ? "Waiting for iPhone" : "Disconnected";
    status_dot(u, x, status_y + 6, online);
    fitted_label(u, status, x + 12, status_y, width - 12, 12, false, online ? u->positive : u->muted);
    action_button(u, send, "Send files", PH_WORKSPACE_SEND_FILES, 0, true, true, true, PH_ICON_PAPER_PLANE);
    int hint_x = compact ? send.x + send.w + 9 : send.x;
    int hint_y = compact ? send.y + 10 : send.y + send.h + 5;
    fitted_label(u, online ? "Or drop files here" : "Queues for iPhone",
                 hint_x, hint_y, right - hint_x, 11, false, u->muted);
    paired_features(u, (SDL_Rect){face.x, face.y + face.h, face.w, features_h});
}

static void paired_home(ph_workspace *u, bool saved)
{
    SDL_Rect b = u->rect;
    int pad = b.w < 540 ? 13 : b.h < 540 ? 18 : 26;
    int width = SDL_min(b.w - 2 * pad, 1200);
    int x = b.x + (b.w - width) / 2;
    bool compact = width < 520;
    char history_name[32], open_folder[160] = "Open folder";
    const char *folder = u->live.folder[0] ? u->live.folder : "Downloads";
    if (!compact && strcmp(folder, "Folder unavailable"))
        snprintf(open_folder, sizeof open_folder, "Open %s", folder);
    const char *history_label = history_button_label(u, history_name);
    int history_w = button_width(history_label, UI_HISTORY);
    int folder_w = SDL_min(button_width(open_folder, PH_WORKSPACE_REVEAL), 176);
    bool split = history_w + folder_w + home_settings_width(saved) + 4 > width;
    int extra_footer = split ? 32 : 0;
    int face_h = compact ? 115 : b.h < 510 ? 114 : 148;
    int features_h = compact ? 93 : 58;
    int minimum = pad + face_h + features_h + 15 + 44 + 69 + 36 + pad + extra_footer;
    if (!u->live.connected)
        minimum += 34;
    if (u->live.active_file[0])
        minimum += 38;
    if (u->live.incoming_file[0])
        minimum += 62;
    else if (u->live.receiving_total)
        minimum += 30;
    bool page_scroll = b.h < minimum;
    int offset = page_scroll ? u->scroll : 0;
    int y = b.y + pad - offset;
    int tools = b.y + b.h - pad - 31 - extra_footer;
    int content_end = tools + SDL_max(0, minimum - b.h) - offset;
    SDL_Rect clip = {b.x, b.y, b.w, SDL_max(0, tools - b.y - 2)};
    SDL_RenderSetClipRect(u->renderer, &clip);
    device_header(u, (SDL_Rect){x, y, width, face_h + features_h + 2}, face_h, features_h);
    y += face_h + features_h + 16;
    if (!u->live.connected) {
        char hint[160];
        snprintf(hint, sizeof hint, "Open Porthole on your iPhone and select %.95s to reconnect.", pc_name(u));
        y = text(u, hint, x, y, width, 12, false, u->muted) + 9;
    }
    y = transfer_progress(u, x, y, width);
    if (content_end > y + 46) {
        if (page_scroll)
            u->scroll = 0;
        draw_file_rows(u, (SDL_Rect){x, y, width, content_end - y - 4}, false);
        if (page_scroll)
            u->scroll = offset;
    }
    SDL_RenderSetClipRect(u->renderer, &b);

    action_button(u, (SDL_Rect){x, tools, history_w, 30}, history_label,
                  UI_HISTORY, 0, false, true, false, PH_ICON_HISTORY);
    action_button(u, (SDL_Rect){x + history_w + 1, tools, folder_w, 30}, open_folder,
                  PH_WORKSPACE_REVEAL, 0, false, true, false, PH_ICON_FOLDER);
    home_settings_links(u, x + width, tools + extra_footer, 30, saved);
    if (page_scroll)
        u->scroll_limit = minimum - b.h;
}

static const char *pairing_recovery(const ph_workspace *u)
{
    switch (u->live.pairing_status) {
    case PH_ORIGIN_START_IDENTITY:
        return "Couldn’t open the connection credentials. Check that the app data "
               "folder is accessible, then try again.";
    case PH_ORIGIN_START_LISTENER:
        return "The pairing port is in use or blocked. Quit any other copy of Porthole, "
               "including in the system tray, then try again.";
    case PH_ORIGIN_START_FAILED:
        return "Couldn’t start pairing. Try again.";
    default:
        return "Connect this PC to the same local network as your iPhone using Wi-Fi or Ethernet, "
               "then try again.";
    }
}

static void home(ph_workspace *u)
{
    int saved = saved_phone_count(u);
    if (saved && u->saved_iphones_open) {
        pairing_saved_phones(u, saved);
        return;
    }
    if (u->live.paired) {
        paired_home(u, saved > 0);
        return;
    }
    SDL_Rect b = u->rect;
    int pad = b.w < 400 ? 16 : b.w < 600 ? 20 : 44;
    int x = b.x + pad, width = b.w - 2 * pad, y = b.y + 30;
    if (!u->live.paired && !u->live.address[0] && u->live.share_checked) {
        y -= u->scroll;
        y = text(u, "Connect your iPhone", x, y, width, 30, true, u->ink) + 18;
        int paragraph = SDL_min(width - 32, 525);
        const char *recovery = pairing_recovery(u);
        int height = 115 + ph_text_height(recovery, paragraph, PH_TEXT(13, PH_FONT_REGULAR));
        card(u, (SDL_Rect){x, y, SDL_min(width, 565), height});
        y = text(u, "Pairing unavailable", x + 16, y + 15, paragraph, 17, true, u->ink) + 7;
        y = text(u, recovery, x + 16, y, paragraph, 13, false, u->muted) + 20;
        button(u, (SDL_Rect){x + 16, y, 92, 34}, "Try again", PH_WORKSPACE_RETRY_PAIRING,
               0, true, true);
        button(u, (SDL_Rect){x + 116, y, 86, 34}, "Devices", UI_SECTION + PH_SETTINGS_DEVICES,
               0, false, true);
        int footer = SDL_max(y + 46, b.y + b.h - 41 - u->scroll);
        home_settings_links(u, x + width, footer, 34, saved > 0);
        u->scroll_limit = SDL_max(0, y + 87 + u->scroll - b.y - b.h);
        return;
    }
    if (!u->live.paired) {
        bool spacious = b.w >= 1150 && b.h >= 660 && u->live.address[0];
        if (spacious) {
            pad = 62;
            x = b.x + pad;
            width = b.w - 2 * pad;
            y = b.y + 46;
        }
        y -= u->scroll;
        bool wide = width >= 810 && b.h >= 545 && u->live.address[0];
        if (spacious) {
            ph_text_draw(u->renderer, "Connect your iPhone", x, y, width,
                         PH_TEXT(38, PH_FONT_SEMIBOLD), u->ink);
            y += 55;
        } else
            y = text(u, "Connect your iPhone", x, y, width, wide ? 37 : width < 350 ? 24 : 30,
                     true, u->ink) + 10;
        /* Roomy cards list the scan steps beside the QR code; small ones say it up here. */
        bool steps = wide || (width >= 350 && b.w >= 620);
        const char *instructions =
            steps ? "Keep your iPhone and this PC on the same local network."
                  : "On your iPhone, open Porthole and tap Scan QR code. Keep both devices on the "
                    "same local network.";
        y = text(u, instructions, x, y, width, spacious ? 15 : 14, false, u->muted)
            + (spacious ? 34 : 26);
        if (wide) {
            wide_pairing(u, x, y, width, spacious, saved > 0);
            return;
        }
        if (width < 350) {
            int q = qr_size(u, 132), dx = x + q + 18, dw = width - q - 28;
            card(u, (SDL_Rect){x, y, width, q + 16});
            if (u->live.code[0])
                qr(u, (SDL_Rect){x + 8, y + 8, q, q});
            int top = y + 8 + (q - 78) / 2; /* name and button centred beside the code */
            text(u, "COMPUTER NAME", dx, top, dw, 10, true, u->muted);
            fitted_label(u, pc_name(u), dx, top + 16, dw, 15, true, u->ink);
            button(u, (SDL_Rect){dx, top + 50, 90, 28}, "New code", PH_WORKSPACE_NEW_CODE, 0,
                   false, u->live.code[0] != 0);
            y += q + 26;
            manual_pairing_link(u, x - 6, y, width, 27); /* text lines up with the card */
            y += 38;
            int hint_y = pairing_actions(u, x, y, width, saved > 0);
            int end = sharing_hint(u, x, hint_y, width);
            u->scroll_limit = SDL_max(0, end + 16 + u->scroll - b.y - b.h);
            return;
        }
        int q = qr_size(u, steps ? 184 : 132), dx = x + q + 40, dw = width - q - 64;
        int name_height = ph_text_height(pc_name(u), dw, PH_TEXT(22, PH_FONT_MEDIUM));
        int steps_height = steps ? scan_steps_height(dw) : 0;
        int column = steps ? 18 + name_height + 18 + steps_height + 18 + 32
                           : 18 + name_height + 14 + 32;
        int top = y + 26, height = SDL_max(q, column);
        SDL_Rect pair = {x, y, width, height + 52};
        card(u, pair);
        if (u->live.code[0])
            qr(u, (SDL_Rect){x + 18, top + (height - q) / 2, q, q});
        if (!steps)
            top += (height - column) / 2; /* name and button centred beside the code */
        text(u, "COMPUTER NAME", dx, top, dw, 11, true, u->muted);
        int below = text(u, pc_name(u), dx, top + 18, dw, 22, true, u->ink);
        int buttons = steps ? top + height - 32 : below + 14;
        if (steps)
            scan_steps(u, dx, below + (buttons - below - steps_height) / 2, dw);
        button(u, (SDL_Rect){dx, buttons, 100, 32}, "New code", PH_WORKSPACE_NEW_CODE, 0,
               false, u->live.code[0] != 0);
        y += pair.h + 10;
        manual_pairing_link(u, x - 6, y, width, 28);
        y += 42;
        int hint_y = pairing_actions(u, x, y, width, saved > 0);
        int end = sharing_hint(u, x, hint_y, width);
        u->scroll_limit = SDL_max(0, end + 16 + u->scroll - b.y - b.h);
        return;
    }
}

typedef enum { SETTING_VALUE, SETTING_TOGGLE, SETTING_BUTTON, SETTING_SEGMENTS, SETTING_VOLUME } setting_kind;
typedef struct {
    const char *title, *detail, *value, *alternate, *third;
    setting_kind kind;
    int action;
    int selected; /* segments: the chosen option */
    bool on, enabled;
} setting_row;

static setting_row value_row(const char *title, const char *detail, const char *value)
{
    return (setting_row){.title = title, .detail = detail, .value = value, .kind = SETTING_VALUE};
}

static setting_row toggle_row(const char *title, const char *detail, int action, bool on)
{
    return (setting_row){.title = title, .detail = detail, .kind = SETTING_TOGGLE,
                         .action = action, .on = on, .enabled = true};
}

static setting_row button_row(const char *title, const char *detail, const char *label, int action,
                              bool enabled)
{
    return (setting_row){.title = title, .detail = detail, .value = label, .kind = SETTING_BUTTON,
                         .action = action, .enabled = enabled};
}

static setting_row segment_row(const char *title, const char *detail, const char *first,
                               const char *second, int action, bool second_selected)
{
    return (setting_row){.title = title, .detail = detail, .value = first, .alternate = second,
                         .kind = SETTING_SEGMENTS, .action = action, .selected = second_selected};
}

static setting_row segment3_row(const char *title, const char *detail, const char *first,
                                const char *second, const char *third, int action, int selected)
{
    return (setting_row){.title = title, .detail = detail, .value = first, .alternate = second,
                         .third = third, .kind = SETTING_SEGMENTS, .action = action,
                         .selected = selected};
}

static int segments_width(const setting_row *row)
{
    int font = PH_TEXT(11, PH_FONT_REGULAR);
    int width = ph_text_width(row->value, font) + ph_text_width(row->alternate, font) + 54;
    return row->third ? width + ph_text_width(row->third, font) + 24 : width;
}

static void segments(ph_workspace *u, const setting_row *row, int x, int y)
{
    const ph_theme_colors *colors = ph_theme(ph_workspace_dark(u));
    rounded(u, (SDL_Rect){x, y, segments_width(row), 35}, 7, u->background);
    x += 3;
    const char *names[] = {row->value, row->alternate, row->third};
    int count = row->third ? 3 : 2;
    for (int i = 0; i < count; i++) {
        bool selected = i == row->selected;
        int font = PH_TEXT(11, selected ? PH_FONT_MEDIUM : PH_FONT_REGULAR);
        int width = 24 + ph_text_width(names[i], PH_TEXT(11, PH_FONT_REGULAR));
        SDL_Rect b = {x, y + 3, width, 29};
        if (selected)
            rounded(u, b, 5, colors->badge);
        ph_text_draw(u->renderer, names[i], x + 12, y + 9, width - 12, font,
                     selected ? u->accent_line : u->muted);
        if (!selected || row->action == UI_THEME)
            hit(u, b, row->action, (uint64_t)i, names[i]);
        x += width;
    }
}

static int row_control_width(const setting_row *row)
{
    if (row->kind == SETTING_TOGGLE)
        return 36;
    if (row->kind == SETTING_SEGMENTS)
        return segments_width(row);
    if (row->kind == SETTING_VOLUME)
        return 116;
    return SDL_min(210, row->kind == SETTING_BUTTON ? button_width(row->value, row->action)
                                 : ph_text_width(row->value, PH_TEXT(12, PH_FONT_MEDIUM)));
}

static int setting_row_body(ph_workspace *u, SDL_Rect box, const setting_row *row, bool draw)
{
    int controls = row_control_width(row);
    bool stacked = box.w - controls < 224 && row->kind != SETTING_TOGGLE;
    int width = box.w - 36 - (stacked ? 0 : controls + 18);
    int heading = ph_text_height(row->title, width, PH_TEXT(13, PH_FONT_MEDIUM));
    int detail = row->detail ? 3 + ph_text_height(row->detail, width, PH_TEXT(12, PH_FONT_REGULAR))
                             : 0;
    int height = SDL_max(67, 24 + heading + detail + (stacked ? 45 : 0));
    if (!draw)
        return height;
    int label_y = box.y + (height - heading - detail - (stacked ? 45 : 0)) / 2;
    int center = stacked ? box.y + height - 29 : box.y + height / 2;
    int control_x = box.x + box.w - 18 - controls;
    text(u, row->title, box.x + 18, label_y, width, 13, true, u->ink);
    if (row->detail)
        text(u, row->detail, box.x + 18, label_y + heading + 3, width, 12, false, u->muted);
    switch (row->kind) {
    case SETTING_VALUE:
        fitted_label(u, row->value, control_x, center - 9, controls + 2, 12, false, u->muted);
        break;
    case SETTING_TOGGLE:
        toggle(u, control_x, center - 10, row->title, row->on, row->action, row->enabled);
        break;
    case SETTING_BUTTON:
        button(u, (SDL_Rect){control_x, center - 17, controls, 34}, row->value, row->action, 0,
               false, row->enabled);
        break;
    case SETTING_SEGMENTS:
        segments(u, row, control_x, center - 17);
        break;
    case SETTING_VOLUME: {
        SDL_Rect down = {control_x, center - 15, 30, 30}, up = {control_x + 86, center - 15, 30, 30};
        button(u, down, "−", PH_WORKSPACE_VOLUME_DOWN, 0, false, u->live.volume > 0);
        tooltip(u, down, "Decrease output volume");
        fitted_label(u, row->value, control_x + 39, center - 9, 43, 12, true, u->muted);
        button(u, up, "+", PH_WORKSPACE_VOLUME_UP, 0, false, u->live.volume < 100);
        tooltip(u, up, "Increase output volume");
        break;
    }
    }
    return height;
}

static int setting_group(ph_workspace *u, int x, int y, int width, const char *title,
                         const setting_row *rows, size_t count)
{
    text(u, title, x, y, width, 10, true, u->muted);
    y += 23;
    SDL_Rect group = {x, y, width, 2};
    for (size_t i = 0; i < count; i++)
        group.h += setting_row_body(u, group, &rows[i], false);
    card(u, group);
    y++;
    for (size_t i = 0; i < count; i++) {
        if (i)
            line(u, x + 1, y, width - 2);
        y += setting_row_body(u, (SDL_Rect){x, y, width, 0}, &rows[i], true);
    }
    return y + 24;
}

static int settings_heading(ph_workspace *u, int x, int y, int width, bool inline_settings,
                            const char *title, const char *subtitle)
{
    ph_text_draw(u->renderer, title, x, y, width,
                 PH_TEXT(inline_settings ? 23 : 27, PH_FONT_SEMIBOLD), u->ink);
    y += inline_settings ? 34 : 41;
    if (subtitle)
        y = text(u, subtitle, x, y, width, inline_settings ? 11 : 12, false, u->muted);
    return y + 24;
}

static bool guide_matches(const help_guide *guide, const char *query)
{
    if (contains(guide->title, query) || contains(guide->summary, query) || contains(guide->note, query))
        return true;
    for (size_t i = 0; i < SDL_arraysize(guide->steps); i++)
        if (contains(guide->steps[i], query))
            return true;
    return false;
}

static int guide_contents(ph_workspace *u, const help_guide *guide, size_t index, SDL_Rect box,
                          bool draw)
{
    int left = box.x + (box.w < 400 ? 40 : 61), right = box.x + box.w - 18;
    int y = box.y + 69;
    for (size_t i = 0; i < SDL_arraysize(guide->steps); i++) {
        char copy[240];
        const char *step = guide->steps[i];
        if (index == 1 && i == 0) {
            snprintf(copy, sizeof copy, "Connect your iPhone to %s in Porthole.", pc_name(u));
            step = copy;
        }
        if (draw) {
            char number[8];
            snprintf(number, sizeof number, "%u.", (unsigned)i + 1);
            text(u, number, left, y, 22, 12, false, u->muted);
            text(u, step, left + 19, y, right - left - 19, 12, false, u->muted);
        }
        y += ph_text_height(step, right - left - 19, PH_TEXT(12, PH_FONT_REGULAR)) + 6;
    }
    y += 8;
    if (draw)
        text(u, guide->note, left, y, right - left, 11, false, u->muted);
    y += ph_text_height(guide->note, right - left, PH_TEXT(11, PH_FONT_REGULAR)) + 14;
    if (index == 3) {
        if (draw)
            button(u, (SDL_Rect){left, y, 156, 31}, "Open control settings", UI_SECTION + 2, 0,
                   false, true);
        y += 44;
    }
    return y - box.y;
}

static int help_no_results(ph_workspace *u, int x, int y, int width, const char *message)
{
    ph_icon_badge(u->renderer, PH_ICON_SEARCH, (SDL_Rect){x, y + 8, 28, 28}, 7, ph_workspace_dark(u));
    int end = text(u, message, x + 38, y + 12, width - 38, 12, false, u->muted);
    return SDL_max(end + 8, y + 44);
}

static int draw_guides(ph_workspace *u, int x, int y, int width)
{
    bool any = false;
    bool dark = ph_workspace_dark(u);
    for (size_t i = 0; i < SDL_arraysize(help_guides); i++) {
        const help_guide *g = &help_guides[i];
        if (!guide_matches(g, u->search))
            continue;
        any = true;
        bool open = u->search[0] || (u->expanded_guides & (1u << i));
        SDL_Rect box = {x, y, width, 72};
        if (open)
            box.h = guide_contents(u, g, i, box, false);
        card(u, box);
        ph_icon_badge(u->renderer, g->icon, (SDL_Rect){x + 16, y + 20, 32, 32}, 8, dark);
        fitted_label(u, g->title, x + 61, y + 17, width - 98, 13, true, u->ink);
        fitted_label(u, g->summary, x + 61, y + 40, width - 98, 11, false, u->muted);
        text(u, open ? "−" : "+", x + width - 26, y + 23, 17, 17, false, u->muted);
        if (!u->search[0])
            hit(u, (SDL_Rect){x, y, width, 65}, UI_HELP_GUIDE, i, g->title);
        if (open)
            guide_contents(u, g, i, box, true);
        y += box.h + 10;
    }
    if (!any)
        y = help_no_results(u, x, y, width, "No matching guides. Try a different search.");
    return y;
}

static bool shortcut_matches(const char *title, const help_shortcut *shortcut, const char *query)
{
    return contains(title, query) || contains(shortcut->action, query) ||
           contains(shortcut->keys, query);
}

static int draw_shortcuts(ph_workspace *u, int x, int y, int width)
{
    y = text(u, "Use the left Alt key. iPhone controls require an active Bluetooth input connection. "
                "Ctrl acts as Command when enabled in Controls. Window and capture shortcuts apply "
                "while viewing a shared screen.", x, y, width, 11, false, u->muted) + 16;
    bool any = false;
    for (size_t i = 0; i < SDL_arraysize(help_shortcut_groups); i++) {
        const char *title = help_shortcut_groups[i].title;
        const help_shortcut *rows = help_shortcut_groups[i].shortcuts;
        size_t count = help_shortcut_groups[i].count;
        int box_height = 2;
        for (size_t j = 0; j < count; j++) {
            if (!shortcut_matches(title, &rows[j], u->search))
                continue;
            int keys = ph_text_width(rows[j].keys, PH_TEXT(10, PH_FONT_MONO));
            int label = width - keys - 49;
            box_height += SDL_max(42, ph_text_height(rows[j].action, label,
                                                     PH_TEXT(12, PH_FONT_REGULAR)) + 20);
        }
        if (box_height == 2)
            continue;
        any = true;
        y = text(u, title, x, y, width, 11, true, u->muted) + 8;
        card(u, (SDL_Rect){x, y, width, box_height});
        int row_y = ++y;
        for (size_t j = 0; j < count; j++) {
            const help_shortcut *shortcut = &rows[j];
            if (!shortcut_matches(title, shortcut, u->search))
                continue;
            if (y > row_y)
                line(u, x + 1, y, width - 2);
            int keys = ph_text_width(shortcut->keys, PH_TEXT(10, PH_FONT_MONO));
            int label = width - keys - 49;
            int h = SDL_max(42, ph_text_height(shortcut->action, label,
                                               PH_TEXT(12, PH_FONT_REGULAR)) + 20);
            text(u, shortcut->action, x + 14, y + 11, label, 12, false, u->ink);
            ph_text_draw(u->renderer, shortcut->keys, x + width - keys - 16, y + (h - 15) / 2,
                         keys + 2, PH_TEXT(10, PH_FONT_MONO), u->muted);
            y += h;
        }
        y += 23;
    }
    if (!any)
        y = help_no_results(u, x, y, width, "No matching shortcuts. Try a different search.");
    return y;
}

static int help_settings(ph_workspace *u, int x, int y, int width)
{
    entry_box(u, (SDL_Rect){x, y, width, 39}, u->search, "Search help and shortcuts", UI_SEARCH);
    y += 47;
    const char *tabs[] = {"Guides", "Keyboard shortcuts"};
    const ph_control_icon icons[] = {PH_ICON_BOOK, PH_ICON_KEYBOARD};
    int tab_x = x;
    line(u, x, y + 41, width);
    for (int i = 0; i < 2; i++) {
        bool active = (int)u->shortcuts == i;
        int font = PH_TEXT(12, active ? PH_FONT_MEDIUM : PH_FONT_REGULAR);
        int w = ph_text_width(tabs[i], font);
        SDL_Color tone = active ? u->ink : u->muted;
        ph_icon_draw(u->renderer, icons[i], (SDL_Rect){tab_x, y + 12, 15, 15}, u->accent_line);
        ph_text_draw(u->renderer, tabs[i], tab_x + 21, y + 12, w + 2, font, tone);
        if (active)
            rect(u, (SDL_Rect){tab_x, y + 40, w + 21, 2}, u->accent_line);
        hit(u, (SDL_Rect){tab_x, y, w + 26, 42}, i ? UI_SHORTCUTS : UI_GUIDES, 0, tabs[i]);
        tab_x += w + 36;
    }
    y += 54;
    y = u->shortcuts ? draw_shortcuts(u, x, y, width) : draw_guides(u, x, y, width);
    action_button(u, (SDL_Rect){x, y + 3, 165, 33}, "Open Bluetooth setup", PH_WORKSPACE_SETUP,
                  0, true, true, true, PH_ICON_BLUETOOTH);
    return y + 42;
}
bool ph_workspace_set_sessions(ph_workspace *u, const ph_session_state *state)
{
    if (!u || !memcmp(&u->sessions, state, sizeof *state))
        return false;
    if (u->confirm == 10 &&
        (strcmp(u->sessions.request_id, state->request_id) || strcmp(u->sessions.pin, state->pin))) {
        u->confirm = 0;
        u->editing = false;
        SDL_StopTextInput();
    }
    /* A slot number can be reused when a device leaves or a new request appears. */
    if ((u->pressed.action >= UI_RENAME && u->pressed.action <= UI_REJECT) ||
        u->pressed.action == PH_WORKSPACE_SEND_TO_DEVICE)
        u->pressed = (ui_hit){0};
    if ((u->focused.action >= UI_RENAME && u->focused.action <= UI_REJECT) ||
        u->focused.action == PH_WORKSPACE_SEND_TO_DEVICE)
        u->focused = (ui_hit){0};
    u->sessions = *state;
    u->revision++;
    return true;
}
const char *ph_workspace_device(const ph_workspace *u)
{
    return u ? u->device_id : "";
}
const char *ph_workspace_value(const ph_workspace *u)
{
    return u ? u->edit_value : "";
}
static int device_row(ph_workspace *u, int x, int y, int width, int index)
{
    const ph_session_device *d = index ? &u->sessions.devices[index - 1] : NULL;
    bool companion = !d || d->companion;
    const char *name = d && d->name[0] ? d->name
                       : !d || (companion && d->active) ? phone_name(u)
                                                       : "iPhone";
    bool connected = d ? d->connected : u->live.connected;
    bool sharing = d && d->screen_sharing;
    const char *selection = !d ? NULL : d->active ? "Selected"
                          : companion ? "Select iPhone"
                          : d->usb && !connected ? "Reconnect" : "Switch view";
    bool usb = d && d->usb;
    struct {
        const char *label;
        int action;
        bool enabled;
        SDL_Rect box;
    } actions[] = {
        {d && (companion || usb || connected) ? selection : NULL, UI_SELECT_DEVICE, d && !d->active, {0}},
        {usb ? NULL : "Rename", UI_RENAME, true, {0}},
        {connected || (!usb && sharing) ? "Disconnect" : NULL, UI_DISCONNECT, true, {0}},
        {usb ? NULL : "Forget", UI_FORGET, true, {0}},
    };
    int left = x + 12, right = x + width - 12;
    int dx = left, dy = y + 83;
    for (size_t i = 0; i < SDL_arraysize(actions); i++) {
        if (!actions[i].label)
            continue;
        int w = SDL_min(right - left, button_width(actions[i].label, actions[i].action));
        if (dx != left && dx + w > right) {
            dx = left;
            dy += 32;
        }
        actions[i].box = (SDL_Rect){dx, dy, w, 28};
        dx += w + 6;
    }
    int h = dy - y + 43;
    card(u, (SDL_Rect){x, y, width, h});
    ph_control_icon icon = companion ? PH_ICON_PHONE : usb ? PH_ICON_USB : PH_ICON_AIRPLAY;
    ph_icon_badge(u->renderer, icon, (SDL_Rect){x + 14, y + 13, 36, 36}, 18, ph_workspace_dark(u));
    int label_x = x + 62, label_width = width - 76;
    fitted_label(u, name, label_x, y + 10, label_width, 15, true, u->ink);
    text(u,
         sharing && !connected ? "iPhone app inactive"
         : companion ? "Files and clipboard"
         : d->usb  ? "USB · Screen only"
                   : "AirPlay · Screen only",
         label_x, y + 35, label_width, 12, false, u->muted);
    const char *status = connected ? "Connected" : sharing ? "Screen sharing"
                       : companion && d && !d->active ? "Saved"
                       : companion && u->live.waiting_for_phone ? "Waiting for iPhone"
                                                               : "Disconnected";
    text(u, status, label_x, y + 56, label_width, 11, false,
         connected || sharing ? u->positive : u->muted);
    for (size_t i = 0; i < SDL_arraysize(actions); i++)
        if (actions[i].label)
            button(u, actions[i].box, actions[i].label, actions[i].action, index, false, actions[i].enabled);
    return y + h + 12;
}
static int general_settings(ph_workspace *u, int x, int y, int width)
{
    setting_row theme = segment3_row("Theme", NULL, "Light", "Dark", "System", UI_THEME, u->theme);
    setting_row rows[] = {
        toggle_row("Keep Porthole available in the system tray",
#ifdef _WIN32
                   "Access connection and control options from the notification area.",
#else
                   "Keep transfers available when you close the window.",
#endif
                   UI_TRAY, u->tray),
        toggle_row("Launch at sign-in",
#ifdef _WIN32
                   u->launch_managed ? "Starts in the system tray. Managed by the Windows installer for all users."
                                     : "Start in the system tray when you sign in.",
#else
                   "Start Porthole automatically when you sign in.",
#endif
                   UI_SIGN_IN, u->launch_at_sign_in || u->launch_managed)
    };
    rows[1].enabled = !u->launch_managed;
    y = setting_group(u, x, y, width, "APPEARANCE", &theme, 1);
    return setting_group(u, x, y, width, "APPLICATION", rows, SDL_arraysize(rows));
}

static int screen_settings(ph_workspace *u, int x, int y, int width)
{
    setting_row screen[] = {
        toggle_row("Keep the iPhone aspect ratio",
                   "Preserve the full phone display when resizing the window.",
                   UI_KEEP_ASPECT, u->keep_aspect),
        toggle_row("Always on top", "Keep the sharing window above other applications.",
                   PH_WORKSPACE_ALWAYS_ON_TOP, u->live.always_on_top)
    };
    y = setting_group(u, x, y, width, "SCREEN", screen, SDL_arraysize(screen));
    char volume[16];
    snprintf(volume, sizeof volume, "%d%%", u->live.volume);
    /* Listed PC, Both, iPhone; live.sound_mode is 2, 1, 0 in that order. */
    int mode = SDL_clamp(u->live.sound_mode, 0, 2);
    setting_row volume_row = mode == 1
        ? (setting_row){.title = "Volume", .detail = "Adjusts this PC only.", .value = volume,
                        .kind = SETTING_VOLUME}
        : value_row("Volume", mode == 2 ? "Use the iPhone volume buttons." : "Not playing on this PC.",
                    mode == 2 ? "iPhone" : "Off");
    setting_row audio[] = {
        segment3_row("Play iPhone sound on", "Synced with iPhone.", "PC", "Both", "iPhone",
                     PH_WORKSPACE_SOUND_MODE, 2 - mode),
        volume_row
    };
    y = setting_group(u, x, y, width, "AUDIO", audio, SDL_arraysize(audio));
    setting_row capture[] = {
        button_row("Screenshot", NULL, "Save screenshot", PH_WORKSPACE_CAPTURE, u->live.mirroring),
        button_row("Recording", NULL, u->live.recording ? "Stop recording" : "Start recording",
                   PH_WORKSPACE_RECORD, u->live.mirroring || u->live.recording),
        button_row("Saved captures", NULL, "Open Captures folder", PH_WORKSPACE_CAPTURES, true)
    };
    return setting_group(u, x, y, width, "CAPTURE", capture, SDL_arraysize(capture));
}

static bool verification_required(const ph_workspace *u)
{
    return !u->live.paused && u->live.connected && u->live.phone_controls_managed &&
           u->live.phone_controls_allowed && !u->live.phone_controls_verified;
}

static const char *controls_status(const ph_workspace *u)
{
    if (u->live.paused)
        return "Disabled on this PC";
    if (u->live.phone_controls_managed && !u->live.phone_controls_allowed)
        return "Disabled on your iPhone";
    if (u->live.controls)
        return u->live.mirroring ? "Ready · Move the mouse over your iPhone preview"
                                 : "Mouse and keyboard enabled";
    if (verification_required(u))
        return "Verification required · Tap Verify Bluetooth on your iPhone";
    if (u->live.phone_controls_verified)
        return u->live.mirroring ? "Bluetooth verified · Waiting for input"
                                 : "Bluetooth verified · Waiting for screen sharing";
    if (u->live.mirroring)
        return "Enabled · Waiting for Bluetooth input";
    return "Enabled · Waiting for screen sharing";
}

static int control_settings(ph_workspace *u, int x, int y, int width)
{
    const char *activation = !u->live.phone_controls_managed || u->live.phone_controls_screen_only
                                 ? "Screen sharing only" : "When connected";
    setting_row connection[] = {
        toggle_row("Enable PC controls", "Allow this PC’s mouse and keyboard to control your iPhone.",
                   PH_WORKSPACE_CONTROLS, !u->live.paused),
        value_row("Activation", "Managed under Mouse and keyboard in the iPhone app.", activation),
        button_row("Bluetooth and pointer setup",
                   u->live.relative ? "Pair over Bluetooth and check pointer alignment." : "Pair the iPhone over Bluetooth.",
                   "Set up controls", PH_WORKSPACE_SETUP, true),
        value_row("Bluetooth device", NULL, u->live.bluetooth_peer[0] ? u->live.bluetooth_peer
                                                                       : "Name unavailable")
    };
    y = setting_group(u, x, y, width, "CONNECTION", connection,
                      SDL_arraysize(connection) - !u->live.phone_controls_verified);
    if (u->live.mirroring) {
        setting_row sharing = toggle_row("Show control toolbar",
                                         "Display navigation and volume buttons beside your iPhone.",
                                         PH_WORKSPACE_TOOLBAR, u->live.toolbar);
        y = setting_group(u, x, y, width, "SHARING WINDOW", &sharing, 1);
    }
    setting_row pointer[] = {
        button_row("Relative pointer", "Pair the iPhone again in Bluetooth settings after switching.",
                   "Use Absolute", PH_WORKSPACE_POINTER, true),
        segment_row("Wheel scrolling", "Feed mode converts each scroll burst into a swipe. F4 toggles this mode.",
                    "Normal", "Feed", PH_WORKSPACE_FEED, u->live.feed)
    };
    size_t first = u->live.relative ? 0 : 1;
    y = setting_group(u, x, y, width, "POINTER", pointer + first, SDL_arraysize(pointer) - first);
    setting_row keyboard[] = {
        toggle_row("Use Ctrl as Command", "Use familiar shortcuts such as Ctrl+C, Ctrl+V and Ctrl+A.",
                   PH_WORKSPACE_CTRL_COMMAND, u->live.ctrl_command),
        toggle_row("Forward media keys", "Send playback and volume keys to your iPhone.",
                   PH_WORKSPACE_MEDIA, u->live.media_keys),
        toggle_row("Release input when switching apps",
                   "Release held keys and mouse buttons when the window loses focus.",
                   PH_WORKSPACE_RELEASE, u->live.release_blur)
    };
    y = setting_group(u, x, y, width, "KEYBOARD", keyboard, SDL_arraysize(keyboard));
    const char *notice = verification_required(u)
                            ? "In Porthole on your iPhone, open Mouse and keyboard and tap Verify Bluetooth."
                        : u->live.paused
                            ? "Enable PC controls to use this PC’s mouse and keyboard with your iPhone."
                        : u->live.mirroring
                            ? "Control your iPhone from the shared screen or toolbar. Settings input stays on this PC."
                        : !u->live.phone_controls_managed || u->live.phone_controls_screen_only
                            ? "PC controls activate when screen sharing starts."
                            : "PC controls are available while your iPhone is connected.";
    y = text(u, notice, x, y, width, 11, true, u->muted);
    return text(u, "File transfers and clipboard sync remain available independently.",
                x, y + 2, width, 11, false, u->muted);
}

static int transfer_settings(ph_workspace *u, int x, int y, int width)
{
    setting_row storage = button_row("Save received files", "Files shared from your iPhone are saved here.",
                                     u->live.folder[0] ? u->live.folder : "Downloads",
                                     PH_WORKSPACE_FOLDER, true);
    y = setting_group(u, x, y, width, "FILE STORAGE", &storage, 1);
    setting_row clipboard[] = {
        toggle_row("Clipboard sync", u->clipboard_preferences_failed ? clipboard_save_failure
                   : "Share clipboard updates with your paired iPhone.",
                   UI_SYNC, u->sync),
        toggle_row("PC to iPhone", "Send clipboard updates to your iPhone.", UI_TO_PHONE, u->to_phone),
        toggle_row("iPhone to PC", "Receive clipboard updates from your iPhone.", UI_TO_PC, u->to_pc)
    };
    y = setting_group(u, x, y, width, "CLIPBOARD", clipboard, SDL_arraysize(clipboard));
    setting_row history[] = {
        button_row("File history", NULL, "Open file history", UI_HISTORY, true),
        button_row("Clipboard history", NULL, "Open clipboard history", PH_WORKSPACE_CLIPBOARD_OPEN, true)
    };
    return setting_group(u, x, y, width, "HISTORY", history, SDL_arraysize(history));
}

static int notification_settings(ph_workspace *u, int x, int y, int width)
{
    setting_row notifications = toggle_row("Transfer notifications",
                                            "Notify me when files arrive while the app is minimized.",
                                            UI_NOTIFY, u->notifications);
    y = setting_group(u, x, y, width, "DESKTOP NOTIFICATIONS", &notifications, 1);
    setting_row behavior = value_row("Notification action",
                                     "Select a received-file notification to show the saved files.",
                                     "Show in folder");
    y = setting_group(u, x, y, width, "BEHAVIOR", &behavior, 1);
#ifdef _WIN32
    y = text(u, "Windows notification settings and Do not disturb can suppress notifications.",
             x, y, width, 11, false, u->muted) + 2;
#endif
    return text(u, "The bell in the sharing toolbar opens your iPhone’s Notification Center.",
                x, y, width, 11, false, u->muted);
}

/* What a Connection check step does on this PC; NONE for steps shown as text. */
static ph_workspace_action check_step_action(ph_check_next next)
{
    switch (next) {
    case PH_CHECK_NEXT_SHOW_CODE: return PH_WORKSPACE_ADD_PHONE;
    case PH_CHECK_NEXT_RETRY_PAIRING: return PH_WORKSPACE_RETRY_PAIRING;
    case PH_CHECK_NEXT_SET_UP_BLUETOOTH: return PH_WORKSPACE_SETUP;
    case PH_CHECK_NEXT_ENABLE_CONTROLS: return PH_WORKSPACE_CONTROLS;
    case PH_CHECK_NEXT_CHOOSE_FOLDER: return PH_WORKSPACE_FOLDER;
    default: break;
    }
    return PH_WORKSPACE_NONE;
}

/* The shape says the state as well as the colour does. */
static void check_indicator(ph_workspace *u, int x, int y, ph_check_level level)
{
    bool dark = ph_workspace_dark(u);
    SDL_Color fail = dark ? (SDL_Color){255, 128, 118, 255} : (SDL_Color){196, 43, 28, 255};
    SDL_Color wait = dark ? (SDL_Color){240, 190, 90, 255} : (SDL_Color){157, 93, 0, 255};
    switch (level) {
    case PH_CHECK_OK:
        rounded(u, (SDL_Rect){x, y, 12, 12}, 6, u->positive);
        ph_icon_draw(u->renderer, PH_ICON_CHECK, (SDL_Rect){x + 2, y + 2, 8, 8}, u->surface);
        break;
    case PH_CHECK_WAIT:
        rounded(u, (SDL_Rect){x, y, 12, 12}, 6, wait);
        rounded(u, (SDL_Rect){x + 3, y + 3, 6, 6}, 3, u->surface);
        break;
    case PH_CHECK_FAIL:
        rounded(u, (SDL_Rect){x, y, 12, 12}, 3, fail);
        rect(u, (SDL_Rect){x + 5, y + 2, 2, 5}, u->surface);
        rect(u, (SDL_Rect){x + 5, y + 8, 2, 2}, u->surface);
        break;
    case PH_CHECK_IDLE:
        rounded(u, (SDL_Rect){x, y, 12, 12}, 6, u->border);
        rounded(u, (SDL_Rect){x + 2, y + 2, 8, 8}, 4, u->surface);
        break;
    }
}

static const char *check_level_label(ph_check_level level)
{
    switch (level) {
    case PH_CHECK_OK: return "OK";
    case PH_CHECK_IDLE: return "Not in use";
    case PH_CHECK_WAIT: return "In progress";
    case PH_CHECK_FAIL: return "Needs attention";
    }
    return "";
}

static int check_row(ph_workspace *u, SDL_Rect box, const ph_check_row *row, int index, bool draw)
{
    ph_workspace_action act = check_step_action(row->next);
    const char *step = ph_check_next_label(row->next);
    const char *detail = act ? NULL : ph_check_next_detail(row->next);
    int button_w = act ? SDL_min(210, button_width(step, act)) : 0;
    bool stacked = act && box.w - button_w < 300;
    int left = box.x + 40, width = box.x + box.w - 18 - left - (act && !stacked ? button_w + 18 : 0);
    int title_h = ph_text_height(row->title, width, PH_TEXT(13, PH_FONT_MEDIUM));
    int status_h = ph_text_height(row->status, width, PH_TEXT(12, PH_FONT_REGULAR));
    int step_h = !act && step[0] ? 4 + ph_text_height(step, width, PH_TEXT(12, PH_FONT_MEDIUM)) : 0;
    int detail_h = detail ? 2 + ph_text_height(detail, width, PH_TEXT(11, PH_FONT_REGULAR)) : 0;
    int body = title_h + 3 + status_h + step_h + detail_h;
    int height = SDL_max(67, 24 + body + (stacked ? 45 : 0));
    if (!draw)
        return height;
    int y = box.y + (height - body - (stacked ? 45 : 0)) / 2;
    char spoken[96 + 160];
    snprintf(spoken, sizeof spoken, "%s: %s. %s%s%s", row->title, row->status,
             check_level_label(row->level), step[0] && !act ? ". Next: " : "", act ? "" : step);
    hit(u, (SDL_Rect){box.x + 1, box.y, box.w - 2, height}, UI_STATUS_ROW, (uint64_t)index, spoken);
    check_indicator(u, box.x + 18, y + 3, row->level);
    text(u, row->title, left, y, width, 13, true, u->ink);
    y += title_h + 3;
    text(u, row->status, left, y, width, 12, false, u->muted);
    y += status_h;
    if (step_h) {
        text(u, step, left, y + 4, width, 12, true, u->ink);
        y += step_h;
    }
    if (detail)
        text(u, detail, left, y + 2, width, 11, false, u->muted);
    if (act) {
        SDL_Rect b = stacked ? (SDL_Rect){left, box.y + height - 46, button_w, 34}
                             : (SDL_Rect){box.x + box.w - 18 - button_w, box.y + (height - 34) / 2,
                                          button_w, 34};
        button(u, b, step, act, 0, row->level == PH_CHECK_FAIL, true);
    }
    return height;
}

static int connection_check(ph_workspace *u, int x, int y, int width)
{
    ph_check_row rows[PH_CHECK_ROWS];
    ph_check_rows(&u->live.check, rows);
    text(u, "STATUS", x, y, width, 10, true, u->muted);
    y += 23;
    SDL_Rect group = {x, y, width, 2};
    for (int i = 0; i < PH_CHECK_ROWS; i++)
        group.h += check_row(u, group, &rows[i], i, false);
    card(u, group);
    y++;
    for (int i = 0; i < PH_CHECK_ROWS; i++) {
        if (i)
            line(u, x + 1, y, width - 2);
        y += check_row(u, (SDL_Rect){x, y, width, 0}, &rows[i], i, true);
    }
    y += 14;
    bool checking = u->live.check.to_phone.state == PH_CHECK_DIR_CHECKING ||
                    u->live.check.to_pc.state == PH_CHECK_DIR_CHECKING;
    const char *again = checking ? "Checking…" : "Check again";
    int again_w = button_width(again, PH_WORKSPACE_CHECK_AGAIN);
    int copy_w = button_width("Copy diagnostics", PH_WORKSPACE_COPY_DIAGNOSTICS);
    button(u, (SDL_Rect){x, y, again_w, 34}, again, PH_WORKSPACE_CHECK_AGAIN, 0, true, !checking);
    if (x + again_w + 10 + copy_w <= x + width)
        button(u, (SDL_Rect){x + again_w + 10, y, copy_w, 34}, "Copy diagnostics",
               PH_WORKSPACE_COPY_DIAGNOSTICS, 0, false, true);
    else {
        y += 44;
        button(u, (SDL_Rect){x, y, copy_w, 34}, "Copy diagnostics", PH_WORKSPACE_COPY_DIAGNOSTICS, 0,
               false, true);
    }
    y += 46;
    y = text(u, "Check again tests file transfers in both directions without sending a file. "
                "Diagnostics contain status codes only: no names, addresses, codes or files.",
             x, y, width, 11, false, u->muted) + 24;
    return y;
}

static int statistics_settings(ph_workspace *u, int x, int y, int width)
{
    y = connection_check(u, x, y, width);
    const ph_metrics_snapshot *metrics = &u->live.metrics;
    if (!u->live.mirroring && !u->live.controls_connected)
        return y;
    char fps[24] = "—", decode[24] = "—", present[24] = "—", input[24] = "—", ack[24] = "—";
    if (u->live.mirroring && metrics->fps_known)
        snprintf(fps, sizeof fps, "%.1f fps", metrics->fps);
    if (u->live.mirroring && metrics->receive_to_decode.known)
        snprintf(decode, sizeof decode, "%.1f ms", metrics->receive_to_decode.mean_ms);
    if (u->live.mirroring && metrics->receive_to_present.known)
        snprintf(present, sizeof present, "%.1f ms", metrics->receive_to_present.mean_ms);
    if (u->live.controls_connected && metrics->input_handoff.known)
        snprintf(input, sizeof input, "%.1f ms", metrics->input_handoff.mean_ms);
    if (u->live.controls_connected && metrics->helper_ack.known)
        snprintf(ack, sizeof ack, "%.1f ms", metrics->helper_ack.mean_ms);
    setting_row measured[] = {
        value_row("Video frame rate", NULL, fps),
        value_row("Receive to decode", NULL, decode),
        value_row("Receive to display", NULL, present),
        value_row("Input handoff", NULL, input),
        value_row("Bluetooth helper acknowledgement", NULL, ack)
    };
    y = setting_group(u, x, y, width, "MEASUREMENTS", measured, SDL_arraysize(measured));
    return text(u, "Times measure processing on this PC. F3 opens this page.", x, y, width, 11,
                false, u->muted);
}

static const char *const setting_sections[] = {
    "General", "Screen and audio", "Controls", "Transfers", "Notifications",
    "Help and shortcuts", "Connection check", "Devices", "About"
};

static void settings_scrollbar(ph_workspace *u, SDL_Rect viewport)
{
    if (u->scroll_limit <= 0 || viewport.h <= 0)
        return;
    int thumb = SDL_clamp(viewport.h * viewport.h / (u->scroll_limit + viewport.h),
                          SDL_min(30, viewport.h), viewport.h);
    int offset = (viewport.h - thumb) * u->scroll / u->scroll_limit;
    rounded(u, (SDL_Rect){viewport.x + viewport.w - 7, viewport.y + offset, 3, thumb},
            2, u->border);
}

static void settings_navigation(ph_workspace *u, SDL_Rect box, bool compact, bool menu)
{
    const ph_control_icon icons[] = {PH_ICON_SUN, PH_ICON_PHONE, PH_ICON_MOUSE, PH_ICON_ARROWS,
                                     PH_ICON_BELL, PH_ICON_HELP, PH_ICON_STATS, PH_ICON_DEVICES,
                                     PH_ICON_INFO};
    rect(u, box, u->surface);
    int pad = compact ? 10 : 15, top = box.y + (compact ? 15 : 18);
    bool footer = !menu && box.h > 400;
    int bottom = box.y + box.h - (footer ? 41 : 10);
    int count = (int)SDL_arraysize(setting_sections);
    int step = SDL_min(41, (bottom - top) / count);
    SDL_Rect clip = {box.x, box.y, box.w, bottom - box.y};
    if (menu) {
        step = SDL_max(34, step);
        u->scroll_limit = SDL_max(0, top + count * step - bottom);
        top -= u->scroll;
        SDL_RenderSetClipRect(u->renderer, &clip);
    }
    for (size_t i = 0; i < SDL_arraysize(setting_sections); i++) {
        SDL_Rect row = {box.x + pad, top + (int)i * step, box.w - 2 * pad, step - 3};
        if (row.h < 20 || row.y >= bottom)
            break;
        if (row.y + row.h <= box.y)
            continue;
        bool selected = u->section == (int)i;
        if (selected) {
            rounded(u, row, 7, u->selected_bg);
            rounded(u, (SDL_Rect){row.x + 2, row.y + (row.h - 16) / 2, 3, 16}, 2, u->accent_line);
        }
        SDL_Color ink = selected ? u->ink : u->muted;
        int glyph = compact ? 15 : 17;
        ph_icon_draw(u->renderer, icons[i],
                     (SDL_Rect){row.x + 12, row.y + (row.h - glyph) / 2, glyph, glyph}, u->accent_line);
        int label_x = row.x + (compact ? 35 : 39);
        fitted_label(u, setting_sections[i], label_x, row.y + (row.h - 18) / 2,
                     row.x + row.w - label_x - 6, compact ? 11 : 12, selected, ink);
        hit(u, row, UI_SECTION + (int)i, 0, setting_sections[i]);
    }
    if (menu) {
        SDL_RenderSetClipRect(u->renderer, NULL);
        settings_scrollbar(u, clip);
    }
    if (footer)
        text(u, "Porthole " PORTHOLE_VERSION, box.x + 27, box.y + box.h - 31,
             box.w - 40, 10, false, u->muted);
}

static int device_settings(ph_workspace *u, int x, int y, int width)
{
    if (u->sessions.request_id[0]) {
        y = text(u, u->sessions.request_name, x, y, width, 17, true, u->ink) + 8;
        y = text(u, "Screen Mirroring access requested", x, y, width, 12, false, u->muted) + 12;
        button(u, (SDL_Rect){x, y, 108, 34}, "Review PIN", UI_REVIEW, 0, true, true);
        button(u, (SDL_Rect){x + 118, y, 90, 34}, "Reject", UI_REJECT, 0, false, true);
        y += 54;
    }
    bool registry = saved_phone_count(u) > 0;
    if (u->live.address[0]) {
        button(u, (SDL_Rect){x, y, 118, 32}, "Pair iPhone",
               PH_WORKSPACE_ADD_PHONE, 0, true, true);
        y += 44;
        if (registry)
            y = text(u, "Pair another iPhone and switch between saved devices here.",
                     x, y, width, 12, false, u->muted) + 14;
    } else {
        y = text(u, pairing_recovery(u), x, y, width, 13, false, u->muted) + 12;
        button(u, (SDL_Rect){x, y, 118, 32}, "Try again", PH_WORKSPACE_RETRY_PAIRING, 0, true, true);
        y += 46;
    }
    if (!registry && u->live.paired)
        y = device_row(u, x, y, width, 0);
    for (int i = 0; i < u->sessions.count; i++)
        if (u->sessions.devices[i].companion)
            y = device_row(u, x, y, width, i + 1);
    setting_row approval = toggle_row("Require local approval",
                                       "Verify a PIN on this PC before admitting a new Screen Mirroring device.",
                                       PH_WORKSPACE_PIN_REQUIRED, u->sessions.pin_required);
    y = setting_group(u, x, y, width, "SCREEN MIRRORING", &approval, 1);
    for (int i = 0; i < u->sessions.count; i++)
        if (!u->sessions.devices[i].companion)
            y = device_row(u, x, y, width, i + 1);
    return y;
}

static void settings(ph_workspace *u)
{
    SDL_Rect b = u->rect;
    bool inline_settings = u->live.mirroring;
    bool narrow = b.w < (inline_settings ? 510 : 600) || b.h < (inline_settings ? 320 : 286);
    int nav = narrow ? 0 : inline_settings ? 180 : 224;
    int pad = narrow ? 16 : inline_settings ? 23 : 44;
    int section = SDL_clamp(u->section, 0, PH_SETTINGS_COUNT - 1);
    int available = b.w - nav - 2 * pad;
    int width = SDL_min(available, 860);
    int x = b.x + nav + pad + (available - width) / 2;
    int top = b.y + 47, bottom = b.y + b.h - (inline_settings ? 34 : 0);
    rect(u, (SDL_Rect){b.x, b.y, b.w, 47}, u->surface);
    line(u, b.x, top - 1, b.w);
    ph_text_draw(u->renderer, "Settings", b.x + 19, b.y + 10, 140,
                 PH_TEXT(17, PH_FONT_SEMIBOLD), u->ink);
    close_button(u, b.x + b.w - 49, b.y + 10, PH_WORKSPACE_CLOSE);
    if (narrow) {
        ph_icon_draw(u->renderer, PH_ICON_CHEVRON,
                     (SDL_Rect){b.x + 91, b.y + 16, 13, 13}, u->accent_line);
        hit(u, (SDL_Rect){b.x + 10, b.y + 6, 110, 34}, UI_SECTION_MENU, 0, "Settings menu");
    }
    if (!narrow || u->section_menu) {
        SDL_Rect sidebar = {b.x, top, narrow ? b.w : nav, bottom - top};
        settings_navigation(u, sidebar, inline_settings, narrow);
        if (!narrow)
            rect(u, (SDL_Rect){b.x + nav - 1, top, 1, bottom - top}, u->border);
    }
    if (!narrow || !u->section_menu) {
        SDL_Rect clip = {b.x + nav, top, b.w - nav, bottom - top};
        SDL_RenderSetClipRect(u->renderer, &clip);
        int y = top + (inline_settings ? 22 : 30) - u->scroll;
        const char *titles[] = {"General", "Screen and audio", "Mouse and keyboard", "Transfers",
                                "Notifications", "Help and shortcuts", "Connection check",
                                "Devices", "About Porthole"};
        const char *subtitles[] = {"Application preferences", "Screen-sharing preferences", NULL,
                                   "File storage and clipboard preferences", "Desktop alerts for file transfers",
                                   "Guides for connecting, sharing, and controlling your iPhone.",
                                   "What works now, and the next step for anything that doesn’t",
                                   NULL, "Version and license"};
        y = settings_heading(u, x, y, width, inline_settings, titles[section], subtitles[section]);
        switch (section) {
        case 0: y = general_settings(u, x, y, width); break;
        case 1: y = screen_settings(u, x, y, width); break;
        case PH_SETTINGS_CONTROLS:
            status_dot(u, x, y - 17, u->live.controls);
            text(u, controls_status(u), x + 14, y - 22, width - 14, 12, false, u->muted);
            y = control_settings(u, x, y + 16, width);
            break;
        case 3: y = transfer_settings(u, x, y, width); break;
        case 4: y = notification_settings(u, x, y, width); break;
        case PH_SETTINGS_HELP: y = help_settings(u, x, y - 1, width); break;
        case 6: y = statistics_settings(u, x, y, width); break;
        case PH_SETTINGS_DEVICES: y = device_settings(u, x, y, width); break;
        case PH_SETTINGS_ABOUT: {
            setting_row about[] = {value_row("Porthole", NULL, PORTHOLE_VERSION)};
            y = setting_group(u, x, y, width, "APPLICATION", about, SDL_arraysize(about));
            break;
        }
        }
        SDL_RenderSetClipRect(u->renderer, NULL);
        u->scroll_limit = SDL_max(0, y + u->scroll + 16 - bottom);
        settings_scrollbar(u, clip);
    }
    if (inline_settings) {
        rect(u, (SDL_Rect){b.x, bottom, b.w, 34}, u->surface);
        line(u, b.x, bottom, b.w);
        status_dot(u, b.x + 17, bottom + 15, true);
        fitted_label(u, "Screen sharing continues", b.x + 30, bottom + 10, b.w / 2 - 30,
                     10, false, u->muted);
        const char *controls = verification_required(u) ? "Bluetooth verification required"
                               : u->live.controls ? "Mouse active over iPhone preview"
                               : u->live.paused ? "PC controls disabled"
                                                : "PC controls inactive";
        int controls_width = ph_text_width(controls, PH_TEXT(10, PH_FONT_REGULAR));
        int controls_space = SDL_min(controls_width + 2, b.w / 2 - 16);
        fitted_label(u, controls, b.x + b.w - 16 - controls_space, bottom + 10,
                     controls_space, 10, false, u->muted);
    }
}
static void confirmation(ph_workspace *u)
{
    SDL_Rect b = u->rect;
    SDL_SetRenderDrawBlendMode(u->renderer, SDL_BLENDMODE_BLEND);
    rect(u, b, (SDL_Color){0, 0, 0, 110});
    SDL_SetRenderDrawBlendMode(u->renderer, SDL_BLENDMODE_NONE);
    int width = b.w > 500 ? 440 : b.w - 24;
    int height = u->confirm == 11 ? manual_pairing_height(width) : 210;
    SDL_Rect box = {b.x + (b.w - width) / 2, b.y + SDL_max(12, (b.h - height) / 2), width, height};
    card(u, box);
    u->hits_n = 0;
    u->tooltips_n = 0;
    close_button(u, box.x + box.w - 42, box.y + 12, UI_CANCEL);
    if (u->confirm == 13 || u->confirm == 14 || u->confirm == 15) {
        bool sending = u->confirm == 13, queued = u->confirm == 15;
        text(u, queued ? "Remove from the queue?" : sending ? "Cancel sending?" : "Stop receiving?", box.x + 22,
             box.y + 25, box.w - 70, 21, true, u->ink);
        fitted_label(u, u->confirm_file, box.x + 22, box.y + 63, box.w - 44, 13, true, u->ink);
        text(u, queued    ? "It hasn't started yet and won't be sent. You can send it again any time."
                : sending ? "What reached the iPhone is deleted. You can send it again any time."
                          : "What has arrived on this PC is deleted. Files already saved are kept.",
             box.x + 22, box.y + 88, box.w - 44, 13, false, u->muted);
        button(u, (SDL_Rect){box.x + 22, box.y + 153, 164, 34},
               queued ? "Remove" : sending ? "Cancel sending" : "Stop receiving", UI_CONFIRM, 0, true, true);
        return;
    }
    if (u->confirm == 11) {
        manual_pairing(u, box);
        return;
    }
    if (u->confirm >= 7) {
        bool edit = u->confirm == 7 || u->confirm == 10;
        const char *title = u->confirm == 7   ? "Rename device"
                            : u->confirm == 8 ? "Disconnect device?"
                            : u->confirm == 9 ? "Forget device?"
                                              : "Confirm local PIN";
        text(u, title, box.x + 22, box.y + 22, box.w - 70, 21, true, u->ink);
        char description[160] = "";
        if (u->confirm == 10)
            snprintf(description, sizeof description, "Enter %s to approve this device.",
                     u->sessions.pin);
        else
            snprintf(description, sizeof description, "%s",
                     u->confirm == 7   ? "Device name"
                     : u->confirm == 8 ? "End this device’s current connection."
                                       : "Remove this device’s saved connection details.");
        text(u, description, box.x + 22, box.y + 68, box.w - 44, 13, false, u->muted);
        if (edit) {
            SDL_Rect field = {box.x + 22, box.y + 98, box.w - 44, 34};
            entry_box(u, field, u->edit_value, u->confirm == 10 ? "PIN" : "Device name",
                      UI_EDIT_DEVICE);
        }
        button(u, (SDL_Rect){box.x + 22, box.y + 153, 146, 34},
               u->confirm == 7   ? "Save name"
               : u->confirm == 8 ? "Disconnect"
               : u->confirm == 9 ? "Forget device"
                                 : "Confirm PIN",
               UI_CONFIRM, 0, true,
               !edit || (u->confirm == 10 ? strlen(u->edit_value) == 4 : u->edit_value[0] != 0));
        return;
    }
    const char *title = u->confirm == 6   ? "Restart this transfer?"
                        : u->confirm == 1 ? "Clear all clipboard history?"
                        : u->confirm == 2 ? "Clear file history?"
                        : u->confirm == 3 ? "Remove this transfer?"
                        : u->confirm == 4 ? "Forget this device?"
                                          : "Replace connection code?";
    text(u, title, box.x + 22, box.y + 25, box.w - 70, 21, true, u->ink);
    const char *detail =
        u->confirm == 6  ? "The source file has changed. Send the current file from the beginning."
        : u->confirm == 1 ? "Remove all saved clipboard items in this history. The current clipboard will be kept."
        : u->confirm < 4 ? "Remove the selected history records from this PC. Your clipboard and "
                           "files will be kept."
        : u->confirm == 4
            ? "Disconnect this device and require pairing again. Saved files will be kept."
            : "Disconnect the paired device and create a new connection code. Pair again to "
              "reconnect.";
    text(u, detail, box.x + 22, box.y + 69, box.w - 44, 13, false, u->muted);
    if (u->error[0])
        text(u, u->error, box.x + 22, box.y + 115, box.w - 44, 11, true, u->ink);
    action_button(u, (SDL_Rect){box.x + 22, box.y + 153, 164, 34},
                  u->confirm == 6   ? "Restart transfer"
                  : u->confirm < 4  ? "Remove history"
                  : u->confirm == 4 ? "Forget device"
                                    : "New code",
                  UI_CONFIRM, 0, true, true, true,
                  u->confirm < 3 ? PH_ICON_ERASER : u->confirm == 3 ? PH_ICON_TRASH : -1);
}
void ph_workspace_set_send_count(ph_workspace *u, size_t count)
{
    u->send_count = count;
}

static void send_target_page(ph_workspace *u)
{
    SDL_Rect b = u->rect;
    int width = SDL_min(480, b.w - 32);
    int x = b.x + (b.w - width) / 2;
    close_button(u, b.x + b.w - 44, b.y + 10, PH_WORKSPACE_CLOSE);
    int y = text(u, "Send to iPhone", x, b.y + 42, width - 36, 23, true, u->ink) + 6;
    char detail[64];
    snprintf(detail, sizeof detail, "%zu %s selected", u->send_count, u->send_count == 1 ? "file" : "files");
    y = text(u, detail, x, y, width, 12, false, u->muted) + 20;

    SDL_Rect viewport = {x, y, width, SDL_max(0, b.y + b.h - y - 16)};
    SDL_RenderSetClipRect(u->renderer, &viewport);
    bool dark = ph_workspace_dark(u);
    int row = y - u->scroll, phone_number = 0;
    for (int i = 0; i < u->sessions.count; i++) {
        const ph_session_device *device = &u->sessions.devices[i];
        if (!device->companion)
            continue;
        phone_number++;
        SDL_Rect card_box = {x, row, width, 56};
        if (SDL_HasIntersection(&viewport, &card_box)) {
            unsigned same_name = 0;
            for (int j = 0; j < u->sessions.count; j++)
                if (u->sessions.devices[j].companion && !strcmp(u->sessions.devices[j].name, device->name))
                    same_name++;
            char name[144];
            if (same_name > 1)
                snprintf(name, sizeof name, "%s (%d)", device->name, phone_number);
            else
                snprintf(name, sizeof name, "%s", device->name);
            card(u, card_box);
            ph_icon_badge(u->renderer, PH_ICON_PHONE, (SDL_Rect){x + 12, row + 10, 36, 36}, 18, dark);
            fitted_label(u, name, x + 58, row + 9, width - 88, 13, true, u->ink);
            text(u, device->connected ? "Connected" : "Sends when this iPhone connects",
                 x + 58, row + 30, width - 88, 11, false, device->connected ? u->positive : u->muted);
            ph_icon_draw(u->renderer, PH_ICON_CHEVRON,
                         (SDL_Rect){x + width - 24, row + 20, 14, 14}, u->accent_line);
            hit(u, card_box, PH_WORKSPACE_SEND_TO_DEVICE, i, name);
        }
        row += 64;
    }
    if (!phone_number)
        text(u, "Pair an iPhone in Settings to send files.", x, y, width, 12, false, u->muted);
    u->scroll_limit = SDL_max(0, row + u->scroll - y - viewport.h);
    SDL_RenderSetClipRect(u->renderer, NULL);
    settings_scrollbar(u, viewport);
}

void ph_workspace_set_switch_prompt(ph_workspace *u, const char *phone, const char *active)
{
    if (!u)
        return;
    snprintf(u->switch_phone, sizeof u->switch_phone, "%s", phone && *phone ? phone : "iPhone");
    snprintf(u->switch_active, sizeof u->switch_active, "%s",
             active && *active ? active : "the current iPhone");
    u->revision++;
}

/* Another saved iPhone asks to take over while this one shares its screen. */
static void switch_prompt_page(ph_workspace *u)
{
    SDL_Rect b = u->rect;
    int width = SDL_min(420, b.w - 40);
    int x = b.x + (b.w - width) / 2;
    char title[96], detail[128];
    snprintf(title, sizeof title, "Switch to %s?", u->switch_phone);
    snprintf(detail, sizeof detail, "Screen sharing from %s will stop.", u->switch_active);
    close_button(u, b.x + b.w - 44, b.y + 10, PH_WORKSPACE_CLOSE);
    int height = 52 + ph_text_height(title, width, PH_TEXT(23, PH_FONT_MEDIUM)) + 8 +
                 ph_text_height(detail, width, PH_TEXT(13, PH_FONT_REGULAR)) + 24 + 34;
    int y = SDL_max(b.y + 48, b.y + (b.h - height) / 2);
    ph_icon_badge(u->renderer, PH_ICON_PHONE, (SDL_Rect){x, y, 36, 36}, 18, ph_workspace_dark(u));
    y = text(u, title, x, y + 52, width, 23, true, u->ink) + 8;
    y = text(u, detail, x, y, width, 13, false, u->muted) + 24;
    int button_w = SDL_min(150, (width - 12) / 2);
    action_button(u, (SDL_Rect){x, y, button_w, 34}, "Switch", PH_WORKSPACE_SWITCH_ACCEPT, 0, true,
                  true, true, -1);
    action_button(u, (SDL_Rect){x + button_w + 12, y, button_w, 34}, "Not now",
                  PH_WORKSPACE_SWITCH_DECLINE, 0, false, true, true, -1);
}

static void draw_page(ph_workspace *u)
{
    SDL_Rect b = u->rect;
    ph_workspace_view view = u->view;
    u->hits_n = 0;
    u->tooltips_n = 0;
    u->scroll_limit = 0;
    u->detail_scroll_limit = 0;
    u->detail_scroll_box = (SDL_Rect){0};
    SDL_RenderSetClipRect(u->renderer, NULL);
    rect(u, b, view == PH_WORKSPACE_FILES ? u->surface : u->background);
    if (view == PH_WORKSPACE_HOME) {
        SDL_RenderSetClipRect(u->renderer, &b);
        home(u);
        SDL_RenderSetClipRect(u->renderer, NULL);
        if (!u->live.paired)
            settings_scrollbar(u, b);
    } else if (view == PH_WORKSPACE_SETTINGS)
        settings(u);
    else if (view == PH_WORKSPACE_HISTORY)
        history_page(u);
    else if (view == PH_WORKSPACE_FILES)
        files_panel(u, true);
    else if (view == PH_WORKSPACE_SEND_TARGET)
        send_target_page(u);
    else if (view == PH_WORKSPACE_SWITCH_PHONE)
        switch_prompt_page(u);
    else
        clipboard_page(u);
}

void ph_workspace_open_manual_pairing(ph_workspace *u)
{
    if (u)
        u->manual_pairing_pending = true;
}

void ph_workspace_open_pairing(ph_workspace *u)
{
    u->saved_iphones_open = false;
    u->pairing_device_page = 0;
    u->scroll = 0;
    u->focused = (ui_hit){0};
    u->pressed = (ui_hit){0};
    u->revision++;
}

void ph_workspace_draw(ph_workspace *u, SDL_Renderer *renderer, SDL_Rect b, ph_workspace_view view,
                       const ph_workspace_live *live)
{
    if (!u || b.w < 1 || b.h < 1)
        return;
    if (view != u->view) {
        u->tip_visible = false;
        u->hovered_tip[0] = 0;
        u->revision++;
        u->scroll = 0;
        u->date_menu = false;
        u->pressed = (ui_hit){0};
        u->focused = (ui_hit){0};
        u->confirm = 0;
        u->error[0] = 0;
        if (u->editing) {
            SDL_StopTextInput();
            u->editing = false;
        }
    }
    u->renderer = renderer;
    u->rect = b;
    if (live->paired && !u->live.paired) {
        u->saved_iphones_open = false;
        u->pairing_device_page = 0;
        if (u->confirm == 11)
            u->confirm = 0; /* Connect manually has done its job. */
    }
    /* Applied here, after any view change, so switching to the pairing screen keeps it. */
    if (u->manual_pairing_pending && view == PH_WORKSPACE_HOME) {
        u->manual_pairing_pending = false;
        if (!live->paired && live->code[0] && !u->confirm)
            u->confirm = 11;
    }
    u->live = *live;
    u->view = view;
    palette(u);
    draw_page(u);
    if (u->scroll > u->scroll_limit) {
        u->scroll = u->scroll_limit;
        draw_page(u);
    }
    if (u->confirm)
        confirmation(u);
    else if (u->error[0]) {
        SDL_Rect banner = {b.x + 10, b.y + b.h - 66, b.w - 20, 56};
        card(u, banner);
        text(u, u->error, banner.x + 10, banner.y + 10, banner.w - 50, 12, true, u->ink);
        close_button(u, banner.x + banner.w - 34, banner.y + 8, UI_CANCEL);
    }
    int focused = focused_index(u);
    if (focused >= 0) {
        SDL_Rect box = u->hits[focused].box;
        color(u->renderer, u->accent_line);
        SDL_RenderDrawRect(u->renderer, &box);
        if (box.w > 2 && box.h > 2)
            SDL_RenderDrawRect(u->renderer, &(SDL_Rect){box.x + 1, box.y + 1, box.w - 2, box.h - 2});
    }
    if (u->tip_visible && b.w >= 60) {
        int font = PH_TEXT(12, PH_FONT_REGULAR);
        int width = SDL_min(b.w - 16, SDL_min(380, ph_text_width(u->hovered_tip, font) + 20));
        int height = ph_text_height(u->hovered_tip, width - 20, font) + 14;
        int x = SDL_clamp(u->tip_anchor.x, b.x + 8, b.x + b.w - width - 8);
        int y = u->tip_anchor.y + 18;
        if (y + height > b.y + b.h - 6)
            y = u->tip_anchor.y - height - 8;
        y = SDL_max(y, b.y + 6);
        SDL_Rect box = {x, y, width, height};
        SDL_RenderSetClipRect(u->renderer, &b);
        card(u, box);
        ph_text_draw(u->renderer, u->hovered_tip, x + 10, y + 7, width - 20, font, u->ink);
        SDL_RenderSetClipRect(u->renderer, NULL);
    }
}

bool ph_workspace_hover(ph_workspace *u, int x, int y, Uint64 now)
{
    if (!u)
        return false;
    const char *label = "";
    SDL_Point point = {x, y};
    for (int i = u->tooltips_n - 1; i >= 0; i--)
        if (SDL_PointInRect(&point, &u->tooltips[i].box)) {
            label = u->tooltips[i].text;
            break;
        }
    bool visible = u->tip_visible;
    if (strcmp(u->hovered_tip, label)) {
        snprintf(u->hovered_tip, sizeof u->hovered_tip, "%s", label);
        u->tip_anchor = point;
        u->tip_since = now;
    }
    u->tip_visible = label[0] && now - u->tip_since >= 550;
    return u->tip_visible != visible;
}

static void edit_start(ph_workspace *u, const char *value, bool replace)
{
    u->editing = true;
    u->cursor = strlen(value);
    u->anchor = replace ? 0 : u->cursor;
    SDL_StartTextInput();
}

static void edit_stop(ph_workspace *u)
{
    u->editing = false;
    u->cursor = u->anchor = 0;
    SDL_StopTextInput();
}

static void history_save_error(ph_workspace *u)
{
    snprintf(u->error, sizeof u->error, "Could not save history. Check storage and retry.");
}

static void activate(ph_workspace *u, ui_hit h)
{
    int a = h.action;
    bool had_error = u->error[0];
    u->error[0] = 0;
    if (a == PH_WORKSPACE_SEND_TO_DEVICE) {
        if (h.id >= (uint64_t)u->sessions.count || !u->sessions.devices[h.id].companion)
            return;
        const ph_session_device *device = &u->sessions.devices[h.id];
        snprintf(u->device_id, sizeof u->device_id, "%s", device->id);
        queue(u, PH_WORKSPACE_SEND_TO_DEVICE, 0);
        return;
    }
    if (a == UI_CLIP_PHOTO) {
        queue(u, PH_WORKSPACE_CLIP_OPEN, h.id);
        return;
    }
    if (a == UI_STATUS_ROW)
        return; /* status only */
    if (a == PH_WORKSPACE_SAVED_IPHONES || a == UI_PAIRED_HOME) {
        u->saved_iphones_open = a == PH_WORKSPACE_SAVED_IPHONES;
        u->pairing_device_page = 0;
        u->scroll = 0;
        u->focused = (ui_hit){0};
        return;
    }
    if (a == UI_PAIRING_DEVICE_PAGE) {
        u->pairing_device_page = (int)h.id;
        return;
    }
    /* Cancelling asks first. */
    if (a == PH_WORKSPACE_CANCEL_SEND || a == PH_WORKSPACE_CANCEL_RECEIVE || a == PH_WORKSPACE_DEQUEUE) {
        if (!h.id)
            return;
        u->confirm = a == PH_WORKSPACE_CANCEL_SEND ? 13 : a == PH_WORKSPACE_CANCEL_RECEIVE ? 14 : 15;
        u->confirm_id = h.id;
        u->confirm_file[0] = 0;
        for (size_t i = 0; i < ph_history_file_count(u->history); i++) {
            const ph_file_entry *file = ph_history_file(u->history, i);
            if (file->id == h.id) {
                snprintf(u->confirm_file, sizeof u->confirm_file, "%s", file->name);
                break;
            }
        }
        return;
    }
    if (a == UI_CONFIRM && (u->confirm == 13 || u->confirm == 14 || u->confirm == 15)) {
        queue(u, u->confirm == 13 ? PH_WORKSPACE_CANCEL_SEND
                 : u->confirm == 14 ? PH_WORKSPACE_CANCEL_RECEIVE : PH_WORKSPACE_DEQUEUE,
              u->confirm_id);
        u->confirm = 0;
        return;
    }
    if (a == UI_COPY_CODE && u->confirm == 11) {
        SDL_SetClipboardText(ph_tls_fingerprint());
        return;
    }
    if (a == UI_MANUAL_PAIRING) {
        u->confirm = 11;
        return;
    }
    if (a == UI_SECTION_MENU) {
        u->section_menu = !u->section_menu;
        u->scroll = 0;
        return;
    }
    if (a == UI_HELP_GUIDE && h.id < SDL_arraysize(help_guides)) {
        u->expanded_guides ^= 1u << h.id;
        return;
    }
    if (a == UI_SIGN_IN) {
        if (ph_config_set_launch_at_sign_in(!u->launch_at_sign_in))
            u->launch_at_sign_in = !u->launch_at_sign_in;
        else
            snprintf(u->error, sizeof u->error, "Could not change the launch at sign-in setting.");
        return;
    }
    if (a == UI_KEEP_ASPECT) {
        u->keep_aspect = !u->keep_aspect;
        save_preferences(u);
        return;
    }
    if (a >= UI_SECTION && a < UI_SECTION + PH_SETTINGS_COUNT) {
        ph_workspace_open_section(u, a - UI_SECTION);
        if (u->view == PH_WORKSPACE_HOME)
            queue(u, PH_WORKSPACE_SETTINGS_OPEN, 0);
        return;
    }
    if (a == UI_THEME && h.id < 3) {
        if (u->theme != (int)h.id) {
            u->theme = (int)h.id;
            save_preferences(u);
        }
        return;
    }
    if (a >= UI_FILTER && a < UI_FILTER + 3) {
        u->filter = a - UI_FILTER;
        u->scroll = 0;
        u->selected = 0;
        return;
    }
    if (a == UI_RENAME || a == UI_DISCONNECT || a == UI_FORGET || a == UI_SELECT_DEVICE ||
        a == UI_REVIEW || a == UI_REJECT) {
        if (h.id > (uint64_t)u->sessions.count)
            return;
        const ph_session_device *d = h.id ? &u->sessions.devices[h.id - 1] : NULL;
        snprintf(u->device_id, sizeof u->device_id, "%s",
                 a == UI_REVIEW || a == UI_REJECT ? u->sessions.request_id
                 : d                              ? d->id
                                                  : "");
        if (a == UI_SELECT_DEVICE) {
            if (u->live.paired && u->saved_iphones_open) {
                u->saved_iphones_open = false;
                u->focused = (ui_hit){0};
            }
            queue(u, PH_WORKSPACE_DEVICE_SELECT, 0);
            return;
        }
        if (a == UI_REJECT) {
            queue(u, PH_WORKSPACE_PIN_REJECT, 0);
            return;
        }
        u->confirm = a == UI_RENAME ? 7 : a == UI_DISCONNECT ? 8 : a == UI_FORGET ? 9 : 10;
        snprintf(u->edit_value, sizeof u->edit_value, "%s",
                 a == UI_RENAME ? (d ? d->name : u->live.phone) : "");
        if (a == UI_RENAME || a == UI_REVIEW)
            edit_start(u, u->edit_value, a == UI_RENAME);
        return;
    }
    if (a == UI_EDIT_DEVICE) {
        edit_start(u, u->edit_value, false);
        return;
    }
    if (a == UI_SEARCH) {
        edit_start(u, search_field(u), false);
        return;
    }
    if (a == UI_GUIDES || a == UI_SHORTCUTS) {
        u->shortcuts = a == UI_SHORTCUTS;
        u->scroll = 0;
        return;
    }
    if (a == UI_DATE) {
        if (!h.id) {
            u->date_menu = !u->date_menu;
            return;
        }
        u->date_range = (int)h.id - 1;
        u->date_menu = false;
        u->scroll = 0;
        u->selected = 0;
        return;
    }
    if (a == UI_HISTORY) {
        ph_workspace_open_history(u, false);
        queue(u, PH_WORKSPACE_HISTORY_OPEN, 0);
        return;
    }
    if (a == UI_SELECT) {
        ph_workspace_refresh_files(u);
        u->selected = h.id;
        u->detail_scroll = 0;
        if (u->view == PH_WORKSPACE_HOME || u->view == PH_WORKSPACE_FILES)
            queue(u, PH_WORKSPACE_HISTORY_OPEN, 0);
        return;
    }
    if (a == UI_CANCEL) {
        if (u->confirm) {
            u->confirm = 0;
            edit_stop(u);
        } else if (!had_error) {
            u->selected = 0;
        }
        return;
    }
    if (a == PH_WORKSPACE_COPY_ADDRESS || a == PH_WORKSPACE_COPY_CODE) {
        SDL_SetClipboardText(a == PH_WORKSPACE_COPY_ADDRESS ? u->live.address : u->live.code);
        return;
    }
    if (a == UI_CLEAR) {
        u->confirm = u->view == PH_WORKSPACE_CLIPBOARD ? 1 : 2;
        return;
    }
    if (a == UI_CLIP_CHECK) {
        refresh_clipboard_search(u);
        if (!h.id) {
            size_t previous = u->clip_selected_n;
            size_t count = 0;
            for (size_t i = 0; i < ph_history_clip_count(u->history); i++) {
                const ph_clip_entry *item = ph_history_clip(u->history, i);
                if (clipboard_match(u, i, item) && count < SDL_arraysize(u->clip_selected))
                    u->clip_selected[count++] = item->id;
            }
            u->clip_selected_n = previous == count ? 0 : count;
        } else if (clip_checked(u, h.id)) {
            for (size_t i = 0; i < u->clip_selected_n; i++)
                if (u->clip_selected[i] == h.id) {
                    u->clip_selected[i] = u->clip_selected[--u->clip_selected_n];
                    break;
                }
        } else if (u->clip_selected_n < 100)
            u->clip_selected[u->clip_selected_n++] = h.id;
        return;
    }
    if (a == UI_CLIP_REMOVE) {
        if (u->view == PH_WORKSPACE_CLIPBOARD) {
            if (ph_history_remove_clip(u->history, h.id))
                clear_previews(u);
            else
                history_save_error(u);
        } else {
            u->confirm = 3;
        }
        return;
    }
    if (a == UI_CLIP_DELETE) {
        refresh_clipboard_search(u);
        if (!u->clip_selected_n)
            return;
        if (ph_history_remove_clips(u->history, u->clip_selected, u->clip_selected_n)) {
            clear_previews(u);
            u->clip_selected_n = 0;
        } else
            history_save_error(u);
        return;
    }
    if (a == UI_CONFIRM && u->confirm >= 7) {
        queue(u,
              u->confirm == 7   ? PH_WORKSPACE_DEVICE_RENAME
              : u->confirm == 8 ? PH_WORKSPACE_DEVICE_DISCONNECT
              : u->confirm == 9 ? PH_WORKSPACE_DEVICE_FORGET
                                : PH_WORKSPACE_PIN_APPROVE,
              0);
        u->confirm = 0;
        u->editing = false;
        SDL_StopTextInput();
        return;
    }
    if (a == UI_CONFIRM) {
        if (u->confirm == 1) {
            if (!ph_history_clear_clips(u->history)) {
                history_save_error(u);
                return;
            }
            clear_previews(u);
            u->clip_selected_n = 0;
        } else if (u->confirm == 2) {
            if (!ph_history_clear_files(u->history)) {
                history_save_error(u);
                return;
            }
            u->selected = 0;
        } else if (u->confirm == 3) {
            if (!ph_history_remove_file(u->history, u->selected)) {
                history_save_error(u);
                return;
            }
            u->selected = 0;
        } else if (u->confirm == 6)
            queue(u, PH_WORKSPACE_RESTART, u->selected);
        else
            queue(u, u->confirm == 4 ? PH_WORKSPACE_FORGET : PH_WORKSPACE_NEW_CODE, 0);
        u->confirm = 0;
        return;
    }
    if (a == UI_TRAY || a == UI_NOTIFY || a == UI_SYNC || a == UI_TO_PHONE || a == UI_TO_PC) {
        bool clipboard = a == UI_SYNC || a == UI_TO_PHONE || a == UI_TO_PC;
        bool *flag = a == UI_TRAY       ? &u->tray
                     : a == UI_NOTIFY   ? &u->notifications
                     : a == UI_SYNC     ? &u->sync
                     : a == UI_TO_PHONE ? &u->to_phone
                                        : &u->to_pc;
        *flag = !*flag;
        if (!save_preferences(u)) {
            *flag = !*flag;
            if (clipboard)
                u->clipboard_preferences_failed = true;
            snprintf(u->error, sizeof u->error, "%s", clipboard ? clipboard_save_failure
                         : "Could not save this setting. Check local storage.");
        } else if (clipboard) {
            u->clipboard_preferences_failed = false;
        }
        return;
    }
    if (a == PH_WORKSPACE_RESTART) {
        u->confirm = 6;
        return;
    }
    if (a == PH_WORKSPACE_FORGET) {
        u->confirm = 4;
        return;
    }
    if (a == PH_WORKSPACE_NEW_CODE && u->live.paired) {
        u->confirm = 5;
        return;
    }
    if (a == PH_WORKSPACE_CLOSE) {
        u->history_open = false;
        u->editing = false;
        SDL_StopTextInput();
    }
    queue(u, (ph_workspace_action)a, h.id);
}
static void edit_insert(ph_workspace *u, char *field, size_t capacity, const char *value)
{
    size_t length = strlen(value);
    size_t lo = SDL_min(u->anchor, u->cursor);
    size_t hi = SDL_max(u->anchor, u->cursor);
    if (!length || length >= capacity - (strlen(field) - hi + lo) ||
        strcspn(value, "\r\n\t") < length ||
        (u->confirm == 10 && strspn(value, "0123456789") != length))
        return;
    memmove(field + lo + length, field + hi, strlen(field + hi) + 1);
    memcpy(field + lo, value, length);
    u->cursor = u->anchor = lo + length;
    u->scroll = 0;
}

static void edit_key(ph_workspace *u, char *field, size_t capacity, const SDL_KeyboardEvent *key)
{
    SDL_Keycode symbol = key->keysym.sym;
    bool ctrl = (key->keysym.mod & KMOD_CTRL) != 0;
    bool shift = (key->keysym.mod & KMOD_SHIFT) != 0;
    size_t lo = SDL_min(u->anchor, u->cursor), hi = SDL_max(u->anchor, u->cursor);
    if (ctrl && symbol == SDLK_a) {
        u->anchor = 0;
        u->cursor = strlen(field);
    } else if (ctrl && symbol == SDLK_v) {
        char *copy = SDL_GetClipboardText();
        if (copy) {
            edit_insert(u, field, capacity, copy);
            SDL_free(copy);
        }
    } else if (ctrl && (symbol == SDLK_c || symbol == SDLK_x) && hi > lo && u->confirm != 10) {
        char selected[256];
        memcpy(selected, field + lo, hi - lo);
        selected[hi - lo] = 0;
        if (!SDL_SetClipboardText(selected) && symbol == SDLK_x) {
            memmove(field + lo, field + hi, strlen(field + hi) + 1);
            u->cursor = u->anchor = lo;
        }
    } else if (symbol == SDLK_BACKSPACE || symbol == SDLK_DELETE) {
        if (lo == hi) {
            if (symbol == SDLK_BACKSPACE)
                lo = previous_char(field, lo);
            else
                hi = next_char(field, hi);
        }
        memmove(field + lo, field + hi, strlen(field + hi) + 1);
        u->cursor = u->anchor = lo;
        u->scroll = 0;
    } else if (symbol == SDLK_LEFT || symbol == SDLK_RIGHT || symbol == SDLK_HOME ||
               symbol == SDLK_END) {
        if (symbol == SDLK_HOME)
            u->cursor = 0;
        else if (symbol == SDLK_END)
            u->cursor = strlen(field);
        else if (symbol == SDLK_LEFT)
            u->cursor = !shift && lo != hi ? lo : previous_char(field, u->cursor);
        else
            u->cursor = !shift && lo != hi ? hi : next_char(field, u->cursor);
        if (!shift)
            u->anchor = u->cursor;
    } else if (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER) {
        for (int i = 0; u->confirm && i < u->hits_n; i++)
            if (u->hits[i].action == UI_CONFIRM) {
                activate(u, u->hits[i]);
                return;
            }
        edit_stop(u);
    } else if (symbol == SDLK_ESCAPE) {
        if (u->confirm)
            u->confirm = 0;
        edit_stop(u);
    }
}

bool ph_workspace_event(ph_workspace *u, const SDL_Event *event, float content_scale)
{
    if (!u)
        return false;
    bool keyboard = event->type == SDL_KEYDOWN || event->type == SDL_KEYUP;
    SDL_Keycode symbol = keyboard ? event->key.keysym.sym : SDLK_UNKNOWN;
    if (keyboard && symbol == SDLK_UNKNOWN)
        symbol = SDL_GetKeyFromScancode(event->key.keysym.scancode);
    if (u->editing && event->type == SDL_TEXTINPUT) {
        char *field = u->confirm ? u->edit_value : search_field(u);
        size_t capacity = u->confirm == 10 ? 5 : u->confirm ? sizeof u->edit_value : sizeof u->search;
        edit_insert(u, field, capacity, event->text.text);
        return true;
    }
    if (keyboard && symbol == SDLK_TAB && u->hits_n &&
        (!u->live.mirroring || u->live.modal || u->focused.action ||
         (event->key.keysym.mod & KMOD_CTRL))) {
        if (event->type == SDL_KEYDOWN) {
            if (u->editing)
                edit_stop(u);
            int index = focused_index(u);
            int step = (event->key.keysym.mod & KMOD_SHIFT) ? -1 : 1;
            if (index < 0)
                index = step == 1 ? 0 : u->hits_n - 1;
            else
                index = (index + step + u->hits_n) % u->hits_n;
            u->focused = u->hits[index];
        }
        return true;
    }
    if (u->editing && keyboard) {
        char *field = u->confirm ? u->edit_value : search_field(u);
        size_t capacity = u->confirm == 10 ? 5 : u->confirm ? sizeof u->edit_value : sizeof u->search;
        if (event->type == SDL_KEYDOWN)
            edit_key(u, field, capacity, &event->key);
        return true;
    }
    if (event->type == SDL_KEYDOWN && symbol == SDLK_ESCAPE && !u->confirm &&
        u->view == PH_WORKSPACE_HOME && u->saved_iphones_open) {
        activate(u, (ui_hit){.action = UI_PAIRED_HOME});
        return true;
    }
    if (event->type == SDL_KEYDOWN && symbol == SDLK_ESCAPE &&
        (u->confirm || u->date_menu || u->history_open || u->view == PH_WORKSPACE_SETTINGS ||
         u->view == PH_WORKSPACE_CLIPBOARD || u->view == PH_WORKSPACE_SEND_TARGET ||
         u->view == PH_WORKSPACE_SWITCH_PHONE || u->focused.action)) {
        if (u->confirm)
            u->confirm = 0;
        else if (u->date_menu)
            u->date_menu = false;
        else if (u->view != PH_WORKSPACE_HOME) {
            u->history_open = false;
            queue(u, PH_WORKSPACE_CLOSE, 0);
        }
        u->focused = (ui_hit){0};
        return true;
    }
    if (keyboard && (symbol == SDLK_RETURN || symbol == SDLK_KP_ENTER || symbol == SDLK_SPACE) &&
        u->focused.action) {
        int index = focused_index(u);
        if (event->type == SDL_KEYDOWN && !event->key.repeat && index >= 0)
            activate(u, u->hits[index]);
        return true;
    }
    if (event->type == SDL_KEYDOWN && !u->confirm && (!u->live.mirroring || u->live.modal ||
                                                     u->focused.action)) {
        if (symbol == SDLK_PAGEUP || symbol == SDLK_PAGEDOWN) {
            int direction = symbol == SDLK_PAGEUP ? -1 : 1;
            u->scroll = SDL_clamp(u->scroll + direction * 230, 0, u->scroll_limit);
            return true;
        }
        if (symbol == SDLK_HOME || symbol == SDLK_END) {
            u->scroll = symbol == SDLK_HOME ? 0 : u->scroll_limit;
            return true;
        }
    }
    int x = 0, y = 0;
    if (event->type == SDL_MOUSEWHEEL) {
#if SDL_VERSION_ATLEAST(2, 26, 0)
        x = event->wheel.mouseX;
        y = event->wheel.mouseY;
#else
        SDL_GetMouseState(&x, &y);
#endif
        x = ph_display_point(x, content_scale);
        y = ph_display_point(y, content_scale);
        if (!SDL_PointInRect(&(SDL_Point){x, y}, &u->rect))
            return false;
        int amount = SDL_clamp(event->wheel.y, -20, 20);
        if (event->wheel.direction == SDL_MOUSEWHEEL_FLIPPED)
            amount = -amount;
        if (!u->confirm) {
            if (SDL_PointInRect(&(SDL_Point){x, y}, &u->detail_scroll_box))
                u->detail_scroll = SDL_clamp(u->detail_scroll - amount * 42, 0, u->detail_scroll_limit);
            else
                u->scroll = SDL_clamp(u->scroll - amount * 42, 0, u->scroll_limit);
        }
        return true;
    }
    if (event->type == SDL_MOUSEMOTION) {
        x = event->motion.x;
        y = event->motion.y;
    } else if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP) {
        x = event->button.x;
        y = event->button.y;
    } else {
        return false;
    }
    bool inside = SDL_PointInRect(&(SDL_Point){x, y}, &u->rect);
    if (!inside && event->type == SDL_MOUSEBUTTONDOWN) {
        u->focused = (ui_hit){0};
        if (u->editing)
            edit_stop(u);
    }
    if (!inside && event->type == SDL_MOUSEBUTTONUP) {
        bool pressed = u->pressed.action != 0;
        u->pressed = (ui_hit){0};
        return pressed;
    }
    if (!inside)
        return false;
    /* A clipboard photo pressed and moved: dragged out, to any folder or app. */
    if (event->type == SDL_MOUSEMOTION && u->pressed.action == UI_CLIP_PHOTO &&
        (event->motion.state & SDL_BUTTON_LMASK) && (abs(x - u->press_x) > 6 || abs(y - u->press_y) > 6)) {
        queue(u, PH_WORKSPACE_CLIP_DRAG, u->pressed.id);
        u->pressed = (ui_hit){0};
        return true;
    }
    if (event->type != SDL_MOUSEMOTION && event->button.button != SDL_BUTTON_LEFT)
        return true;
    for (int i = u->hits_n - 1; event->type != SDL_MOUSEMOTION && i >= 0; i--) {
        const ui_hit *target = &u->hits[i];
        if (!SDL_PointInRect(&(SDL_Point){x, y}, &target->box))
            continue;
        if (event->type == SDL_MOUSEBUTTONDOWN) {
            if (u->editing && target->action != UI_SEARCH && target->action != UI_EDIT_DEVICE)
                edit_stop(u);
            u->pressed = *target;
            u->press_x = x;
            u->press_y = y;
        } else {
            if (same_hit(&u->pressed, target) && SDL_RectEquals(&u->pressed.box, &target->box))
                activate(u, *target);
            u->pressed = (ui_hit){0};
        }
        return true;
    }
    if (event->type == SDL_MOUSEBUTTONDOWN || event->type == SDL_MOUSEBUTTONUP)
        u->pressed = (ui_hit){0};
    return true;
}

bool ph_workspace_owns_keyboard(const ph_workspace *u)
{
    return u && (u->editing || u->confirm || u->focused.action);
}

int ph_workspace_accessible_count(const ph_workspace *u)
{
    return u ? u->hits_n : 0;
}

bool ph_workspace_accessible_control(const ph_workspace *u, int index, ph_workspace_control *out)
{
    if (!u || index < 0 || index >= u->hits_n)
        return false;
    const ui_hit *h = &u->hits[index];
    *out = (ph_workspace_control){.bounds = h->box, .action = h->action, .item = h->id,
                                  .revision = h->revision, .focused = focused_index(u) == index};
    snprintf(out->name, sizeof out->name, "%s", h->name);
    out->static_text = h->action == UI_STATUS_ROW;
    out->editable = h->action == UI_SEARCH || h->action == UI_EDIT_DEVICE;
    out->sensitive = h->action == UI_EDIT_DEVICE && u->confirm == 10;
    if (out->editable && !out->sensitive)
        snprintf(out->value, sizeof out->value, "%s",
                 h->action == UI_SEARCH && u->view == PH_WORKSPACE_CLIPBOARD ? u->clip_search
                 : h->action == UI_SEARCH ? u->search : u->edit_value);
    if (out->editable)
        out->text_cursor = u->editing && out->focused ? SDL_min(u->cursor, strlen(out->value))
                                                     : strlen(out->value);
    size_t length = strlen(h->name);
    const char *suffix = length > 6 ? h->name + length - 6 : h->name;
    bool on = length >= 4 && !strcmp(h->name + length - 4, "(on)");
    out->toggle = on || !strcmp(suffix, " (off)") || (h->action == UI_CLIP_CHECK && h->id);
    out->checked = on || (h->action == UI_CLIP_CHECK && h->id && clip_checked(u, h->id));
    if (h->action == PH_WORKSPACE_COPY_ADDRESS)
        snprintf(out->value, sizeof out->value, "%s", u->live.address);
    else if (h->action == PH_WORKSPACE_COPY_CODE)
        snprintf(out->value, sizeof out->value, "%s", u->live.code);
    else if (h->action == UI_COPY_CODE && u->confirm == 11)
        snprintf(out->value, sizeof out->value, "%s", ph_tls_fingerprint());
    else if (h->action == UI_SYNC && u->clipboard_preferences_failed)
        snprintf(out->value, sizeof out->value, "%s", clipboard_save_failure);
    return true;
}

bool ph_workspace_accessible_invoke(ph_workspace *u, const ph_workspace_control *control,
                                    bool focus_only, const char *value)
{
    if (!u || !control || control->static_text || control->disabled)
        return false;
    for (int i = 0; i < u->hits_n; i++) {
        const ui_hit *h = &u->hits[i];
        if (h->action != control->action || h->id != control->item ||
            h->revision != control->revision || strcmp(h->name, control->name))
            continue;
        u->focused = *h;
        if (value && control->editable && !control->sensitive) {
            char *field = h->action == UI_SEARCH ? search_field(u) : u->edit_value;
            size_t capacity = h->action == UI_SEARCH ? sizeof u->search : sizeof u->edit_value;
            edit_start(u, field, true);
            if (!value[0])
                field[0] = 0;
            else
                edit_insert(u, field, capacity, value);
            if (!field[0])
                u->cursor = u->anchor = 0;
        } else if (!focus_only) {
            activate(u, *h);
        } else if (u->editing) {
            edit_stop(u);
        }
        return true;
    }
    return false;
}

ph_workspace_action ph_workspace_take_action(ph_workspace *u, uint64_t *id)
{
    if (!u)
        return PH_WORKSPACE_NONE;
    ph_workspace_action a = u->action;
    u->action = PH_WORKSPACE_NONE;
    if (id)
        *id = u->action_id;
    return a;
}
bool ph_workspace_confirm_target(ph_workspace *u, int *x, int *y)
{
    for (int i = 0; u && u->confirm && i < u->hits_n; i++)
        if (u->hits[i].action == UI_CONFIRM) {
            *x = u->hits[i].box.x + u->hits[i].box.w / 2;
            *y = u->hits[i].box.y + u->hits[i].box.h / 2;
            return true;
        }
    return false;
}

bool ph_workspace_target(ph_workspace *u, ph_workspace_action action, int *x, int *y)
{
    if (!u)
        return false;
    int key = action == PH_WORKSPACE_HISTORY_OPEN  ? UI_HISTORY
              : action == PH_WORKSPACE_DEVICE_SELECT ? UI_SELECT_DEVICE
                                                     : (int)action;
    for (int i = 0; i < u->hits_n; i++)
        if (u->hits[i].action == key) {
            *x = u->hits[i].box.x + u->hits[i].box.w / 2;
            *y = u->hits[i].box.y + u->hits[i].box.h / 2;
            return true;
        }
    return false;
}
