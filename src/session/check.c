#include "session/check.h"
#include "core/log.h"

#include <inttypes.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

/* ---------------------------------------------------------------- rows */

static const char *source_label(ph_check_source source)
{
    switch (source) {
    case PH_CHECK_SOURCE_AIRPLAY: return "Screen Mirroring";
    case PH_CHECK_SOURCE_BROADCAST: return "Screen sharing";
    case PH_CHECK_SOURCE_USB: return "USB";
    case PH_CHECK_SOURCE_NONE: break;
    }
    return "None";
}

static ph_check_next restart_for(ph_check_source source)
{
    return source == PH_CHECK_SOURCE_AIRPLAY ? PH_CHECK_NEXT_RESTART_MIRRORING
           : source == PH_CHECK_SOURCE_USB   ? PH_CHECK_NEXT_RECONNECT_USB
                                             : PH_CHECK_NEXT_RESTART_SHARING;
}

static void set(ph_check_row *row, ph_check_level level, ph_check_next next,
                const char *format, ...) PH_PRINTF_FMT(4, 5);

static void set(ph_check_row *row, ph_check_level level, ph_check_next next, const char *format, ...)
{
    va_list args;
    row->level = level;
    row->next = next;
    va_start(args, format);
    vsnprintf(row->status, sizeof row->status, format, args);
    va_end(args);
}

static uint64_t age(uint64_t now, uint64_t then)
{
    return now > then ? now - then : 0;
}

static void phone_row(const ph_check_snapshot *s, ph_check_row *row)
{
    if (s->pairing_failed)
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_RETRY_PAIRING, "Pairing unavailable on this PC");
    else if (!s->paired)
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_SHOW_CODE, "No iPhone paired");
    else if (s->connected && s->phone_name[0])
        set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "Connected · %s", s->phone_name);
    else if (s->connected)
        set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "Connected");
    else if (s->reconnecting)
        set(row, PH_CHECK_WAIT, PH_CHECK_NEXT_NONE, "Reconnecting…");
    else
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_OPEN_PHONE_APP, "Paired · Offline");
}

static void screen_row(const ph_check_snapshot *s, ph_check_row *row)
{
    uint64_t now = s->now_ms;
    if (s->source == PH_CHECK_SOURCE_NONE) {
        if (s->source_reconnecting)
            set(row, PH_CHECK_WAIT, PH_CHECK_NEXT_NONE, "Reconnecting…");
        else
            set(row, PH_CHECK_IDLE, PH_CHECK_NEXT_START_SHARING, "Not sharing");
        return;
    }
    const char *label = source_label(s->source);
    bool any_frame = s->last_received_ms && s->last_received_ms >= s->source_since_ms;
    if (!any_frame) {
        if (age(now, s->source_since_ms) < PH_CHECK_FIRST_FRAME_MS)
            set(row, PH_CHECK_WAIT, PH_CHECK_NEXT_NONE, "%s · Waiting for the first frame", label);
        else
            set(row, PH_CHECK_FAIL, restart_for(s->source), "%s · No frames received", label);
        return;
    }
    uint64_t received = age(now, s->last_received_ms);
    bool shown = s->last_presented_ms && s->last_presented_ms >= s->source_since_ms;
    uint64_t unshown = shown ? age(s->last_received_ms, s->last_presented_ms)
                             : age(s->last_received_ms, s->source_since_ms);
    if (received < 2000 && unshown >= PH_CHECK_PRESENT_STALL_MS) {
        set(row, PH_CHECK_FAIL, restart_for(s->source), "%s · Frames arrive but aren’t shown", label);
        return;
    }
    if (s->source == PH_CHECK_SOURCE_USB && received >= PH_CHECK_USB_STALL_MS) {
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_RECONNECT_USB, "USB · Frames stopped");
        return;
    }
    if (received < 2000) {
        if (s->fps_known && s->fps > 0)
            set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "%s · Live · %.0f fps", label, s->fps);
        else
            set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "%s · Live", label);
        return;
    }
    /* Screen sharing and Screen Mirroring send nothing while the screen stays the same. */
    set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "%s · Live · No screen changes", label);
}

