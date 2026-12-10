#ifndef PORTHOLE_UI_WORKSPACE_H
#define PORTHOLE_UI_WORKSPACE_H
#include <SDL.h>
#include "core/metrics.h"
#include "files/history.h"
#include "files/origin.h"
#include "session/check.h"
#include "session/devices.h"

typedef struct ph_workspace ph_workspace;
#define PH_WORKSPACE_MAX_CONTROLS 512
typedef enum ph_workspace_view {
    PH_WORKSPACE_HOME,
    PH_WORKSPACE_SETTINGS,
    PH_WORKSPACE_HISTORY,
    PH_WORKSPACE_CLIPBOARD,
    PH_WORKSPACE_FILES,
    PH_WORKSPACE_SEND_TARGET,
    PH_WORKSPACE_SWITCH_PHONE /* another saved iPhone asks to take over screen sharing */
} ph_workspace_view;
enum { PH_SETTINGS_CONTROLS = 2, PH_SETTINGS_HELP = 5, PH_SETTINGS_DEVICES = 7,
       PH_SETTINGS_ABOUT, PH_SETTINGS_COUNT };
typedef enum ph_workspace_action {
    PH_WORKSPACE_NONE,
    PH_WORKSPACE_CLOSE,
    PH_WORKSPACE_SETTINGS_OPEN,
    PH_WORKSPACE_SETUP,
    PH_WORKSPACE_SEND_FILES,
    PH_WORKSPACE_FOLDER,
    PH_WORKSPACE_NEW_CODE,
    PH_WORKSPACE_CONTROLS,
    PH_WORKSPACE_FEED,
    PH_WORKSPACE_CTRL_COMMAND,
    PH_WORKSPACE_MEDIA,
    PH_WORKSPACE_RELEASE,
    PH_WORKSPACE_POINTER,
    PH_WORKSPACE_TOOLBAR,
    PH_WORKSPACE_PHONE_SHORTCUT, /* item: the sidebar button's SDL scancode */
    PH_WORKSPACE_SOUND,
    PH_WORKSPACE_VOLUME_UP,
    PH_WORKSPACE_VOLUME_DOWN,
    PH_WORKSPACE_CAPTURE,
    PH_WORKSPACE_RECORD,
    PH_WORKSPACE_FULLSCREEN,
    PH_WORKSPACE_FORGET,
    PH_WORKSPACE_DISCONNECT,
    PH_WORKSPACE_CLIP_COPY,
    PH_WORKSPACE_CLIP_SEND,
    PH_WORKSPACE_LOCATE,
    PH_WORKSPACE_REVEAL,
    PH_WORKSPACE_STATS,
    PH_WORKSPACE_HISTORY_OPEN,
    PH_WORKSPACE_CLIPBOARD_OPEN,
    PH_WORKSPACE_COPY_ADDRESS,
    PH_WORKSPACE_COPY_CODE,
    PH_WORKSPACE_HIDE,
    PH_WORKSPACE_QUIT,
    PH_WORKSPACE_RETRY,
    PH_WORKSPACE_RESTART,
    PH_WORKSPACE_DEVICE_SELECT,
    PH_WORKSPACE_DEVICE_RENAME,
    PH_WORKSPACE_DEVICE_DISCONNECT,
    PH_WORKSPACE_DEVICE_FORGET,
    PH_WORKSPACE_PIN_APPROVE,
    PH_WORKSPACE_PIN_REJECT,
    PH_WORKSPACE_PIN_REQUIRED,
    PH_WORKSPACE_CANCEL_SEND,
    PH_WORKSPACE_CAPTURES,
    PH_WORKSPACE_CLEAR_ALL_CLIPBOARD,
    PH_WORKSPACE_ADD_PHONE,
    PH_WORKSPACE_RETRY_PAIRING,
    PH_WORKSPACE_ALWAYS_ON_TOP,
    PH_WORKSPACE_SOUND_MODE, /* item: 0 PC, 1 Both, 2 iPhone */
    PH_WORKSPACE_CANCEL_RECEIVE, /* stop the batch arriving from the iPhone */
    PH_WORKSPACE_DEQUEUE, /* id: a file to the iPhone that hasn't started; it won't be sent */
    PH_WORKSPACE_CLIP_OPEN, /* id: open a clipboard photo full size */
    PH_WORKSPACE_CLIP_DRAG, /* id: a clipboard photo is being dragged out, to a folder or app */
    PH_WORKSPACE_OPEN_FILE, /* id: open a File history entry in the app Windows uses for it */
    PH_WORKSPACE_CHECK_AGAIN, /* Connection check: probe both file directions now */
    PH_WORKSPACE_COPY_DIAGNOSTICS, /* Connection check: copy the allowlisted report */
    PH_WORKSPACE_SEND_TO_DEVICE,
    PH_WORKSPACE_CANCEL_DEVICE_SEND,
    PH_WORKSPACE_SAVED_IPHONES,
    PH_WORKSPACE_SWITCH_ACCEPT,
    PH_WORKSPACE_SWITCH_DECLINE
} ph_workspace_action;
typedef struct ph_workspace_live {
    char bluetooth_peer[128];
    bool paired, connected, mirroring, controls, paused, feed, toolbar, ctrl_command, media_keys,
        release_blur, relative, sound, recording;
    int sound_mode; /* where the iPhone's sound plays: 0 iPhone, 1 Both, 2 PC */
    bool waiting_for_phone;
    bool share_checked, share_available, clipboard_available, modal;
    ph_origin_start_status pairing_status;
    bool always_on_top, controls_connected, phone_controls_managed, phone_controls_allowed,
         phone_controls_verified,
        phone_controls_screen_only;
    ph_metrics_snapshot metrics;
    char pc[64], phone[128], address[96], code[40], folder[128], detail[256], active_file[128];
    char incoming_file[128];
    uint64_t incoming_bytes, incoming_size;
    uint64_t sending_id, receiving_id; /* active history rows, zero when unavailable */
    int percent, receiving_done, receiving_total, volume;
    unsigned unread_files;
    ph_check_snapshot check;
} ph_workspace_live;

