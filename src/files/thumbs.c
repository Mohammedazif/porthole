#include "files/thumbs.h"

#include "core/metrics.h"
#include "core/upath.h"

#include <ctype.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/display.h>
#include <libswscale/swscale.h>

#ifdef _WIN32
#define COBJMACROS
#include <windows.h>
#include <shobjidl.h>
#endif

#define JOBS 64

enum { JOB_EMPTY, JOB_QUEUED, JOB_WORKING, JOB_DONE };

typedef struct job {
    char path[1024];
    int side, state;
    uint64_t stamp;
    ph_thumb result;
} job;

static struct {
    pthread_mutex_t lock;
    pthread_cond_t wake;
    pthread_t thread;
    bool running;
    atomic_bool stop;
    uint64_t clock;
    job jobs[JOBS];
} T = {.lock = PTHREAD_MUTEX_INITIALIZER, .wake = PTHREAD_COND_INITIALIZER};

static atomic_bool changed;

static bool ends_with_any(const char *name, const char *const *list)
{
    const char *dot = strrchr(name, '.');
    if (!dot || !dot[1] || strlen(dot + 1) > 8)
        return false;
    char ext[10];
    size_t n = 0;
    for (const char *p = dot + 1; *p; p++)
        ext[n++] = (char)tolower((unsigned char)*p);
    ext[n] = 0;
    for (; *list; list++)
        if (!strcmp(ext, *list))
            return true;
    return false;
}

ph_thumb_kind ph_thumbs_kind_of(const char *name)
{
    static const char *const images[] = {"jpg", "jpeg", "png", "gif", "bmp", "tif", "tiff", "webp",
                                         "heic", "heif", "avif", NULL};
    static const char *const videos[] = {"mp4", "mov", "m4v", "mkv", "avi", "webm", "wmv", "3gp",
                                         "mts", "m2ts", "ts", "flv", NULL};
    static const char *const sounds[] = {"mp3", "m4a", "aac", "wav", "flac", "ogg", "opus", "wma",
                                         "aiff", "aif", NULL};
    if (!name)
        return PH_THUMB_OTHER;
    if (ends_with_any(name, images))
        return PH_THUMB_IMAGE;
    if (ends_with_any(name, videos))
        return PH_THUMB_VIDEO;
    if (ends_with_any(name, sounds))
        return PH_THUMB_AUDIO;
    return PH_THUMB_OTHER;
}

#ifdef _WIN32
/* The thumbnail File Explorer shows: only a real thumbnail, never the type
 * icon, so a file without one keeps Porthole's badge. */
static uint8_t *shell_picture(const char *path, int side, int *width, int *height)
{
    static const IID image_factory = {0xbcc18b79, 0xba16, 0x442f,
                                      {0x80, 0xc4, 0x8a, 0x59, 0xc3, 0x0c, 0x46, 0x3b}};
    wchar_t wide[1024];
    if (!MultiByteToWideChar(CP_UTF8, 0, path, -1, wide, (int)(sizeof wide / sizeof wide[0])))
        return NULL;
    for (wchar_t *c = wide; *c; c++)
        if (*c == L'/')
            *c = L'\\';
    IShellItemImageFactory *factory = NULL;
    if (FAILED(SHCreateItemFromParsingName(wide, NULL, &image_factory, (void **)&factory)) || !factory)
        return NULL;
    SIZE size = {side, side};
    HBITMAP bitmap = NULL;
    HRESULT hr = IShellItemImageFactory_GetImage(factory, size,
                                                 SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK |
                                                 SIIGBF_INCACHEONLY, &bitmap);
    IShellItemImageFactory_Release(factory);
    if (FAILED(hr) || !bitmap)
        return NULL;
    BITMAP info;
    uint8_t *pixels = NULL;
    if (GetObject(bitmap, sizeof info, &info) && info.bmWidth > 0 && info.bmHeight > 0 &&
        info.bmWidth <= 4096 && info.bmHeight <= 4096) {
        int w = info.bmWidth, h = info.bmHeight;
        BITMAPINFO bi = {0};
        bi.bmiHeader.biSize = sizeof bi.bmiHeader;
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h; /* top row first */
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB;
        pixels = malloc((size_t)w * (size_t)h * 4);
        HDC dc = GetDC(NULL);
        if (pixels && GetDIBits(dc, bitmap, 0, (UINT)h, pixels, &bi, DIB_RGB_COLORS) == h) {
            bool any_alpha = false;
            for (size_t i = 0; i < (size_t)w * (size_t)h; i++) {
                uint8_t *p = pixels + i * 4, blue = p[0];
                p[0] = p[2];
                p[2] = blue;
                any_alpha |= p[3] != 0;
            }
            if (!any_alpha) /* a plain bitmap: opaque */
                for (size_t i = 0; i < (size_t)w * (size_t)h; i++)
                    pixels[i * 4 + 3] = 255;
            *width = w;
            *height = h;
        } else {
            free(pixels);
            pixels = NULL;
        }
        ReleaseDC(NULL, dc);
    }
    DeleteObject(bitmap);
    return pixels;
}
#endif