static void bluetooth_row(const ph_check_snapshot *s, ph_check_row *row)
{
    if (s->bluetooth == PH_CHECK_BT_OFF)
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_SET_UP_BLUETOOTH, "Not set up on this PC");
    else if (s->controls_paused)
        set(row, PH_CHECK_IDLE, PH_CHECK_NEXT_ENABLE_CONTROLS, "Turned off on this PC");
    else if (s->policy_managed && !s->policy_connected)
        set(row, PH_CHECK_IDLE, PH_CHECK_NEXT_OPEN_PHONE_APP, "Waiting for Porthole on iPhone");
    else if (s->policy_managed && !s->policy_allowed)
        set(row, PH_CHECK_IDLE, PH_CHECK_NEXT_ALLOW_ON_IPHONE, "Turned off on iPhone");
    else if (s->bluetooth == PH_CHECK_BT_UNAVAILABLE)
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_SET_UP_BLUETOOTH, "Bluetooth unavailable on this PC");
    else if (!s->controls_wanted)
        set(row, s->verified ? PH_CHECK_OK : PH_CHECK_IDLE,
            s->verified ? PH_CHECK_NEXT_NONE : PH_CHECK_NEXT_START_SHARING,
            s->verified ? "Verified · Waiting for screen sharing" : "Starts with screen sharing");
    else if (s->bluetooth != PH_CHECK_BT_ON)
        set(row, PH_CHECK_WAIT, PH_CHECK_NEXT_SET_UP_BLUETOOTH,
            s->bluetooth == PH_CHECK_BT_CONNECTING ? "Connecting to the iPhone…"
                                                   : "Waiting for the iPhone over Bluetooth");
    else if (s->policy_managed && !s->verified)
        set(row, PH_CHECK_FAIL, PH_CHECK_NEXT_VERIFY_ON_IPHONE, "Verification required");
    else if (!s->controls_ready && s->policy_managed && s->screen_only && !s->broadcast)
        set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "Verified · Waiting for screen sharing");
    else if (s->controls_ready)
        set(row, PH_CHECK_OK, PH_CHECK_NEXT_NONE, "Ready");
    else
        set(row, PH_CHECK_WAIT, PH_CHECK_NEXT_NONE, "Connected · Starting input");
}

const char *ph_check_dir_label(ph_check_dir state)
{
    switch (state) {
    case PH_CHECK_DIR_CHECKING: return "Checking…";
    case PH_CHECK_DIR_READY: return "Ready";
    case PH_CHECK_DIR_BUSY: return "Busy";
    case PH_CHECK_DIR_UNAVAILABLE: return "Unavailable";
    case PH_CHECK_DIR_UNCHECKED: break;
    }
    return "Unchecked";
}

static ph_check_next reason_next(ph_check_reason reason)
{
    switch (reason) {
    case PH_CHECK_REASON_OFFLINE:
    case PH_CHECK_REASON_DENIED:
    case PH_CHECK_REASON_TIMEOUT: return PH_CHECK_NEXT_OPEN_PHONE_APP;
    case PH_CHECK_REASON_OLD_COMPANION: return PH_CHECK_NEXT_UPDATE_COMPANION;
    case PH_CHECK_REASON_PHONE_STORAGE: return PH_CHECK_NEXT_PHONE_STORAGE;
    case PH_CHECK_REASON_UNREACHABLE: return PH_CHECK_NEXT_CHECK_FIREWALL;
    case PH_CHECK_REASON_PC_FOLDER:
    case PH_CHECK_REASON_PC_SPACE: return PH_CHECK_NEXT_CHOOSE_FOLDER;
    case PH_CHECK_REASON_NONE:
    case PH_CHECK_REASON_COUNT: break;
    }
    return PH_CHECK_NEXT_NONE;
}

static ph_check_level dir_level(ph_check_dir state)
{
    switch (state) {
    case PH_CHECK_DIR_READY:
    case PH_CHECK_DIR_BUSY: return PH_CHECK_OK;
    case PH_CHECK_DIR_CHECKING: return PH_CHECK_WAIT;
    case PH_CHECK_DIR_UNAVAILABLE: return PH_CHECK_FAIL;
    case PH_CHECK_DIR_UNCHECKED: break;
    }
    return PH_CHECK_IDLE;
}

