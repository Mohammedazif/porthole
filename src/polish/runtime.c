#include "polish/runtime.h"

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <errno.h>
#include <sys/stat.h>
#include <time.h>

#include <libavutil/frame.h>

#include "audio/player.h"
#include "control/paste.h"
#include "core/config.h"
#include "core/upath.h"
#include "core/log.h"
#include "media/record.h"
#include "media/shot.h"
#include "security/gate.h"
#include "session/devices.h"
#include "touch/wda.h"
#include "touch/wda_net.h"
#include "ui/chrome.h"
#include "ui/window.h"
#include "ui/tray.h"
#include "video/codecs.h"

#define PASTE_MAX 2048
#define RECORD_QUEUE_BYTES (16u * 1024u * 1024u)
#define RECORD_QUEUE_PACKETS 64u

typedef struct record_packet {
    struct record_packet *next;
    size_t len;
    uint64_t pts_ns;
    uint8_t data[];
} record_packet;

typedef struct touch_action {
    double x1, y1, x2, y2;
    uint64_t generation;
    bool tap;
} touch_action;

struct ph_polish {
    pthread_mutex_t lock;
    ph_gate *gate;
    ph_devices *devices;
    ph_tray *tray;
    ph_placement place;
    ph_audio *audio;
    ph_record *record;
    pthread_cond_t record_wake;
    pthread_t record_thread;
    record_packet *record_head, *record_tail;
    size_t record_bytes, record_count;
    bool record_stop, record_done;
    char recording_path[640];
    const char *capture_notice;
    const char *record_failure;
    ph_src stream_source, record_source;
    ph_codec stream_codec;
    pthread_t touch_thread;
    pthread_cond_t touch_wake;
    char touch_host[256];
    int touch_port;
    touch_action touch;
    uint64_t touch_generation, press_generation;
    bool touch_worker, touch_stop, touch_pending;
    char allow_path[512];
    char current_id[129];
    char pin[8];
    char typed[5];
    int layout_w, layout_h;
    bool precise;
    bool pin_required;
    double press_x, press_y;
    int press_w, press_h;
    bool pressed;
    ph_paste_event paste[PASTE_MAX];
    size_t paste_i, paste_n;
};

static void finish_recording(ph_polish *polish, bool wait);

static bool keyframe_annexb(const uint8_t *data, size_t len)
{
    size_t i = 0;
    if (!data)
        return false;
    while (i + 3 < len) {
        size_t start = 0;
        if (data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 1)
            start = 3;
        else if (i + 3 < len && data[i] == 0 && data[i + 1] == 0 && data[i + 2] == 0 &&
                 data[i + 3] == 1)
            start = 4;
        if (!start) {
            i++;
            continue;
        }
        if (i + start < len) {
            unsigned avc = data[i + start] & 0x1Fu;
            unsigned hevc = (data[i + start] >> 1) & 0x3Fu;
            if (avc == 5 || avc == 7 || hevc == 19 || hevc == 20 || hevc == 32)
                return true;
        }
        i += start + 1;
    }
    return false;
}

static void capture_window(SDL_Window *window, ph_placement *place)
{
    if (!window)
        return;
    SDL_GetWindowPosition(window, &place->x, &place->y);
    SDL_GetWindowSize(window, &place->w, &place->h);
    place->fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    place->valid = place->w > 0 && place->h > 0;
}

static void write_autostart(const char *exe)
{
#ifdef _WIN32
    (void)exe;
    PH_LOGW("--autostart writes a Linux desktop entry and is unavailable on Windows");
#else
    char body[1024];
    char path[512];
    const char *home = getenv("HOME");
    const char *xdg = getenv("XDG_CONFIG_HOME");
    FILE *file;

    if (!exe || !exe[0] || !ph_autostart_desktop(body, sizeof body, exe, true))
        return;
    if (xdg && xdg[0])
        snprintf(path, sizeof path, "%s/autostart", xdg);
    else if (home && home[0])
        snprintf(path, sizeof path, "%s/.config/autostart", home);
    else
        return;
    if (mkdir(path, 0755) != 0 && errno != EEXIST)
        return;
    {
        char file_path[700];
        snprintf(file_path, sizeof file_path, "%s/porthole.desktop", path);
        file = fopen(file_path, "w");
        if (!file)
            return;
        fputs(body, file);
        fclose(file);
        PH_LOGI("autostart file %s", file_path);
    }
#endif
}

static void cancel_touch_locked(ph_polish *polish)
{
    polish->touch_generation++;
    polish->touch_pending = false;
}

void ph_polish_cancel_touch(ph_polish *polish)
{
    if (!polish)
        return;
    pthread_mutex_lock(&polish->lock);
    cancel_touch_locked(polish);
    pthread_mutex_unlock(&polish->lock);
}

typedef struct touch_write_guard {
    ph_polish *polish;
    uint64_t generation;
} touch_write_guard;

static bool begin_touch_write(void *user)
{
    touch_write_guard *guard = user;
    ph_polish *polish = guard->polish;
    pthread_mutex_lock(&polish->lock);
    if (guard->generation == polish->touch_generation && !polish->touch_stop)
        return true;
    pthread_mutex_unlock(&polish->lock);
    return false;
}

