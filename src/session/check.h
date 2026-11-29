#ifndef PORTHOLE_SESSION_CHECK_H
#define PORTHOLE_SESSION_CHECK_H

/* Connection check: a typed snapshot of what this PC knows about the selected
 * iPhone, mapped to four rows (Phone paired, Screen frames, Bluetooth controls,
 * File transfers) with at most one next step each. The diagnostics report is
 * built only from the snapshot's enums and numbers, so names, addresses,
 * codes, keys, tickets, file names and paths can never reach it.
 *
 * "Check again" runs a zero-file probe over the authenticated companion link:
 *   PC     -> iPhone  "CHECK? <id> <R|S|RS>"   (R: iPhone receives, S: iPhone sends)
 *   iPhone -> PC      "CHECK <id> RECEIVE <word> SEND <word>"
 * The iPhone states support with "CHECK 1" after it connects. For S it opens the
 * PC's inbox with its file ticket and says "PROBE 1 <id>" instead of a batch;
 * the inbox answers "READY <id>" or "NOTREADY <id> <folder|space>" and stores
 * nothing. Words: ok, skip, busy, storage, unreachable, denied, folder, space,
 * timeout. Unknown words read as a failed check. */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#define PH_CHECK_REPORT_VERSION 1
#define PH_CHECK_PROBE_VERSION 1
/* How long the iPhone has to answer one probe. */
#define PH_CHECK_PROBE_TIMEOUT_MS 12000
/* A measured result is shown for this long, then reads as unchecked again. */
#define PH_CHECK_RESULT_TTL_MS (5 * 60 * 1000)
/* Screen frames: how long a new source may take to show its first frame. */
#define PH_CHECK_FIRST_FRAME_MS 5000
/* Frames that arrive but stop reaching the window this long are stalled. */
#define PH_CHECK_PRESENT_STALL_MS 3000
/* A USB capture sends frames continuously; a gap this long is a stall. */
#define PH_CHECK_USB_STALL_MS 3000

typedef enum ph_check_source {
    PH_CHECK_SOURCE_NONE,
    PH_CHECK_SOURCE_AIRPLAY,   /* Screen Mirroring */
    PH_CHECK_SOURCE_BROADCAST, /* the Porthole app's screen sharing */
    PH_CHECK_SOURCE_USB
} ph_check_source;

typedef enum ph_check_bluetooth {
    PH_CHECK_BT_OFF,         /* this run has no Bluetooth helper */
    PH_CHECK_BT_INACTIVE,    /* not wanted now (policy), helper stopped */
    PH_CHECK_BT_STARTING,
    PH_CHECK_BT_ADVERTISING, /* waiting for the iPhone */
    PH_CHECK_BT_CONNECTING,
    PH_CHECK_BT_ON,          /* input reports reach the iPhone */
    PH_CHECK_BT_UNAVAILABLE  /* no adapter, Bluetooth off, or the helper keeps failing */
} ph_check_bluetooth;

typedef enum ph_check_dir {
    PH_CHECK_DIR_UNCHECKED,
    PH_CHECK_DIR_CHECKING,
    PH_CHECK_DIR_READY,
    PH_CHECK_DIR_BUSY,
    PH_CHECK_DIR_UNAVAILABLE
} ph_check_dir;

typedef enum ph_check_reason {
    PH_CHECK_REASON_NONE,
    PH_CHECK_REASON_OFFLINE,       /* the Porthole app on the iPhone isn't connected */
    PH_CHECK_REASON_OLD_COMPANION, /* that app can't run the check */
    PH_CHECK_REASON_PHONE_STORAGE, /* the iPhone couldn't prepare its receive folder */
    PH_CHECK_REASON_UNREACHABLE,   /* the iPhone couldn't reach this PC's inbox */
    PH_CHECK_REASON_DENIED,        /* the inbox refused the iPhone's file ticket */
    PH_CHECK_REASON_PC_FOLDER,     /* this PC's receive folder is unavailable */
    PH_CHECK_REASON_PC_SPACE,      /* this PC's receive folder is full */
    PH_CHECK_REASON_TIMEOUT,       /* no answer in time */
    PH_CHECK_REASON_COUNT
} ph_check_reason;

typedef struct ph_check_files {
    ph_check_dir state;
    ph_check_reason reason;
} ph_check_files;

typedef struct ph_check_snapshot {
    uint64_t now_ms; /* monotonic, the same clock as every *_ms below */

    /* Phone paired */
    bool pairing_failed; /* this PC can't offer pairing (identity or listener) */
    bool paired;         /* the selected iPhone has a saved pairing */
    bool connected;      /* its authenticated companion session is live */
    bool reconnecting;   /* just started; the saved iPhone is expected back */
    int saved_phones;

    /* Screen frames, for the source shown now */
    ph_check_source source;
    bool source_reconnecting; /* a source dropped moments ago */
    uint64_t source_since_ms, last_received_ms, last_presented_ms;
    bool fps_known;
    double fps;
    unsigned queued_packets;
    uint64_t discarded_packets, superseded_frames;

    /* Bluetooth controls */
    ph_check_bluetooth bluetooth;
    bool controls_paused;  /* Enable PC controls is off */
    bool policy_managed;   /* the iPhone app supplied its Mouse and keyboard choice */
    bool policy_connected;
    bool policy_allowed;
    bool screen_only;
    bool verified;
    bool controls_wanted;  /* the policy wants the Bluetooth link now */
    bool controls_ready;   /* input is forwarded */
    bool broadcast;        /* the Porthole app is sharing its screen */

    /* File transfers, each direction */
    ph_check_files to_phone, to_pc;
    bool probe_known;
    uint64_t probe_age_ms;
    unsigned files_queued;

    /* For display only: never written to the report. */
    char phone_name[64];
} ph_check_snapshot;