static void files_row(const ph_check_snapshot *s, ph_check_row *row)
{
    ph_check_level a = dir_level(s->to_phone.state), b = dir_level(s->to_pc.state);
    ph_check_level level = a > b ? a : b;
    /* A failure leads; an older companion is the one unchecked state with a step. */
    ph_check_next next = PH_CHECK_NEXT_NONE;
    const ph_check_files *both[] = {&s->to_phone, &s->to_pc};
    for (int pass = 0; pass < 2 && next == PH_CHECK_NEXT_NONE; pass++)
        for (int i = 0; i < 2 && next == PH_CHECK_NEXT_NONE; i++)
            if (pass == 0 ? both[i]->state == PH_CHECK_DIR_UNAVAILABLE
                          : both[i]->reason == PH_CHECK_REASON_OLD_COMPANION)
                next = reason_next(both[i]->reason);
    set(row, level, next, "To iPhone: %s · To PC: %s", ph_check_dir_label(s->to_phone.state),
        ph_check_dir_label(s->to_pc.state));
}

void ph_check_rows(const ph_check_snapshot *s, ph_check_row rows[PH_CHECK_ROWS])
{
    static const char *const titles[PH_CHECK_ROWS] = {"iPhone paired", "Screen frames",
                                                       "Bluetooth controls", "File transfers"};
    memset(rows, 0, sizeof(ph_check_row) * PH_CHECK_ROWS);
    for (int i = 0; i < PH_CHECK_ROWS; i++)
        rows[i].title = titles[i];
    phone_row(s, &rows[PH_CHECK_PHONE]);
    screen_row(s, &rows[PH_CHECK_SCREEN]);
    bluetooth_row(s, &rows[PH_CHECK_BLUETOOTH]);
    files_row(s, &rows[PH_CHECK_FILES]);
}

const char *ph_check_level_name(ph_check_level level)
{
    switch (level) {
    case PH_CHECK_OK: return "ok";
    case PH_CHECK_IDLE: return "idle";
    case PH_CHECK_WAIT: return "wait";
    case PH_CHECK_FAIL: return "fail";
    }
    return "unknown";
}

const char *ph_check_next_label(ph_check_next next)
{
    switch (next) {
    case PH_CHECK_NEXT_SHOW_CODE: return "Show pairing code";
    case PH_CHECK_NEXT_RETRY_PAIRING: return "Try again";
    case PH_CHECK_NEXT_SET_UP_BLUETOOTH: return "Set up Bluetooth";
    case PH_CHECK_NEXT_ENABLE_CONTROLS: return "Enable mouse and keyboard";
    case PH_CHECK_NEXT_CHOOSE_FOLDER: return "Choose a save folder";
    case PH_CHECK_NEXT_OPEN_PHONE_APP: return "Open Porthole on iPhone";
    case PH_CHECK_NEXT_START_SHARING: return "Start screen sharing on iPhone";
    case PH_CHECK_NEXT_RESTART_SHARING: return "Restart screen sharing on iPhone";
    case PH_CHECK_NEXT_RESTART_MIRRORING: return "Restart Screen Mirroring on iPhone";
    case PH_CHECK_NEXT_RECONNECT_USB: return "Reconnect the USB cable";
    case PH_CHECK_NEXT_VERIFY_ON_IPHONE: return "Verify on iPhone";
    case PH_CHECK_NEXT_ALLOW_ON_IPHONE: return "Turn on Mouse and keyboard on iPhone";
    case PH_CHECK_NEXT_UPDATE_COMPANION: return "Update Porthole on iPhone";
    case PH_CHECK_NEXT_CHECK_FIREWALL: return "Check PC firewall";
    case PH_CHECK_NEXT_PHONE_STORAGE: return "Check storage on iPhone";
    case PH_CHECK_NEXT_NONE:
    case PH_CHECK_NEXT_COUNT: break;
    }
    return "";
}

const char *ph_check_next_detail(ph_check_next next)
{
    switch (next) {
    case PH_CHECK_NEXT_OPEN_PHONE_APP:
        return "Keep the iPhone on the same Wi-Fi network as this PC.";
    case PH_CHECK_NEXT_START_SHARING:
        return "In Porthole on your iPhone, tap Share screen.";
    case PH_CHECK_NEXT_RESTART_SHARING:
        return "Stop screen sharing in Porthole on your iPhone, then tap Share screen.";
    case PH_CHECK_NEXT_RESTART_MIRRORING:
        return "In Control Center, stop Screen Mirroring, then choose this PC again.";
    case PH_CHECK_NEXT_VERIFY_ON_IPHONE:
        return "In Porthole on your iPhone, open Mouse and keyboard and tap Verify Bluetooth.";
    case PH_CHECK_NEXT_ALLOW_ON_IPHONE:
        return "In Porthole on your iPhone, open Mouse and keyboard.";
    case PH_CHECK_NEXT_UPDATE_COMPANION:
        return "This version of the iPhone app can’t check file transfers.";
    case PH_CHECK_NEXT_CHECK_FIREWALL:
#ifdef _WIN32
        return "Allow Porthole on private networks in Windows Security › Firewall & network protection.";
#else
        return "Allow incoming TCP connections to port 47733 from your iPhone.";
#endif
    case PH_CHECK_NEXT_PHONE_STORAGE:
        return "Couldn’t prepare the save folder on your iPhone. Free up space or choose another folder in Porthole.";
    default:
        break;
    }
    return NULL;
}