static int rotation_of(const AVStream *st)
{
    const uint8_t *matrix = NULL;
#if LIBAVCODEC_VERSION_INT >= AV_VERSION_INT(60, 31, 100) /* coded_side_data, FFmpeg 6.1 */
    const AVPacketSideData *data = av_packet_side_data_get(st->codecpar->coded_side_data,
                                                           st->codecpar->nb_coded_side_data,
                                                           AV_PKT_DATA_DISPLAYMATRIX);
    if (data)
        matrix = data->data;
#else
    matrix = av_stream_get_side_data(st, AV_PKT_DATA_DISPLAYMATRIX, NULL);
#endif
    if (!matrix)
        return 0;
    double angle = av_display_rotation_get((const int32_t *)matrix);
    return angle != angle ? 0 : (int)(angle < 0 ? angle - 0.5 : angle + 0.5);
}

static int stop_thumbnail(void *user)
{
    const uint64_t *deadline = user;
    return atomic_load(&T.stop) || ph_metrics_now_ms() >= *deadline;
}

static uint8_t *decode_frame(AVFormatContext *fmt, int stream, const AVCodec *codec, int side,
                             double duration, uint64_t *deadline, int *width, int *height)
{
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    uint8_t *rgba = NULL;
    if (!ctx || !packet || !frame ||
        avcodec_parameters_to_context(ctx, fmt->streams[stream]->codecpar) < 0)
        goto out;
    ctx->thread_count = 1;
    ctx->max_pixels = INT64_C(64) * 1024 * 1024;
    if (avcodec_open2(ctx, codec, NULL) < 0)
        goto out;
    /* A frame a little way in, past fades from black. */
    if (duration > 4) {
        double at = duration * 0.1 < 10 ? duration * 0.1 : 10;
        av_seek_frame(fmt, -1, (int64_t)(at * AV_TIME_BASE), AVSEEK_FLAG_BACKWARD);
    }
    bool got = false;
    for (int n = 0; n < 600 && !got && !stop_thumbnail(deadline) && av_read_frame(fmt, packet) >= 0; n++) {
        if (packet->stream_index == stream && avcodec_send_packet(ctx, packet) >= 0)
            got = avcodec_receive_frame(ctx, frame) >= 0;
        av_packet_unref(packet);
    }
    if (!got && !stop_thumbnail(deadline) && avcodec_send_packet(ctx, NULL) >= 0)
        got = avcodec_receive_frame(ctx, frame) >= 0;
    if (!got || frame->width <= 0 || frame->height <= 0)
        goto out;
    int w = frame->width, h = frame->height, longest = w > h ? w : h;
    if (longest > side) {
        w = w * side / longest > 0 ? w * side / longest : 1;
        h = h * side / longest > 0 ? h * side / longest : 1;
    }
    struct SwsContext *sws = sws_getContext(frame->width, frame->height, frame->format, w, h,
                                            AV_PIX_FMT_RGBA, SWS_BILINEAR, NULL, NULL, NULL);
    if (!sws)
        goto out;
    rgba = malloc((size_t)w * (size_t)h * 4);
    if (rgba) {
        uint8_t *planes[4] = {rgba, NULL, NULL, NULL};
        int strides[4] = {w * 4, 0, 0, 0};
        sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height,
                  planes, strides);
        *width = w;
        *height = h;
    }
    sws_freeContext(sws);
out:
    av_frame_free(&frame);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
    return rgba;
}

/* Size and length for the details pane, and a frame where Windows gave no
 * picture (or this isn't Windows). */
