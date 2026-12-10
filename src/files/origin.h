#ifndef PORTHOLE_FILES_ORIGIN_H
#define PORTHOLE_FILES_ORIGIN_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "files/picture_hash.h"
#include "files/pull.h"
#include "control/connection_policy.h"

/* The phone app connects here and answers a picture hash with the original file. */
#define PH_PULL_PORT 47731
/* A long 4K video can be several gigabytes. */
#define PH_PULL_MAX_BYTES PH_TRANSFER_MAX_BYTES

typedef struct ph_origin ph_origin;

typedef enum ph_origin_result {
    PH_ORIGIN_IDLE = 0,
    PH_ORIGIN_PENDING,
    PH_ORIGIN_FILE,
    PH_ORIGIN_MISS,
    PH_ORIGIN_PHOTO_ACCESS_REQUIRED,
    PH_ORIGIN_PHOTO_LIBRARY_PREPARING,
    PH_ORIGIN_VIDEO_LIBRARY_PREPARING,
    PH_ORIGIN_VIDEO_PREVIEW_UNAVAILABLE,
    PH_ORIGIN_PHOTO_MATCH_TIMEOUT,
    PH_ORIGIN_PHOTO_LIBRARY_UPDATED,
    PH_ORIGIN_ORIGINAL_UNAVAILABLE,
    PH_ORIGIN_TRANSFER_FAILED
} ph_origin_result;

typedef enum ph_origin_start_status {
    PH_ORIGIN_START_OK,
    PH_ORIGIN_START_IDENTITY,
    PH_ORIGIN_START_LISTENER,
    PH_ORIGIN_START_FAILED
} ph_origin_start_status;

/* Listens on the LAN. hint receives the address and any active pairing code.
 * On failure returns NULL and optionally reports why. */
ph_origin *ph_origin_start(char *hint, size_t hint_len, ph_origin_start_status *status);
void ph_origin_stop(ph_origin *origin);

/* Replaces the pairing code, drops the connected phone, and rewrites hint. */
bool ph_origin_renew(ph_origin *origin, char *hint, size_t hint_len);
bool ph_origin_refresh_address(ph_origin *origin, char *hint, size_t hint_len);
bool ph_origin_add_phone(ph_origin *origin, char *hint, size_t hint_len);
bool ph_origin_choose_phone(ph_origin *origin, const char *id);
typedef enum ph_origin_phone_choice {
    PH_ORIGIN_PHONE_UNAVAILABLE,
    PH_ORIGIN_PHONE_SELECTED,
    PH_ORIGIN_PHONE_CHANGED,
    PH_ORIGIN_PHONE_BUSY
} ph_origin_phone_choice;
/* An Explorer send can select another saved phone only while the current one is idle. */
ph_origin_phone_choice ph_origin_choose_phone_for_send(ph_origin *origin, const char *id, bool idle);
bool ph_origin_rename_phone(ph_origin *origin, const char *id, const char *name);
/* Another saved iPhone asks to become the active one while the selected one is
 * sharing its screen or receiving a file. True while it waits for an answer;
 * serial tells one request from the next. Without a request, a saved iPhone that
 * asks becomes the active one at once. */
bool ph_origin_switch_request(ph_origin *origin, unsigned *serial, char *name, size_t len);
void ph_origin_answer_switch(ph_origin *origin, unsigned serial, bool accept);
/* Changes whenever another iPhone is selected, here or by such a request. */
unsigned ph_origin_selection_serial(ph_origin *origin);
bool ph_origin_remove_saved_phone(ph_origin *origin, const char *id);
bool ph_origin_selected_id(ph_origin *origin, char id[65]);
/* Copies the selected pairing and its current generation under the same lock. */
unsigned ph_origin_selected_snapshot(ph_origin *origin, char id[65]);
bool ph_origin_companion_connected(ph_origin *origin);
unsigned ph_origin_generation(ph_origin *origin, const char *ticket);
unsigned ph_origin_inbox_generation(ph_origin *origin, const char *ticket);
void ph_origin_screen_live(ph_origin *origin, unsigned generation, bool live);
struct ph_session_state;
void ph_origin_sessions(ph_origin *origin, struct ph_session_state *state);

/* Drops the connected phone but keeps the pairing code. */
bool ph_origin_authorize(ph_origin *origin, const char *ticket);
bool ph_origin_verifying_controls(ph_origin *origin);
bool ph_origin_issue_control_proof(ph_origin *origin, const char code[17]);
bool ph_origin_control_proof_current(ph_origin *origin, const char code[17]);
bool ph_origin_controls_verified(ph_origin *origin);
/* A short, non-secret tag for the current pairing (16 hex digits), so the PC
 * can remember which Bluetooth device this paired iPhone verified. */