bool ph_check_next_is_button(ph_check_next next)
{
    return next == PH_CHECK_NEXT_SHOW_CODE || next == PH_CHECK_NEXT_RETRY_PAIRING ||
           next == PH_CHECK_NEXT_SET_UP_BLUETOOTH || next == PH_CHECK_NEXT_ENABLE_CONTROLS ||
           next == PH_CHECK_NEXT_CHOOSE_FOLDER;
}

/* ---------------------------------------------------------------- report */

static const char *yes(bool value)
{
    return value ? "yes" : "no";
}

static const char *source_code(ph_check_source source)
{
    switch (source) {
    case PH_CHECK_SOURCE_AIRPLAY: return "airplay";
    case PH_CHECK_SOURCE_BROADCAST: return "broadcast";
    case PH_CHECK_SOURCE_USB: return "usb";
    case PH_CHECK_SOURCE_NONE: break;
    }
    return "none";
}

static const char *bluetooth_code(ph_check_bluetooth state)
{
    switch (state) {
    case PH_CHECK_BT_OFF: return "off";
    case PH_CHECK_BT_INACTIVE: return "inactive";
    case PH_CHECK_BT_STARTING: return "starting";
    case PH_CHECK_BT_ADVERTISING: return "advertising";
    case PH_CHECK_BT_CONNECTING: return "connecting";
    case PH_CHECK_BT_ON: return "on";
    case PH_CHECK_BT_UNAVAILABLE: return "unavailable";
    }
    return "unknown";
}

static const char *dir_code(ph_check_dir state)
{
    switch (state) {
    case PH_CHECK_DIR_CHECKING: return "checking";
    case PH_CHECK_DIR_READY: return "ready";
    case PH_CHECK_DIR_BUSY: return "busy";
    case PH_CHECK_DIR_UNAVAILABLE: return "unavailable";
    case PH_CHECK_DIR_UNCHECKED: break;
    }
    return "unchecked";
}

static const char *reason_code(ph_check_reason reason)
{
    static const char *const codes[PH_CHECK_REASON_COUNT] = {
        "none", "offline", "old-companion", "phone-storage", "unreachable",
        "denied", "pc-folder", "pc-space", "timeout"};
    return (unsigned)reason < PH_CHECK_REASON_COUNT ? codes[reason] : "unknown";
}

static const char *next_code(ph_check_next next)
{
    static const char *const codes[PH_CHECK_NEXT_COUNT] = {
        "none", "show-code", "retry-pairing", "set-up-bluetooth", "enable-controls",
        "choose-folder", "open-phone-app", "start-sharing", "restart-sharing",
        "restart-mirroring", "reconnect-usb", "verify-on-iphone", "allow-on-iphone",
        "update-companion", "check-firewall", "phone-storage"};
    return (unsigned)next < PH_CHECK_NEXT_COUNT ? codes[next] : "unknown";
}

static const char *os_family(void)
{
#if defined(_WIN32)
    return "windows";
#elif defined(__linux__)
    return "linux";
#elif defined(__APPLE__)
    return "macos";
#else
    return "other";
#endif
}

static bool safe_version(const char *version)
{
    if (!version || !*version || strlen(version) > 32)
        return false;
    for (const char *c = version; *c; c++)
        if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
              *c == '.' || *c == '+' || *c == '-'))
            return false;
    return true;
}

typedef struct report {
    char *out;
    size_t cap, used;
    bool overflow;
} report;

static void put(report *r, const char *format, ...) PH_PRINTF_FMT(2, 3);