static void end_touch_write(void *user)
{
    touch_write_guard *guard = user;
    pthread_mutex_unlock(&guard->polish->lock);
}

static void *precise_touch_worker(void *user)
{
    ph_polish *polish = user;
    ph_wda *wda = ph_wda_create(polish->touch_host, polish->touch_port);
    ph_wda_tcp *tcp = wda ? ph_wda_tcp_open(wda, polish->touch_host, polish->touch_port) : NULL;
    bool ready = tcp && ph_wda_create_session(wda) == 0;

    pthread_mutex_lock(&polish->lock);
    polish->precise = ready && !polish->touch_stop;
    if (polish->precise)
        PH_LOGI("precise touch via WebDriverAgent at %s:%d", polish->touch_host, polish->touch_port);
    while (polish->precise) {
        while (!polish->touch_pending && !polish->touch_stop)
            pthread_cond_wait(&polish->touch_wake, &polish->lock);
        if (polish->touch_stop)
            break;
        touch_action action = polish->touch;
        polish->touch_pending = false;
        pthread_mutex_unlock(&polish->lock);

        touch_write_guard guard = {polish, action.generation};
        ph_wda_tcp_set_write_guard(tcp, begin_touch_write, end_touch_write, &guard);
        int result = action.tap ? ph_wda_tap(wda, action.x1, action.y1)
                                : ph_wda_drag(wda, action.x1, action.y1, action.x2, action.y2, 0.25);
        ph_wda_tcp_set_write_guard(tcp, NULL, NULL, NULL);

        pthread_mutex_lock(&polish->lock);
        if (action.generation == polish->touch_generation)
            polish->precise = result == 0;
    }
    bool failed = !polish->touch_stop;
    polish->precise = false;
    polish->touch_pending = false;
    pthread_mutex_unlock(&polish->lock);

    if (failed)
        PH_LOGW("precise touch unavailable; clicks use the normal pointer");
    ph_wda_tcp_close(tcp);
    ph_wda_destroy(wda);
    return NULL;
}

static bool start_precise_touch(ph_polish *polish, const char *endpoint)
{
    if (ph_wda_parse_endpoint(endpoint, polish->touch_host, sizeof polish->touch_host,
                              &polish->touch_port) != 0 ||
        pthread_cond_init(&polish->touch_wake, NULL) != 0)
        return false;
    if (pthread_create(&polish->touch_thread, NULL, precise_touch_worker, polish) != 0) {
        pthread_cond_destroy(&polish->touch_wake);
        return false;
    }
    polish->touch_worker = true;
    return true;
}

ph_polish *ph_polish_create(const ph_polish_options *opt)
{
    ph_polish *polish = calloc(1, sizeof *polish);
    char line[160];

    if (!polish)
        return NULL;
    if (pthread_mutex_init(&polish->lock, NULL) != 0) {
        free(polish);
        return NULL;
    }
    if (pthread_cond_init(&polish->record_wake, NULL) != 0) {
        pthread_mutex_destroy(&polish->lock);
        free(polish);
        return NULL;
    }
    polish->gate = ph_gate_create();
    polish->devices = ph_devices_create();
    polish->tray = ph_tray_create();
    polish->place.valid = false;
    if (!polish->gate || !polish->devices || !polish->tray) {
        ph_polish_destroy(polish);
        return NULL;
    }
    polish->pin_required = opt && opt->pin_required;
    if (!polish->pin_required && ph_config_read_line("require-pin", line, sizeof line))
        polish->pin_required = !strcmp(line, "1");
    ph_gate_set_open(polish->gate, !polish->pin_required);
    if (ph_config_path("airplay-approved-keys", polish->allow_path, sizeof polish->allow_path))
        ph_gate_load(polish->gate, polish->allow_path);
    for (size_t i = 0; i < ph_gate_count(polish->gate); i++) {
        const char *id, *name;
        if (ph_gate_at(polish->gate, i, &id, &name)) {
            ph_devices_upsert(polish->devices, id, name, "", PH_TRANSPORT_WIFI);
            ph_devices_disconnect(polish->devices, id);
        }
    }
    if (ph_config_read_line("window-placement", line, sizeof line))
        ph_placement_parse(line, &polish->place);
    if (opt && opt->autostart)
        write_autostart(opt->exe_path);
    if (opt && opt->precise_touch && !start_precise_touch(polish, opt->precise_touch))
        PH_LOGW("precise touch unavailable; clicks use the normal pointer");
    return polish;
}

void ph_polish_destroy(ph_polish *polish)
{
    if (!polish)
        return;
    ph_polish_stop_recording(polish);
    finish_recording(polish, true);
    if (polish->allow_path[0])
        ph_gate_save(polish->gate, polish->allow_path);
    if (polish->touch_worker) {
        pthread_mutex_lock(&polish->lock);
        polish->touch_stop = true;
        pthread_cond_signal(&polish->touch_wake);
        pthread_mutex_unlock(&polish->lock);
        pthread_join(polish->touch_thread, NULL);
        pthread_cond_destroy(&polish->touch_wake);
    }
    ph_tray_destroy(polish->tray);
    ph_devices_destroy(polish->devices);
    ph_gate_destroy(polish->gate);
    pthread_cond_destroy(&polish->record_wake);
    pthread_mutex_destroy(&polish->lock);
    free(polish);
}