typedef struct ph_workspace_control {
    SDL_Rect bounds;
    int action;
    uint64_t item, revision;
    char name[96];
    char value[768];
    size_t text_cursor;
    bool editable, toggle, checked, focused, sensitive, disabled, static_text, window_action;
} ph_workspace_control;

int ph_workspace_accessible_count(const ph_workspace *ui);
bool ph_workspace_accessible_control(const ph_workspace *ui, int index, ph_workspace_control *out);
bool ph_workspace_accessible_invoke(ph_workspace *ui, const ph_workspace_control *control,
                                    bool focus_only, const char *value);

ph_workspace *ph_workspace_create(void);
void ph_workspace_destroy(ph_workspace *ui);
void ph_workspace_set_history(ph_workspace *ui, ph_history *history);
void ph_workspace_open_pairing(ph_workspace *ui);
/* Shows the Connect manually dialog the next time the pairing screen is drawn. */
void ph_workspace_open_manual_pairing(ph_workspace *ui);
/* The switch prompt's iPhones: phone asks to take over from active. */
void ph_workspace_set_switch_prompt(ph_workspace *ui, const char *phone, const char *active);
void ph_workspace_draw(ph_workspace *ui, SDL_Renderer *renderer, SDL_Rect rect,
                       ph_workspace_view view, const ph_workspace_live *live);
bool ph_workspace_hover(ph_workspace *ui, int x, int y, Uint64 now);
/* Handles only the rendered local region; never injects phone input. */
bool ph_workspace_event(ph_workspace *ui, const SDL_Event *event, float content_scale);
bool ph_workspace_owns_keyboard(const ph_workspace *ui);
ph_workspace_action ph_workspace_take_action(ph_workspace *ui, uint64_t *item);
bool ph_workspace_dark(ph_workspace *ui);
bool ph_workspace_tray(const ph_workspace *ui);
bool ph_workspace_notifications(const ph_workspace *ui);
bool ph_workspace_keep_aspect(const ph_workspace *ui);
bool ph_workspace_clip_send(const ph_workspace *ui);
bool ph_workspace_clip_receive(const ph_workspace *ui);
int ph_workspace_current_section(const ph_workspace *ui);
void ph_workspace_refresh_files(ph_workspace *ui);
bool ph_workspace_set_sessions(ph_workspace *ui, const ph_session_state *sessions);
const char *ph_workspace_device(const ph_workspace *ui);
const char *ph_workspace_value(const ph_workspace *ui);
void ph_workspace_open_section(ph_workspace *ui, int section);
void ph_workspace_open_history(ph_workspace *ui, bool received);
bool ph_workspace_received_list_visible(const ph_workspace *ui);
void ph_workspace_set_send_count(ph_workspace *ui, size_t count);
bool ph_workspace_target(ph_workspace *ui, ph_workspace_action action, int *x, int *y);
/* The confirm button of the question showing now (Cancel sending?, …). */
bool ph_workspace_confirm_target(ph_workspace *u, int *x, int *y);

#endif