static void put(report *r, const char *format, ...)
{
    va_list args;
    if (r->overflow)
        return;
    va_start(args, format);
    int n = vsnprintf(r->out + r->used, r->cap - r->used, format, args);
    va_end(args);
    if (n < 0 || (size_t)n >= r->cap - r->used) {
        r->overflow = true;
        return;
    }
    r->used += (size_t)n;
}

/* Milliseconds since a moment, or -1 when it never happened. */
static long long since(const ph_check_snapshot *s, uint64_t then)
{
    return then ? (long long)age(s->now_ms, then) : -1;
}

size_t ph_check_report(const ph_check_snapshot *s, const char *version, char *out, size_t cap)
{
    if (!s || !out || cap < 2)
        return 0;
    ph_check_row rows[PH_CHECK_ROWS];
    ph_check_rows(s, rows);
    report r = {.out = out, .cap = cap};
    out[0] = 0;
    put(&r, "Porthole connection report %d\n", PH_CHECK_REPORT_VERSION);
    put(&r, "version: %s\n", safe_version(version) ? version : "unknown");
    put(&r, "os: %s\n", os_family());
    put(&r, "checks: phone=%s screen=%s bluetooth=%s files=%s\n",
        ph_check_level_name(rows[PH_CHECK_PHONE].level), ph_check_level_name(rows[PH_CHECK_SCREEN].level),
        ph_check_level_name(rows[PH_CHECK_BLUETOOTH].level), ph_check_level_name(rows[PH_CHECK_FILES].level));
    put(&r, "next: phone=%s screen=%s bluetooth=%s files=%s\n",
        next_code(rows[PH_CHECK_PHONE].next), next_code(rows[PH_CHECK_SCREEN].next),
        next_code(rows[PH_CHECK_BLUETOOTH].next), next_code(rows[PH_CHECK_FILES].next));
    put(&r, "phone: pairing_failed=%s paired=%s connected=%s reconnecting=%s saved=%d\n",
        yes(s->pairing_failed), yes(s->paired), yes(s->connected), yes(s->reconnecting),
        s->saved_phones < 0 ? 0 : s->saved_phones);
    put(&r, "screen: source=%s reconnecting=%s source_age_ms=%lld frame_age_ms=%lld "
            "shown_age_ms=%lld",
        source_code(s->source), yes(s->source_reconnecting),
        s->source == PH_CHECK_SOURCE_NONE ? -1LL : since(s, s->source_since_ms),
        since(s, s->last_received_ms), since(s, s->last_presented_ms));
    if (s->fps_known)
        put(&r, " fps=%.1f", s->fps);
    else
        put(&r, " fps=unknown");
    put(&r, " queued_packets=%u discarded_packets=%" PRIu64 " superseded_frames=%" PRIu64 "\n",
        s->queued_packets, s->discarded_packets, s->superseded_frames);
    put(&r, "bluetooth: state=%s paused=%s managed=%s app_connected=%s allowed=%s screen_only=%s "
            "verified=%s wanted=%s ready=%s broadcast=%s\n",
        bluetooth_code(s->bluetooth), yes(s->controls_paused), yes(s->policy_managed),
        yes(s->policy_connected), yes(s->policy_allowed), yes(s->screen_only), yes(s->verified),
        yes(s->controls_wanted), yes(s->controls_ready), yes(s->broadcast));
    put(&r, "files: to_iphone=%s to_iphone_reason=%s to_pc=%s to_pc_reason=%s probe_age_ms=%lld "
            "queued=%u\n",
        dir_code(s->to_phone.state), reason_code(s->to_phone.reason), dir_code(s->to_pc.state),
        reason_code(s->to_pc.reason), s->probe_known ? (long long)s->probe_age_ms : -1LL,
        s->files_queued);
    return r.overflow ? (out[0] = 0, 0) : r.used;
}

/* ---------------------------------------------------------------- probe */

void ph_check_probe_reset(ph_check_probe *p, uint64_t context)
{
    memset(p, 0, sizeof *p);
    p->context = context;
}

bool ph_check_probe_context(ph_check_probe *p, uint64_t context)
{
    if (p->context == context)
        return false;
    bool had = p->running || p->to_phone_at || p->to_pc_at;
    ph_check_probe_reset(p, context);
    return had;
}

