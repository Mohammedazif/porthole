#include "media/shot.h"

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>

#include "core/log.h"
#include "core/upath.h"

static void log_av(const char *what, int err)
{
    char text[AV_ERROR_MAX_STRING_SIZE];

    av_make_error_string(text, sizeof text, err);
    PH_LOGW("%s: %s", what, text);
}

/* One YUV 4:2:0 picture to PNG bytes in memory. Caller frees *out with free(). */
static int encode_png(const struct AVFrame *frame, uint8_t **out, size_t *out_len)
{
    const AVCodec *codec;
    AVCodecContext *ctx = NULL;
    AVFrame *rgb = NULL;
    AVPacket *packet = NULL;
    struct SwsContext *sws = NULL;
    int err = -1;
    int failed = -1;

    *out = NULL;
    *out_len = 0;
    if (!frame || frame->width <= 0 || frame->height <= 0)
        return -1;
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P)
        return -1;
    if (!frame->data[0] || !frame->data[1] || !frame->data[2])
        return -1;

    codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    ctx = avcodec_alloc_context3(codec);
    rgb = av_frame_alloc();
    packet = av_packet_alloc();
    if (!codec || !ctx || !rgb || !packet)
        goto done;
    ctx->width = frame->width;
    ctx->height = frame->height;
    ctx->pix_fmt = AV_PIX_FMT_RGB24;
    ctx->time_base = (AVRational){1, 1};
    if (avcodec_open2(ctx, codec, NULL) < 0) {
        PH_LOGW("couldn't open the PNG encoder");
        goto done;
    }
    rgb->format = AV_PIX_FMT_RGB24;
    rgb->width = frame->width;
    rgb->height = frame->height;
    /* Padded rows: the scaler's SIMD paths write whole blocks past odd widths. */
    if (av_frame_get_buffer(rgb, 64) < 0)
        goto done;
    sws = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
                         frame->width, frame->height, AV_PIX_FMT_RGB24, SWS_BILINEAR, NULL, NULL,
                         NULL);
    if (!sws)
        goto done;
    bool full_range = frame->color_range == AVCOL_RANGE_JPEG || frame->format == AV_PIX_FMT_YUVJ420P;
    /* Match the mirror's SDL2 JPEG, BT.601 and BT.709 modes. */
    int matrix = full_range || frame->colorspace == AVCOL_SPC_BT470BG ||
                         frame->colorspace == AVCOL_SPC_SMPTE170M ? SWS_CS_ITU601 : SWS_CS_ITU709;
    const int *coefficients = sws_getCoefficients(matrix);
    if (sws_setColorspaceDetails(sws, coefficients, full_range, coefficients, 1, 0, 1 << 16, 1 << 16) < 0)
        goto done;
    if (sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0, frame->height,
                  rgb->data, rgb->linesize) <= 0)
        goto done;
    rgb->pts = 0;
    err = avcodec_send_frame(ctx, rgb);
    if (err < 0) {
        log_av("couldn't encode a PNG frame", err);
        goto done;
    }
    err = avcodec_send_frame(ctx, NULL);
    if (err < 0 && err != AVERROR_EOF) {
        log_av("couldn't flush the PNG encoder", err);
        goto done;
    }
    err = avcodec_receive_packet(ctx, packet);
    if (err < 0) {
        log_av("PNG encoder produced no packet", err);
        goto done;
    }
    *out = malloc((size_t)packet->size);
    if (!*out)
        goto done;
    memcpy(*out, packet->data, (size_t)packet->size);
    *out_len = (size_t)packet->size;
    failed = 0;
done:
    sws_freeContext(sws);
    av_packet_free(&packet);
    av_frame_free(&rgb);
    avcodec_free_context(&ctx);
    return failed;
}

int ph_shot_write_png(const struct AVFrame *frame, const char *path)
{
    uint8_t *png = NULL;
    size_t len = 0;
    if (!path || !path[0] || encode_png(frame, &png, &len) != 0)
        return -1;
    FILE *out = ph_fopen(path, "wb");
    if (!out) {
        PH_LOGW("couldn't create PNG %s", ph_log_private(path));
        free(png);
        return -1;
    }
    bool written = fwrite(png, 1, len, out) == len;
    free(png);
    if (fclose(out) != 0 || !written) {
        ph_remove(path);
        return -1;
    }
    return 0;
}

/* The even-aligned rectangle of a YUV 4:2:0 picture, sharing its planes. */
static bool crop_view(const struct AVFrame *frame, int x, int y, int w, int h, AVFrame *view)
{
    if (!frame || x < 0 || y < 0 || w < 2 || h < 2)
        return false;
    if (frame->format != AV_PIX_FMT_YUV420P && frame->format != AV_PIX_FMT_YUVJ420P)
        return false;
    if (frame->width < w || frame->height < h || x > frame->width - w || y > frame->height - h ||
        !frame->data[0] || !frame->data[1] || !frame->data[2])
        return false;
    x &= ~1;
    y &= ~1;
    w &= ~1;
    h &= ~1;
    memset(view, 0, sizeof *view);
    view->format = frame->format;
    view->color_range = frame->color_range;
    view->colorspace = frame->colorspace;
    view->width = w;
    view->height = h;
    view->data[0] = frame->data[0] + (ptrdiff_t)y * frame->linesize[0] + x;
    view->data[1] = frame->data[1] + (ptrdiff_t)(y / 2) * frame->linesize[1] + x / 2;
    view->data[2] = frame->data[2] + (ptrdiff_t)(y / 2) * frame->linesize[2] + x / 2;
    view->linesize[0] = frame->linesize[0];
    view->linesize[1] = frame->linesize[1];
    view->linesize[2] = frame->linesize[2];
    return true;
}

int ph_shot_png_rect(const struct AVFrame *frame, int x, int y, int w, int h, uint8_t **out,
                     size_t *len)
{
    AVFrame view;
    if (!out || !len)
        return -1;
    *out = NULL;
    *len = 0;
    if ((size_t)w * (size_t)h > PH_SHOT_MAX_PIXELS || !crop_view(frame, x, y, w, h, &view))
        return -1;
    /* The crop starts anywhere in the frame's rows: give the scaler aligned planes. */
    AVFrame *copy = av_frame_alloc();
    int result = -1;
    if (copy) {
        copy->format = view.format;
        copy->color_range = view.color_range;
        copy->colorspace = view.colorspace;
        copy->width = view.width;
        copy->height = view.height;
        if (av_frame_get_buffer(copy, 64) == 0) {
            av_image_copy(copy->data, copy->linesize, (const uint8_t **)view.data, view.linesize,
                          (enum AVPixelFormat)view.format, view.width, view.height);
            result = encode_png(copy, out, len);
        }
        av_frame_free(&copy);
    }
    return result;
}

int ph_shot_write_png_rect(const struct AVFrame *frame, int x, int y, int w, int h,
                           const char *path)
{
    AVFrame view;
    if (!crop_view(frame, x, y, w, h, &view))
        return -1;
    return ph_shot_write_png(&view, path);
}