static void probe(const char *path, int side, ph_thumb *t)
{
    uint64_t deadline = ph_metrics_now_ms() + 3000;
    AVFormatContext *fmt = avformat_alloc_context();
    if (!fmt)
        return;
    fmt->interrupt_callback = (AVIOInterruptCB){stop_thumbnail, &deadline};
    fmt->probesize = 4 * 1024 * 1024;
    fmt->max_analyze_duration = 2 * AV_TIME_BASE;
    AVDictionary *options = NULL;
    if (av_dict_set(&options, "protocol_whitelist", "file", 0) < 0) {
        avformat_free_context(fmt);
        return;
    }
    int opened = avformat_open_input(&fmt, path, NULL, &options);
    av_dict_free(&options);
    if (opened < 0)
        return;
    if (avformat_find_stream_info(fmt, NULL) >= 0) {
        if (t->kind != PH_THUMB_IMAGE && fmt->duration != AV_NOPTS_VALUE && fmt->duration > 0)
            t->duration = (double)fmt->duration / AV_TIME_BASE;
        const AVCodec *codec = NULL;
        int stream = av_find_best_stream(fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
        if (stream >= 0) {
            const AVStream *st = fmt->streams[stream];
            if (t->kind != PH_THUMB_AUDIO) {
                int rotation = rotation_of(st);
                bool turned = rotation == 90 || rotation == -90 || rotation == 270 || rotation == -270;
                t->media_width = turned ? st->codecpar->height : st->codecpar->width;
                t->media_height = turned ? st->codecpar->width : st->codecpar->height;
            }
            if (!t->rgba && codec)
                t->rgba = decode_frame(fmt, stream, codec, side, t->kind == PH_THUMB_VIDEO ? t->duration : 0,
                                       &deadline, &t->width, &t->height);
        }
    }
    avformat_close_input(&fmt);
}

static void render(const char *path, int side, ph_thumb *t)
{
    memset(t, 0, sizeof *t);
    t->kind = ph_thumbs_kind_of(path);
#ifdef _WIN32
    t->rgba = shell_picture(path, side, &t->width, &t->height);
#endif
    if (t->kind != PH_THUMB_OTHER)
        probe(path, side, t);
    if (!t->rgba)
        t->width = t->height = 0;
    t->done = true;
}

static void *worker(void *unused)
{
    (void)unused;
#ifdef _WIN32
    CoInitializeEx(NULL, COINIT_APARTMENTTHREADED);
#endif
    pthread_mutex_lock(&T.lock);
    while (!atomic_load(&T.stop)) {
        job *next = NULL;
        for (int i = 0; i < JOBS; i++)
            if (T.jobs[i].state == JOB_QUEUED && (!next || T.jobs[i].stamp > next->stamp))
                next = &T.jobs[i];
        if (!next) {
            pthread_cond_wait(&T.wake, &T.lock);
            continue;
        }
        /* Newest first: the rows on screen now. */
        next->state = JOB_WORKING;
        char path[sizeof next->path];
        memcpy(path, next->path, sizeof path);
        int side = next->side;
        pthread_mutex_unlock(&T.lock);
        ph_thumb result;
        render(path, side, &result);
        pthread_mutex_lock(&T.lock);
        next->result = result;
        next->state = JOB_DONE;
        atomic_store(&changed, true);
    }
    pthread_mutex_unlock(&T.lock);
#ifdef _WIN32
    CoUninitialize();
#endif
    return NULL;
}

void ph_thumbs_start(void)
{
    pthread_mutex_lock(&T.lock);
    if (!T.running) {
        atomic_store(&T.stop, false);
        T.running = pthread_create(&T.thread, NULL, worker, NULL) == 0;
    }
    pthread_mutex_unlock(&T.lock);
}

void ph_thumbs_stop(void)
{
    pthread_mutex_lock(&T.lock);
    bool running = T.running;
    atomic_store(&T.stop, true);
    pthread_cond_broadcast(&T.wake);
    pthread_mutex_unlock(&T.lock);
    if (running)
        pthread_join(T.thread, NULL);
    pthread_mutex_lock(&T.lock);
    for (int i = 0; i < JOBS; i++) {
        free(T.jobs[i].result.rgba);
        memset(&T.jobs[i], 0, sizeof T.jobs[i]);
    }
    T.running = false;
    pthread_mutex_unlock(&T.lock);
}

bool ph_thumbs_take(const char *path, int side, ph_thumb *out)
{
    memset(out, 0, sizeof *out);
    if (!path || !ph_path_absolute(path) || strlen(path) >= sizeof T.jobs[0].path ||
        side < 1 || side > 4096)
        return false;
    ph_thumbs_start();
    pthread_mutex_lock(&T.lock);
    job *free_slot = NULL, *oldest = NULL;
    for (int i = 0; i < JOBS; i++) {
        job *j = &T.jobs[i];
        if (j->state != JOB_EMPTY && j->side == side && !strcmp(j->path, path)) {
            if (j->state == JOB_DONE) {
                *out = j->result;
                memset(j, 0, sizeof *j);
                pthread_mutex_unlock(&T.lock);
                return true;
            }
            j->stamp = ++T.clock;
            pthread_mutex_unlock(&T.lock);
            return false;
        }
        if (j->state == JOB_EMPTY && !free_slot)
            free_slot = j;
        if ((j->state == JOB_QUEUED || j->state == JOB_DONE) && (!oldest || j->stamp < oldest->stamp))
            oldest = j;
    }
    job *slot = free_slot ? free_slot : oldest;
    if (slot) {
        free(slot->result.rgba);
        memset(slot, 0, sizeof *slot);
        memcpy(slot->path, path, strlen(path) + 1);
        slot->side = side;
        slot->state = JOB_QUEUED;
        slot->stamp = ++T.clock;
        pthread_cond_signal(&T.wake);
    }
    pthread_mutex_unlock(&T.lock);
    return false;
}

bool ph_thumbs_changed(void)
{
    return atomic_exchange(&changed, false);
}