bool ph_check_probe_begin(ph_check_probe *p, const ph_check_probe_env *env, uint64_t now,
                          uint64_t nonce, char dirs[3])
{
    dirs[0] = 0;
    p->measured_at = now ? now : 1;
    if (!env->connected || !env->capable)
        return false;
    bool to_phone = !env->to_phone_busy, to_pc = !env->to_pc_busy;
    if (!to_phone && !to_pc)
        return false;
    snprintf(p->id, sizeof p->id, "%016" PRIx64, nonce);
    p->running = true;
    p->ask_to_phone = to_phone;
    p->ask_to_pc = to_pc;
    p->started_ms = now;
    int n = 0;
    if (to_phone) {
        dirs[n++] = 'R';
        p->to_phone_at = 0;
    }
    if (to_pc) {
        dirs[n++] = 'S';
        p->to_pc_at = 0;
    }
    dirs[n] = 0;
    return true;
}

ph_check_files ph_check_parse_word(const char *word)
{
    static const struct {
        const char *word;
        ph_check_files result;
    } words[] = {
        {"ok", {PH_CHECK_DIR_READY, PH_CHECK_REASON_NONE}},
        {"skip", {PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_NONE}},
        {"busy", {PH_CHECK_DIR_BUSY, PH_CHECK_REASON_NONE}},
        {"storage", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PHONE_STORAGE}},
        {"unreachable", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_UNREACHABLE}},
        {"denied", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_DENIED}},
        {"folder", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PC_FOLDER}},
        {"space", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PC_SPACE}},
        {"timeout", {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_TIMEOUT}},
    };
    for (size_t i = 0; word && i < sizeof words / sizeof words[0]; i++)
        if (!strcmp(word, words[i].word))
            return words[i].result;
    return (ph_check_files){PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_TIMEOUT};
}

bool ph_check_probe_answer(ph_check_probe *p, const char *line, uint64_t now)
{
    ph_check_probe_tick(p, now);
    char id[17], receive[16], send[16], extra;
    if (!p->running || !line ||
        sscanf(line, "CHECK %16s RECEIVE %15s SEND %15s %c", id, receive, send, &extra) != 3 ||
        strlen(id) != 16 || strcmp(id, p->id))
        return false;
    if (p->ask_to_phone) {
        p->to_phone = ph_check_parse_word(receive);
        p->to_phone_at = now ? now : 1;
    }
    if (p->ask_to_pc) {
        p->to_pc = ph_check_parse_word(send);
        p->to_pc_at = now ? now : 1;
    }
    p->running = false;
    return true;
}

void ph_check_probe_tick(ph_check_probe *p, uint64_t now)
{
    if (!p->running || age(now, p->started_ms) < PH_CHECK_PROBE_TIMEOUT_MS)
        return;
    ph_check_files late = {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_TIMEOUT};
    if (p->ask_to_phone) {
        p->to_phone = late;
        p->to_phone_at = now ? now : 1;
    }
    if (p->ask_to_pc) {
        p->to_pc = late;
        p->to_pc_at = now ? now : 1;
    }
    p->running = false;
}

ph_check_files ph_check_probe_direction(const ph_check_probe *p, bool to_phone,
                                        const ph_check_probe_env *env, uint64_t now)
{
    if (to_phone ? env->to_phone_busy : env->to_pc_busy)
        return (ph_check_files){PH_CHECK_DIR_BUSY, PH_CHECK_REASON_NONE};
    if (!to_phone && env->pc_folder_known && !env->pc_folder_ok)
        return (ph_check_files){PH_CHECK_DIR_UNAVAILABLE,
                                env->pc_folder_reason ? env->pc_folder_reason : PH_CHECK_REASON_PC_FOLDER};
    if (p->running && (to_phone ? p->ask_to_phone : p->ask_to_pc))
        return (ph_check_files){PH_CHECK_DIR_CHECKING, PH_CHECK_REASON_NONE};
    if (!env->connected)
        return to_phone ? (ph_check_files){PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_OFFLINE}
                        : (ph_check_files){PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_OFFLINE};
    if (!env->capable)
        return (ph_check_files){PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_OLD_COMPANION};
    uint64_t at = to_phone ? p->to_phone_at : p->to_pc_at;
    if (at && age(now, at) < PH_CHECK_RESULT_TTL_MS) {
        ph_check_files result = to_phone ? p->to_phone : p->to_pc;
        /* "busy" was true when it was measured; the transfer has ended since. */
        if (result.state != PH_CHECK_DIR_BUSY)
            return result;
    }
    return (ph_check_files){PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_NONE};
}