void ph_polish_set_audio(ph_polish *polish, ph_audio *audio)
{
    if (polish)
        polish->audio = audio;
}

void ph_polish_apply_saved(ph_polish *polish, SDL_Window *window)
{
    SDL_Rect usable;
    SDL_Point saved;
    int x, y, w, h, display;

    if (!polish || !polish->place.valid || !window)
        return;
    /* Connect opens at its own size. The saved rect only contributes a position. */
    if (polish->place.always_on_top)
        SDL_SetWindowAlwaysOnTop(window, SDL_TRUE);
    SDL_GetWindowSize(window, &w, &h);
    if (w < 1 || h < 1)
        return;
    x = polish->place.x;
    y = polish->place.y;
    saved.x = x;
    saved.y = y;
    display = SDL_GetPointDisplayIndex(&saved);
    if (display < 0)
        display = SDL_GetWindowDisplayIndex(window);
    if (display < 0 || SDL_GetDisplayUsableBounds(display, &usable) != 0)
        return;
    if (x < usable.x)
        x = usable.x;
    if (y < usable.y)
        y = usable.y;
    if (x > usable.x + usable.w - w)
        x = usable.x + usable.w - w;
    if (y > usable.y + usable.h - h)
        y = usable.y + usable.h - h;
    SDL_SetWindowPosition(window, x, y);
}

void ph_polish_save_window(ph_polish *polish, SDL_Window *window)
{
    char line[160];

    if (!polish)
        return;
    capture_window(window, &polish->place);
    if (!polish->place.valid)
        return;
    if (ph_placement_format(&polish->place, line, sizeof line))
        ph_config_write_line("window-placement", line);
}

void ph_polish_layout(ph_polish *polish, SDL_Window *window, int video_w, int video_h)
{
    SDL_Rect bounds;
    int display;

    if (!polish || !polish->place.one_to_one || polish->place.fullscreen || !window)
        return;
    if (video_w <= 0 || video_h <= 0)
        return;
    if (polish->layout_w == video_w && polish->layout_h == video_h)
        return;
    display = SDL_GetWindowDisplayIndex(window);
    if (display < 0)
        display = 0;
    if (SDL_GetDisplayUsableBounds(display, &bounds) != 0) {
        bounds.x = bounds.y = 0;
        bounds.w = video_w;
        bounds.h = video_h;
    }
    {
        ph_window_insets insets = {0, 0, 0, 0};
        int top = 0, left = 0, bottom = 0, right = 0;
        int cur_x = 0, cur_y = 0, cur_w = 0, cur_h = 0;
        int inner_w, inner_h;
        bool center = polish->layout_w <= 0 ||
                      ((video_w > video_h) != (polish->layout_w > polish->layout_h));

        if (SDL_GetWindowBordersSize(window, &top, &left, &bottom, &right) == 0 && top >= 0 &&
            left >= 0 && bottom >= 0 && right >= 0) {
            insets.top = top;
            insets.left = left;
            insets.bottom = bottom;
            insets.right = right;
        }
        inner_w = bounds.w - insets.left - insets.right;
        inner_h = bounds.h - insets.top - insets.bottom - PH_WINDOW_BAR_PX;
        if (inner_w < 1)
            inner_w = 1;
        if (inner_h < 1)
            inner_h = 1;
        SDL_GetWindowPosition(window, &cur_x, &cur_y);
        SDL_GetWindowSize(window, &cur_w, &cur_h);
        ph_chrome_one_to_one(video_w, video_h, inner_w, inner_h, &polish->place.w, &polish->place.h);
        polish->place.h += PH_WINDOW_BAR_PX;
        ph_chrome_place_client(polish->place.w, polish->place.h, bounds.x, bounds.y, bounds.w,
                               bounds.h, &insets, cur_x, cur_y, cur_w, cur_h, center,
                               &polish->place.x, &polish->place.y);
    }
    polish->place.valid = true;
    polish->layout_w = video_w;
    polish->layout_h = video_h;
    ph_chrome_apply(window, &polish->place);
}

bool ph_polish_admit(ph_polish *polish, const char *device_id, const char *name,
                     const char *model)
{
    ph_gate_decision decision;
    bool admit = false;

    if (!polish)
        return true;
    pthread_mutex_lock(&polish->lock);
    if (!device_id || !device_id[0] ||
        (polish->pin_required && strncmp(device_id, "key:", 4))) {
        bool allowed = !polish->pin_required;
        pthread_mutex_unlock(&polish->lock);
        return allowed;
    }
    decision = ph_gate_decide(polish->gate, device_id, name, model);
    if (decision == PH_GATE_ADMIT) {
        if (polish->current_id[0] && strcmp(polish->current_id, device_id))
            ph_devices_disconnect(polish->devices, polish->current_id);
        snprintf(polish->current_id, sizeof polish->current_id, "%s", device_id ? device_id : "");
        ph_devices_upsert(polish->devices, device_id, name, model, PH_TRANSPORT_WIFI);
        polish->pin[0] = '\0';
        polish->typed[0] = '\0';
        admit = true;
    } else if (decision == PH_GATE_PIN) {
        const char *pin = ph_gate_pending_pin(polish->gate);
        snprintf(polish->pin, sizeof polish->pin, "%s", pin ? pin : "");
        polish->typed[0] = '\0';
        PH_LOGI("Screen Mirroring device awaiting local approval");
    } else {
        polish->pin[0] = '\0';
        PH_LOGW("rejected connection from %s", device_id ? device_id : "?");
    }
    pthread_mutex_unlock(&polish->lock);
    return admit;
}