bool ph_origin_pairing_tag(ph_origin *origin, char out[17]);
/* Marks controls verified without the typed code: only for the Bluetooth
 * device this same pairing verified before. False while not paired, while
 * controls are off on the phone, or while a verification is in progress. */
bool ph_origin_trust_controls(ph_origin *origin);
void ph_origin_reset_control_verification(ph_origin *origin);
/* Any saved phone's file ticket (its upload grant). Returns the current pairing
 * generation for the selected phone, PH_ORIGIN_INBOX_OTHER for another saved
 * phone, and 0 when no saved phone owns it; id receives that phone's id. */
#define PH_ORIGIN_INBOX_OTHER 0xffffffffu
unsigned ph_origin_inbox_phone(ph_origin *origin, const char *ticket, char id[65]);
bool ph_origin_saved_phone_name(ph_origin *origin, const char *id, char *out, size_t len);
/* A stable opaque namespace for durable inbox records on this pairing. */
bool ph_origin_receive_profile(ph_origin *origin, const char *ticket, char out[65]);
/* Commits a revoke by the owner of a file grant. An empty hint means another
 * saved phone was revoked while the selected phone was unchanged. */
bool ph_origin_revoke_inbox(ph_origin *origin, const char *ticket, char name[64], char hint[96]);
void ph_origin_forget(ph_origin *origin);

/* Queues a regular file for the connected or saved iPhone. */
bool ph_origin_put_file(ph_origin *origin, const char *path);
/* NULL on success, or a message explaining why the file could not be queued. */
const char *ph_origin_queue_file(ph_origin *origin, const char *path);
const char *ph_origin_queue_file_for_phone(ph_origin *origin, const char *path, const char *id);
bool ph_origin_restart_file(ph_origin *origin, const char *path);
bool ph_origin_active_send(ph_origin *origin, const char *phone_id, char transfer_id[33]);
bool ph_origin_cancel_active_send(ph_origin *origin, const char *phone_id, const char *transfer_id);
/* Takes a file that hasn't started yet out of the queue; false if it isn't there. */
bool ph_origin_cancel_queued(ph_origin *origin, uint64_t history_id, const char *transfer_id);

typedef struct ph_origin_send {
    uint64_t history_id, bytes, confirmed;
    char path[1024], name[96], id[33], digest[65], resume_key[80];
    char phone[65];
} ph_origin_send;

typedef enum ph_origin_send_state {
    PH_SEND_NONE,
    PH_SEND_STORED,
    PH_SEND_FAILED,
    PH_SEND_CANCELED,
    PH_SEND_CHANGED,
    PH_SEND_QUEUED,
    PH_SEND_ACTIVE
} ph_origin_send_state;

/* Retry uses the same transfer identity and wire filename even when Locate
 * selected a different path. Restart intentionally uses a fresh wire ID. */
bool ph_origin_retry_file(ph_origin *origin, const ph_origin_send *previous, bool restart);
bool ph_origin_retry_file_for_phone(ph_origin *origin, const ph_origin_send *previous, bool restart,
                                    const char *id);
/* The iPhone now linked takes files and continues interrupted ones. */
bool ph_origin_resume_ready(ph_origin *origin);
ph_origin_send_state ph_origin_take_send(ph_origin *origin, ph_origin_send *send);

/* True while a file is queued or still moving. name receives the file name. */
bool ph_origin_push_busy(ph_origin *origin, char *name, size_t name_len);
bool ph_origin_push_waiting(ph_origin *origin);

/* How much of the file moving now has gone, 0 to 100; -1 when nothing is moving. */
int ph_origin_push_percent(ph_origin *origin);

/* 0 none, 1 sent, 2 failed, 3 cancelled. name receives the file name. */
int ph_origin_take_push_path(ph_origin *origin, char *path, size_t path_len);
int ph_origin_take_push(ph_origin *origin, char *name, size_t name_len);

/* Asks the connected phone. thumb is PH_PICTURE_THUMB squared luma cells or NULL;
 * detail is PH_PICTURE_DETAIL squared cells of the same picture, or NULL. It is sent
 * as a fifth PULL field, which phones before 2.5 refuse.
 * False when no phone is connected. */
/* The whole phone screen under a drag, for a picture whose edges cannot be seen,
 * such as a black screenshot on Photos' black. The phone places each library item
 * on it the way Photos shows one item, fitted to the screen. Phones from 2.6. */
typedef struct ph_origin_screen {
    double aspect;
    uint8_t thumb[PH_PICTURE_THUMB * PH_PICTURE_THUMB];
    uint8_t detail[PH_PICTURE_DETAIL * PH_PICTURE_DETAIL];
} ph_origin_screen;