typedef enum ph_check_level {
    PH_CHECK_OK,   /* working */
    PH_CHECK_IDLE, /* not in use; nothing is wrong */
    PH_CHECK_WAIT, /* on its way */
    PH_CHECK_FAIL  /* needs the next step */
} ph_check_level;

typedef enum ph_check_next {
    PH_CHECK_NEXT_NONE,
    /* Buttons: done on this PC. */
    PH_CHECK_NEXT_SHOW_CODE,
    PH_CHECK_NEXT_RETRY_PAIRING,
    PH_CHECK_NEXT_SET_UP_BLUETOOTH,
    PH_CHECK_NEXT_ENABLE_CONTROLS,
    PH_CHECK_NEXT_CHOOSE_FOLDER,
    /* Steps on the iPhone or around this PC, shown as text. */
    PH_CHECK_NEXT_OPEN_PHONE_APP,
    PH_CHECK_NEXT_START_SHARING,
    PH_CHECK_NEXT_RESTART_SHARING,
    PH_CHECK_NEXT_RESTART_MIRRORING,
    PH_CHECK_NEXT_RECONNECT_USB,
    PH_CHECK_NEXT_VERIFY_ON_IPHONE,
    PH_CHECK_NEXT_ALLOW_ON_IPHONE,
    PH_CHECK_NEXT_UPDATE_COMPANION,
    PH_CHECK_NEXT_CHECK_FIREWALL,
    PH_CHECK_NEXT_PHONE_STORAGE,
    PH_CHECK_NEXT_COUNT
} ph_check_next;

enum { PH_CHECK_PHONE, PH_CHECK_SCREEN, PH_CHECK_BLUETOOTH, PH_CHECK_FILES, PH_CHECK_ROWS };

typedef struct ph_check_row {
    ph_check_level level;
    ph_check_next next;
    const char *title;
    char status[96];
} ph_check_row;

void ph_check_rows(const ph_check_snapshot *s, ph_check_row rows[PH_CHECK_ROWS]);
const char *ph_check_level_name(ph_check_level level);
/* The button label or the instruction for a next step; "" for none. */
const char *ph_check_next_label(ph_check_next next);
/* More about a step shown as text, or NULL. */
const char *ph_check_next_detail(ph_check_next next);
/* True for steps this PC performs (shown as a button). */
bool ph_check_next_is_button(ph_check_next next);
const char *ph_check_dir_label(ph_check_dir state);

/* Writes the versioned report. Returns its length, or 0 when it didn't fit.
 * version may only contain [0-9A-Za-z.+-]; anything else is written as "unknown". */
size_t ph_check_report(const ph_check_snapshot *s, const char *version, char *out, size_t cap);

/* ---- Check again */

typedef struct ph_check_probe_env {
    bool connected;   /* authenticated companion session */
    bool capable;     /* it said CHECK 1 */
    bool to_phone_busy, to_pc_busy;
    bool pc_folder_known, pc_folder_ok;
    ph_check_reason pc_folder_reason;
} ph_check_probe_env;

typedef struct ph_check_probe {
    uint64_t context; /* pairing and connection the results belong to */
    char id[17];
    bool running, ask_to_phone, ask_to_pc;
    uint64_t started_ms;
    ph_check_files to_phone, to_pc;
    uint64_t to_phone_at, to_pc_at; /* 0: never measured */
    uint64_t measured_at;
} ph_check_probe;

void ph_check_probe_reset(ph_check_probe *p, uint64_t context);
/* Results and a probe in flight belong to one pairing and connection. A different
 * context discards them. True when something was discarded. */
bool ph_check_probe_context(ph_check_probe *p, uint64_t context);
/* Starts a probe for the directions that are free now. True when the caller must
 * send "CHECK? <id> <dirs>\n" on the companion link. A transfer in progress keeps
 * its direction out of the probe. */
bool ph_check_probe_begin(ph_check_probe *p, const ph_check_probe_env *env, uint64_t now,
                          uint64_t nonce, char dirs[3]);
/* One "CHECK ..." line from the iPhone. False when it isn't the answer to the
 * probe running now (a stale or foreign answer is ignored). */
bool ph_check_probe_answer(ph_check_probe *p, const char *line, uint64_t now);
/* Times out a probe that got no answer. */
void ph_check_probe_tick(ph_check_probe *p, uint64_t now);
/* What to show for one direction now: live activity first, then a fresh result. */
ph_check_files ph_check_probe_direction(const ph_check_probe *p, bool to_phone,
                                        const ph_check_probe_env *env, uint64_t now);
/* Parses "<word>" from an answer. */
ph_check_files ph_check_parse_word(const char *word);

#endif