void ph_polish_disconnected(ph_polish *polish)
{
    if (!polish)
        return;
    pthread_mutex_lock(&polish->lock);
    if (polish->current_id[0])
        ph_devices_disconnect(polish->devices, polish->current_id);
    polish->current_id[0] = '\0';
    cancel_touch_locked(polish);
    pthread_mutex_unlock(&polish->lock);
}

bool ph_polish_accepts_video(ph_polish *polish)
{
    const char *active;
    bool ok = true;

    if (!polish)
        return true;
    pthread_mutex_lock(&polish->lock);
    active = ph_devices_active_id(polish->devices);
    if (active && polish->current_id[0])
        ok = strcmp(active, polish->current_id) == 0;
    pthread_mutex_unlock(&polish->lock);
    return ok;
}

void ph_polish_usb_present(ph_polish *polish, bool present)
{
    if (!polish)
        return;
    pthread_mutex_lock(&polish->lock);
    if (present) {
        ph_devices_upsert(polish->devices, "usb", "USB screen", "", PH_TRANSPORT_USB);
        ph_devices_select(polish->devices, "usb");
    } else {
        ph_devices_disconnect(polish->devices, "usb");
    }
    pthread_mutex_unlock(&polish->lock);
}

bool ph_polish_accepts_usb(ph_polish *polish)
{
    const char *active;
    bool ok = false;

    if (!polish)
        return true;
    pthread_mutex_lock(&polish->lock);
    active = ph_devices_active_id(polish->devices);
    ok = active && strcmp(active, "usb") == 0;
    pthread_mutex_unlock(&polish->lock);
    return ok;
}

void ph_polish_sessions(ph_polish *p, ph_session_state *out)
{
    memset(out, 0, sizeof *out);
    if (!p)
        return;
    pthread_mutex_lock(&p->lock);
    out->pin_required = p->pin_required;
    out->count = ph_devices_count(p->devices);
    for (int i = 0; i < out->count; i++) {
        ph_device_view v;
        if (!ph_devices_at(p->devices, i, &v))
            continue;
        ph_session_device *d = &out->devices[i];
        snprintf(d->id, sizeof d->id, "%s", v.id);
        snprintf(d->name, sizeof d->name, "%s", v.name);
        for (size_t j = 0; j < ph_gate_count(p->gate); j++) {
            const char *id, *name;
            if (ph_gate_at(p->gate, j, &id, &name) && !strcmp(id, v.id) && *name) {
                snprintf(d->name, sizeof d->name, "%s", name);
                break;
            }
        }
        d->active = v.active;
        d->connected = v.connected;
        d->usb = v.transport == PH_TRANSPORT_USB;
    }
    const char *id = ph_gate_pending_id(p->gate), *name = ph_gate_pending_name(p->gate);
    if (id && *p->pin) {
        snprintf(out->request_id, sizeof out->request_id, "%s", id);
        snprintf(out->request_name, sizeof out->request_name, "%s", name && *name ? name : id);
        snprintf(out->pin, sizeof out->pin, "%s", p->pin);
    }
    pthread_mutex_unlock(&p->lock);
}
bool ph_polish_select(ph_polish *p, const char *id)
{
    if (!p)
        return false;
    pthread_mutex_lock(&p->lock);
    bool ok = ph_devices_select(p->devices, id);
    pthread_mutex_unlock(&p->lock);
    return ok;
}
bool ph_polish_rename(ph_polish *p, const char *id, const char *name)
{
    if (!p || !name || !*name || strlen(name) > 128 || strpbrk(name, "\r\n\t"))
        return false;
    pthread_mutex_lock(&p->lock);
    bool ok;
    if (ph_gate_rename(p->gate, id, name)) {
        ok = ph_gate_save(p->gate, p->allow_path);
        if (!ok)
            ph_gate_load(p->gate, p->allow_path);
    } else {
        ok = ph_devices_rename(p->devices, id, name);
    }
    pthread_mutex_unlock(&p->lock);
    return ok;
}
bool ph_polish_forget(ph_polish *p, const char *id)
{
    if (!p)
        return false;
    pthread_mutex_lock(&p->lock);
    size_t previous = ph_gate_count(p->gate);
    ph_gate_forget(p->gate, id);
    bool ok = ph_gate_count(p->gate) == previous || ph_gate_save(p->gate, p->allow_path);
    if (ok)
        ph_devices_remove(p->devices, id);
    else
        ph_gate_load(p->gate, p->allow_path);
    pthread_mutex_unlock(&p->lock);
    return ok;
}
bool ph_polish_require_pin(ph_polish *p, bool required)
{
    if (!p || !ph_config_write_line("require-pin", required ? "1" : "0"))
        return false;
    pthread_mutex_lock(&p->lock);
    p->pin_required = required;
    p->pin[0] = p->typed[0] = '\0';
    ph_gate_set_open(p->gate, !required);
    pthread_mutex_unlock(&p->lock);
    return true;
}
bool ph_polish_resolve_request(ph_polish *p, const char *id, const char *pin)
{
    if (!p)
        return false;
    pthread_mutex_lock(&p->lock);
    const char *pending = ph_gate_pending_id(p->gate);
    bool ok = pending && !strcmp(id, pending);
    if (ok) {
        if (!pin)
            ph_gate_reject_pending(p->gate, id);
        else
            ok = ph_gate_submit_pin(p->gate, id, pin);
        if (ok) {
            p->pin[0] = p->typed[0] = 0;
            if (pin && !ph_gate_save(p->gate, p->allow_path)) {
                ph_gate_forget(p->gate, id);
                ok = false;
            }
        }
    }
    pthread_mutex_unlock(&p->lock);
    return ok;
}
bool ph_polish_copy_pin(ph_polish *polish, char *out, size_t out_len)
{
    bool have = false;

    if (!polish || !out || out_len == 0)
        return false;
    pthread_mutex_lock(&polish->lock);
    if (ph_gate_pending_id(polish->gate) && polish->pin[0]) {
        snprintf(out, out_len, "%s", polish->pin);
        have = true;
    }
    pthread_mutex_unlock(&polish->lock);
    return have;
}