bool ph_origin_ask(ph_origin *origin, uint64_t hash, double aspect, const uint8_t *thumb,
                   const uint8_t *detail, const ph_origin_screen *screen, const char *dir);

/* The name this PC is listed under in the iPhone app (the computer's host name). */
void ph_origin_pc_name(char *out, size_t len);

/* False once a phone has used the pairing code. The digits stay accepted for that
 * phone and stay off the screen until New code. */
bool ph_origin_code_expired(ph_origin *origin);
bool ph_origin_code_open(ph_origin *origin);
/* The name the phone sent for itself. Empty until it does. */
void ph_origin_phone_name(ph_origin *origin, char *out, size_t len);

/* IPv4 address of the phone that last gave the right code, kept after it disconnects. */
bool ph_origin_remember_verified_phone_name(ph_origin *origin, const char *name);
bool ph_origin_peer(ph_origin *origin, char *address, size_t len);
/* The connected iPhone's Wi-Fi IPv4 address, as it reports it (WIFI line); false
 * before it does, or for iPhones that don't. */
bool ph_origin_phone_wifi_address(ph_origin *origin, char *address, size_t len);
/* The phone's name from its own network host name (core/mdns_name.h): fills
 * in a paired phone known only as "iPhone", as the Bluetooth name does. */
bool ph_origin_remember_network_phone_name(ph_origin *origin, const char *name);

/* One result for the latest ask. FILE writes the received path. */
void ph_origin_cancel_pull(ph_origin *origin);
ph_origin_result ph_origin_take(ph_origin *origin, char *path, size_t path_len);

/* Clipboard on the paired link. The PC starts with both permissions off.
 * kind is 'T' (UTF-8) or 'P' (PNG). A consent or link change invalidates the
 * generation and pending work. The caller frees data returned by take. */
#define PH_ORIGIN_CLIP_SENT 1u
#define PH_ORIGIN_CLIP_GOT 2u
#define PH_ORIGIN_CLIP_READY 4u

void ph_origin_clip_permissions(ph_origin *origin, bool send, bool receive);
bool ph_origin_clip_current(ph_origin *origin, uint64_t generation);
bool ph_origin_put_clip(ph_origin *origin, uint64_t generation, char kind, const void *data, size_t len);
bool ph_origin_take_clip(ph_origin *origin, uint64_t generation, char *kind, void **data, size_t *len);
/* SENT and GOT are consumed by this call. READY describes the current authenticated session. */
unsigned ph_origin_clip_flags(ph_origin *origin, uint64_t *generation);

/* Asks the connected phone to send its pasteboard. Phones that do not know CLIP? ignore it.
 * waiting is true until that answer is taken, or for about two seconds. */
bool ph_origin_ask_clip(ph_origin *origin);
bool ph_origin_clip_waiting(ph_origin *origin);

/* Connection check (session/check.h). capable: the connected phone said CHECK 1.
 * context changes with the selected pairing and with every new connection, so
 * the app can discard answers that belong to another. ask_check queues
 * "CHECK? <id> <dirs>"; take_check hands back the latest "CHECK ..." answer. */
bool ph_origin_check_capable(ph_origin *origin);
uint64_t ph_origin_check_context(ph_origin *origin);
bool ph_origin_ask_check(ph_origin *origin, const char *id, const char *dirs);
bool ph_origin_take_check(ph_origin *origin, char *line, size_t capacity);

/* Phone preferences negotiated over the authenticated photo/file connection. */
ph_control_policy ph_origin_control_policy(ph_origin *origin);
ph_control_policy ph_origin_broadcast_control_policy(ph_origin *origin);
/* Where the phone's sound plays while it shares its screen. Chosen on either
 * device and kept the same on both. */
typedef enum ph_sound_mode {
    PH_SOUND_IPHONE = 0, /* the phone only */
    PH_SOUND_BOTH = 1,   /* the phone, and this PC from screen sharing */
    PH_SOUND_PC = 2      /* this PC only, from screen sharing; the phone keeps its volume at zero */
} ph_sound_mode;
const char *ph_sound_mode_name(int mode);
int ph_sound_mode_parse(const char *word);
/* The current choice, or -1 before a phone has said (older phones never do). */
int ph_origin_sound_mode(ph_origin *origin);
/* Bumped each time the phone reports its choice, so the PC can follow it. */
unsigned ph_origin_sound_serial(ph_origin *origin);
/* Volume button presses on the phone since the last call (positive is
 * louder). Phones send them while sharing with their sound on this PC. */
int ph_origin_take_volume_steps(ph_origin *origin);
/* Chosen on the PC. The phone follows when it next hears from the PC, and a
 * phone that reconnects takes the PC's choice. */
void ph_origin_set_sound_mode(ph_origin *origin, int mode);

#endif