static record_packet *take_record_packet(ph_polish *polish)
{
    record_packet *packet = polish->record_head;
    if (packet) {
        polish->record_head = packet->next;
        if (!polish->record_head)
            polish->record_tail = NULL;
        polish->record_bytes -= packet->len;
        polish->record_count--;
    }
    return packet;
}

static const char *queue_record_packet(ph_polish *polish, const uint8_t *data, size_t len,
                                       uint64_t pts_ns)
{
    if (len > RECORD_QUEUE_BYTES - polish->record_bytes || polish->record_count >= RECORD_QUEUE_PACKETS)
        return "Recording stopped because storage could not keep up.";
    record_packet *packet = malloc(sizeof *packet + len);
    if (!packet)
        return "Recording stopped because it ran out of memory.";
    *packet = (record_packet){.len = len, .pts_ns = pts_ns};
    memcpy(packet->data, data, len);
    if (polish->record_tail)
        polish->record_tail->next = packet;
    else
        polish->record_head = packet;
    polish->record_tail = packet;
    polish->record_bytes += len;
    polish->record_count++;
    pthread_cond_signal(&polish->record_wake);
    return NULL;
}

static void *record_video_worker(void *user)
{
    ph_polish *polish = user;
    pthread_mutex_lock(&polish->lock);
    while (true) {
        while (!polish->record_head && !polish->record_stop && !polish->record_failure)
            pthread_cond_wait(&polish->record_wake, &polish->lock);
        record_packet *packet = take_record_packet(polish);
        if (!packet)
            break;
        pthread_mutex_unlock(&polish->lock);
        int rc = ph_record_video(polish->record, packet->data, packet->len, packet->pts_ns,
                                 keyframe_annexb(packet->data, packet->len));
        free(packet);
        pthread_mutex_lock(&polish->lock);
        if (rc < 0) {
            polish->record_failure = rc == PH_RECORD_FORMAT_CHANGED
                ? "Recording stopped because the video format changed."
                : "Recording stopped after a write error. Check available storage.";
            while ((packet = take_record_packet(polish)))
                free(packet);
            break;
        }
    }
    const char *failure = polish->record_failure;
    pthread_mutex_unlock(&polish->lock);
    if (ph_record_close(polish->record) != 0) {
        if (ph_file_size(polish->recording_path) == 0)
            ph_remove(polish->recording_path);
        if (!failure)
            failure = "Recording could not be finalized. Check available storage.";
    }
    pthread_mutex_lock(&polish->lock);
    polish->record_failure = failure;
    polish->record_done = true;
    pthread_mutex_unlock(&polish->lock);
    return NULL;
}

void ph_polish_on_video(ph_polish *polish, ph_src source, const uint8_t *annexb, size_t len,
                        uint64_t pts_ns)
{
    if (!polish || !annexb || len == 0)
        return;
    pthread_mutex_lock(&polish->lock);
    if (polish->stream_source != source) {
        polish->stream_source = source;
        polish->stream_codec = PH_CODEC_UNKNOWN;
    }
    ph_codec detected = polish->stream_codec == PH_CODEC_UNKNOWN
        ? ph_codec_from_annexb(annexb, len) : ph_codec_leading_nal(annexb, len);
    if (detected != PH_CODEC_UNKNOWN)
        polish->stream_codec = detected;
    if (polish->record && !polish->record_stop && !polish->record_failure) {
        if (source != polish->record_source) {
            polish->record_failure = "Recording stopped because the screen source changed.";
        } else if (polish->stream_codec == PH_CODEC_H265) {
            polish->record_failure = "Recording requires an H.264 stream.";
        } else
            polish->record_failure = queue_record_packet(polish, annexb, len, pts_ns);
        if (polish->record_failure)
            pthread_cond_signal(&polish->record_wake);
    }
    pthread_mutex_unlock(&polish->lock);
}

static void toggle_fullscreen(ph_polish *polish, SDL_Window *window)
{
    if (!window)
        return;
    bool fullscreen = (SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN) != 0;
    /* SDL retains the windowed bounds across this transition. */
    if (SDL_SetWindowFullscreen(window, fullscreen ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP) != 0) {
        PH_LOGW("couldn't toggle full screen: %s", SDL_GetError());
        return;
    }
    capture_window(window, &polish->place);
}

static void toggle_top(ph_polish *polish, SDL_Window *window)
{
    capture_window(window, &polish->place);
    polish->place.always_on_top = !polish->place.always_on_top;
    polish->place.valid = true;
    ph_chrome_apply(window, &polish->place);
    PH_LOGI("always on top: %s", polish->place.always_on_top ? "on" : "off");
}

static void toggle_pixels(ph_polish *polish, SDL_Window *window, int video_w, int video_h)
{
    capture_window(window, &polish->place);
    polish->place.one_to_one = !polish->place.one_to_one;
    polish->place.fullscreen = false;
    polish->layout_w = 0;
    polish->layout_h = 0;
    if (polish->place.one_to_one)
        ph_polish_layout(polish, window, video_w, video_h);
    else
        ph_chrome_apply(window, &polish->place);
}

static void queue_paste_text(ph_polish *polish, const char *text, int n)
{
    polish->paste_n = ph_paste_encode(text, polish->paste, PASTE_MAX);
    polish->paste_i = 0;
    PH_LOGI("pasting %d clipboard characters", n);
}

static void queue_paste(ph_polish *polish)
{
    char text[8192];
    int n = ph_paste_clipboard(text, sizeof text);

    if (n < 0) {
        PH_LOGW("clipboard paste unavailable");
        return;
    }
    queue_paste_text(polish, text, n);
}

bool ph_polish_type_clipboard(ph_polish *polish)
{
    char text[8192];
    int n;

    if (!polish)
        return false;
    n = ph_paste_clipboard(text, sizeof text);
    if (n <= 0 || !ph_paste_typeable(text))
        return false;
    queue_paste_text(polish, text, n);
    return polish->paste_n > 0;
}

static bool take_pin_digit(ph_polish *polish, SDL_Keycode key)
{
    int digit = -1;
    const char *pending;

    pthread_mutex_lock(&polish->lock);
    pending = ph_gate_pending_id(polish->gate) && polish->pin[0] ? polish->pin : NULL;
    if (!pending) {
        pthread_mutex_unlock(&polish->lock);
        return false;
    }
    if (key >= SDLK_0 && key <= SDLK_9)
        digit = (int)(key - SDLK_0);
    else if (key == SDLK_KP_0)
        digit = 0;
    else if (key >= SDLK_KP_1 && key <= SDLK_KP_9)
        digit = (int)(key - SDLK_KP_1) + 1;
    else if (key == SDLK_BACKSPACE) {
        size_t n = strlen(polish->typed);
        if (n)
            polish->typed[n - 1] = '\0';
        pthread_mutex_unlock(&polish->lock);
        return true;
    } else {
        pthread_mutex_unlock(&polish->lock);
        return false;
    }
    if (strlen(polish->typed) < 4) {
        size_t n = strlen(polish->typed);
        polish->typed[n] = (char)('0' + digit);
        polish->typed[n + 1] = '\0';
    }
    if (strlen(polish->typed) == 4) {
        const char *id = ph_gate_pending_id(polish->gate);
        char candidate[129];
        snprintf(candidate, sizeof candidate, "%s", id ? id : "");
        bool ok = id && ph_gate_submit_pin(polish->gate, candidate, polish->typed);
        polish->typed[0] = '\0';
        if (ok) {
            polish->pin[0] = '\0';
            if (ph_gate_save(polish->gate, polish->allow_path)) {
                PH_LOGI("device allowed; start screen mirroring again");
            } else {
                ph_gate_forget(polish->gate, candidate);
                PH_LOGW("could not save Screen Mirroring approval");
            }
        } else {
            PH_LOGW("PIN did not match");
        }
    }
    pthread_mutex_unlock(&polish->lock);
    return true;
}

static void cycle_device(ph_polish *polish)
{
    int count, active = -1, i;
    ph_device_view view;

    pthread_mutex_lock(&polish->lock);
    count = ph_devices_count(polish->devices);
    if (count <= 0) {
        pthread_mutex_unlock(&polish->lock);
        return;
    }
    for (i = 0; i < count; i++) {
        if (ph_devices_at(polish->devices, i, &view) && view.active)
            active = i;
    }
    for (i = 1; i <= count; i++) {
        int next = (active + i) % count;
        if (ph_devices_at(polish->devices, next, &view) && view.connected &&
            ph_devices_select(polish->devices, view.id)) {
            PH_LOGI("showing %s (%s)", view.name ? view.name : view.id,
                    view.transport == PH_TRANSPORT_USB
                        ? "USB"
                        : (view.kind == PH_DEVICE_IPAD ? "iPad" : "iPhone"));
            break;
        }
    }
    pthread_mutex_unlock(&polish->lock);
}

bool ph_polish_capture_folder(char *path, size_t capacity)
{
    return ph_config_path("Captures", path, capacity) && (ph_mkdir(path) == 0 || errno == EEXIST);
}

/* Reserve the name even if two screenshots are taken in the same second. */
static bool reserve_capture(const char *ext, char *path, size_t capacity)
{
    char folder[512], stamp[40];
    time_t now = time(NULL);
    struct tm when;
#ifdef _WIN32
    localtime_s(&when, &now);
#else
    localtime_r(&now, &when);
#endif
    if (!strftime(stamp, sizeof stamp, "%Y-%m-%d %H-%M-%S", &when) ||
        !ph_polish_capture_folder(folder, sizeof folder))
        return false;
    for (unsigned i = 1; i <= 10000; i++) {
        int n = snprintf(path, capacity, "%s/Porthole %s-%u.%s", folder, stamp, i, ext);
        if (n < 0 || (size_t)n >= capacity)
            return false;
        FILE *file = ph_fopen(path, "wbx");
        if (file) {
            fclose(file);
            return true;
        }
        if (errno != EEXIST)
            return false;
    }
    return false;
}

static bool open_record(ph_polish *polish)
{
    if (!reserve_capture("mp4", polish->recording_path, sizeof polish->recording_path))
        return false;
    ph_record *record = ph_record_open(polish->recording_path);
    if (!record) {
        ph_remove(polish->recording_path);
        return false;
    }
    pthread_mutex_lock(&polish->lock);
    polish->record = record;
    polish->record_source = polish->stream_source;
    polish->record_failure = NULL;
    polish->record_stop = false;
    polish->record_done = false;
    if (pthread_create(&polish->record_thread, NULL, record_video_worker, polish) != 0) {
        polish->record = NULL;
        pthread_mutex_unlock(&polish->lock);
        ph_record_close(record);
        ph_remove(polish->recording_path);
        return false;
    }
    pthread_mutex_unlock(&polish->lock);
    ph_tray_invoke(polish->tray, PH_TRAY_TOGGLE_RECORD);
    polish->capture_notice = "Recording started.";
    return true;
}

void ph_polish_stop_recording(ph_polish *polish)
{
    if (!polish)
        return;
    pthread_mutex_lock(&polish->lock);
    if (!polish->record || polish->record_stop) {
        pthread_mutex_unlock(&polish->lock);
        return;
    }
    polish->record_stop = true;
    pthread_cond_signal(&polish->record_wake);
    pthread_mutex_unlock(&polish->lock);
    polish->capture_notice = "Saving recording…";
    if (ph_tray_recording(polish->tray))
        ph_tray_invoke(polish->tray, PH_TRAY_TOGGLE_RECORD);
}

static void finish_recording(ph_polish *polish, bool wait)
{
    pthread_mutex_lock(&polish->lock);
    bool can_join = polish->record && (wait || polish->record_done);
    pthread_mutex_unlock(&polish->lock);
    if (!can_join)
        return;
    pthread_join(polish->record_thread, NULL);
    pthread_mutex_lock(&polish->lock);
    const char *failure = polish->record_failure;
    polish->record = NULL;
    polish->record_failure = NULL;
    pthread_mutex_unlock(&polish->lock);
    polish->capture_notice = failure ? failure : "Recording saved to Captures.";
    if (ph_tray_recording(polish->tray))
        ph_tray_invoke(polish->tray, PH_TRAY_TOGGLE_RECORD);
}

const char *ph_polish_capture_notice(ph_polish *polish)
{
    if (!polish)
        return NULL;
    finish_recording(polish, false);
    const char *notice = polish->capture_notice;
    polish->capture_notice = NULL;
    return notice;
}

static void save_shot(ph_polish *polish, const struct AVFrame *frame)
{
    char path[640];
    if (!frame || !frame->data[0]) {
        polish->capture_notice = "Start screen sharing to take a screenshot.";
        return;
    }
    if (reserve_capture("png", path, sizeof path)) {
        if (ph_shot_write_png(frame, path) == 0) {
            polish->capture_notice = "Screenshot saved to Captures.";
            return;
        }
        ph_remove(path);
    }
    polish->capture_notice = "Screenshot could not be saved. Check available storage.";
}

bool ph_polish_key(ph_polish *polish, const SDL_KeyboardEvent *event, ph_input *input,
                   SDL_Window *window, int video_w, int video_h, const struct AVFrame *frame,
                   bool hotkeys)
{
    SDL_Keycode key;
    SDL_Scancode sc;
    bool alt;

    (void)input;
    if (!polish || !event)
        return false;
    if (event->type != SDL_KEYDOWN || event->repeat)
        return false;
    key = event->keysym.sym;
    sc = event->keysym.scancode;
    if (take_pin_digit(polish, key))
        return true;
    if (!hotkeys)
        return false;
    alt = (event->keysym.mod & KMOD_LALT) != 0;
    if (sc == SDL_SCANCODE_F8) {
        save_shot(polish, frame);
        return true;
    }
    if (sc == SDL_SCANCODE_F9) {
        pthread_mutex_lock(&polish->lock);
        bool incompatible = polish->stream_codec == PH_CODEC_H265;
        pthread_mutex_unlock(&polish->lock);
        if (polish->record)
            ph_polish_stop_recording(polish);
        else if (!frame || !frame->data[0])
            polish->capture_notice = "Start screen sharing to record.";
        else if (incompatible)
            polish->capture_notice = "Recording requires an H.264 stream.";
        else if (!open_record(polish))
            polish->capture_notice = "Recording could not start. Check available storage.";
        return true;
    }
    if (sc == SDL_SCANCODE_F6) {
        cycle_device(polish);
        return true;
    }
    if (!alt)
        return false;
    if (sc == SDL_SCANCODE_RETURN) {
        toggle_fullscreen(polish, window);
        return true;
    }
    if (sc == SDL_SCANCODE_T) {
        toggle_top(polish, window);
        return true;
    }
    if (sc == SDL_SCANCODE_1) {
        toggle_pixels(polish, window, video_w, video_h);
        return true;
    }
    if (sc == SDL_SCANCODE_V) {
        if (input && input->enabled)
            queue_paste(polish);
        return true;
    }
    if (sc == SDL_SCANCODE_M) {
        bool muted;
        ph_tray_invoke(polish->tray, PH_TRAY_TOGGLE_MUTE);
        muted = ph_tray_muted(polish->tray);
        if (polish->audio)
            ph_audio_set_muted(polish->audio, muted);
        PH_LOGI("PC audio %s", muted ? "muted" : "on");
        return true;
    }
    if (sc == SDL_SCANCODE_EQUALS || sc == SDL_SCANCODE_MINUS) {
        if (polish->audio)
            ph_audio_adjust_volume_db(polish->audio, sc == SDL_SCANCODE_EQUALS ? 2.f : -2.f);
        return true;
    }
    if (sc == SDL_SCANCODE_COMMA || sc == SDL_SCANCODE_PERIOD) {
        struct ph_audio_settings settings;
        int delta = sc == SDL_SCANCODE_PERIOD ? 10 : -10;
        if (polish->audio && ph_audio_settings(polish->audio, &settings))
            ph_audio_set_sync_offset_ms(polish->audio, settings.sync_offset_ms + delta);
        return true;
    }
    return false;
}

void ph_polish_tick(ph_polish *polish, ph_input *input)
{
    ph_paste_event event;

    if (!polish || !input || polish->paste_i >= polish->paste_n)
        return;
    if (!input->enabled) {
        ph_polish_cancel_paste(polish);
        return;
    }
    event = polish->paste[polish->paste_i++];
    ph_input_type(input, event.usage, event.modifiers);
}

void ph_polish_cancel_paste(ph_polish *polish)
{
    if (polish) {
        polish->paste_i = 0;
        polish->paste_n = 0;
    }
}

bool ph_polish_quit(const ph_polish *polish)
{
    return polish && ph_tray_quit_requested(polish->tray);
}

bool ph_polish_precise(ph_polish *polish)
{
    if (!polish)
        return false;
    pthread_mutex_lock(&polish->lock);
    bool precise = polish->precise;
    pthread_mutex_unlock(&polish->lock);
    return precise;
}

bool ph_polish_click(ph_polish *polish, bool down, double nx, double ny, int video_w, int video_h)
{
    if (!polish)
        return false;
    bool on_picture = video_w > 0 && video_h > 0 &&
                      nx >= 0.0 && nx <= 1.0 && ny >= 0.0 && ny <= 1.0;
    pthread_mutex_lock(&polish->lock);
    bool handled = down ? polish->precise && on_picture : polish->pressed;
    if (down && handled) {
        polish->press_x = nx * video_w;
        polish->press_y = ny * video_h;
        polish->press_w = video_w;
        polish->press_h = video_h;
        polish->press_generation = polish->touch_generation;
    }
    polish->pressed = down && handled;
    if (!down && handled && polish->precise && on_picture &&
        polish->press_generation == polish->touch_generation &&
        video_w == polish->press_w && video_h == polish->press_h) {
        if (polish->touch_pending) {
            PH_LOGW("precise touch action queue is busy");
        } else {
            double x = nx * video_w, y = ny * video_h;
            double dx = x - polish->press_x, dy = y - polish->press_y;
            polish->touch = (touch_action){.x1 = polish->press_x, .y1 = polish->press_y,
                                           .x2 = x, .y2 = y,
                                           .generation = polish->touch_generation,
                                           .tap = dx * dx + dy * dy < 64.0};
            polish->touch_pending = true;
            pthread_cond_signal(&polish->touch_wake);
        }
    }
    pthread_mutex_unlock(&polish->lock);
    return handled;
}

bool ph_polish_recording(ph_polish *polish)
{
    return polish && polish->record && !polish->record_stop;
}
