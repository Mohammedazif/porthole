/* YUV 4:2:0 still -> PNG signature and IHDR size. */
#ifdef main
#undef main
#endif
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>

#include "media/shot.h"
#include "temp_path.h"

static int g_failures;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            fprintf(stderr, "%s:%d: CHECK failed: %s\n", __FILE__, __LINE__, #cond);               \
            g_failures++;                                                                          \
        }                                                                                          \
    } while (0)

static uint32_t be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | p[3];
}

static AVFrame *yuv_frame(int format)
{
    AVFrame *frame = av_frame_alloc();
    int y, x;

    if (!frame)
        return NULL;
    frame->format = format;
    frame->width = 16;
    frame->height = 16;
    if (av_frame_get_buffer(frame, 16) < 0) {
        av_frame_free(&frame);
        return NULL;
    }
    for (y = 0; y < 16; y++) {
        uint8_t *row = frame->data[0] + y * frame->linesize[0];
        for (x = 0; x < 16; x++)
            row[x] = (uint8_t)(16 + x + y);
    }
    for (y = 0; y < 8; y++) {
        memset(frame->data[1] + y * frame->linesize[1], 90, 8);
        memset(frame->data[2] + y * frame->linesize[2], 160, 8);
    }
    return frame;
}

static void expect_png(const char *path)
{
    static const uint8_t sig[8] = {137, 80, 78, 71, 13, 10, 26, 10};
    uint8_t buf[24];
    FILE *file = fopen(path, "rb");

    CHECK(file);
    if (!file)
        return;
    CHECK(fread(buf, 1, sizeof buf, file) == sizeof buf);
    fclose(file);
    CHECK(memcmp(buf, sig, 8) == 0);
    CHECK(memcmp(buf + 12, "IHDR", 4) == 0);
    CHECK(be32(buf + 16) == 16 && be32(buf + 20) == 16);
}

static void write_one(int format)
{
    char path[1024];
    AVFrame *frame = yuv_frame(format);
    int fd = ph_test_temp_file(path, sizeof path);

    CHECK(frame && fd >= 0);
    if (fd >= 0)
        close(fd);
    if (frame && fd >= 0) {
        CHECK(ph_shot_write_png(frame, path) == 0);
        expect_png(path);
    }
    if (fd >= 0)
        remove(path);
    av_frame_free(&frame);
}

/* PNG bytes back to RGB24. */
static AVFrame *decode_png(const uint8_t *png, size_t len)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_PNG);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    AVPacket *packet = av_packet_alloc();
    AVFrame *frame = av_frame_alloc();
    CHECK(codec && ctx && packet && frame);
    CHECK(avcodec_open2(ctx, codec, NULL) == 0);
    CHECK(av_new_packet(packet, (int)len) == 0);
    memcpy(packet->data, png, len);
    CHECK(avcodec_send_packet(ctx, packet) == 0);
    CHECK(avcodec_receive_frame(ctx, frame) == 0);
    CHECK(frame->format == AV_PIX_FMT_RGB24);
    av_packet_free(&packet);
    avcodec_free_context(&ctx);
    return frame;
}

/* Screen snip copies: the chosen rectangle, in memory, pixel for pixel the same as
 * those pixels of the whole picture. Four coloured quadrants make a wrong offset show. */
static void test_png_rect(void)
{
    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = 64;
    frame->height = 48;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    static const uint8_t quad[4][3] = {{60, 90, 200}, {120, 200, 90}, {180, 60, 60}, {230, 140, 150}};
    for (int y = 0; y < 48; y++)
        for (int x = 0; x < 64; x++) {
            int q = (y >= 24) * 2 + (x >= 32);
            frame->data[0][y * frame->linesize[0] + x] = quad[q][0];
            if (!(x & 1) && !(y & 1)) {
                frame->data[1][(y / 2) * frame->linesize[1] + x / 2] = quad[q][1];
                frame->data[2][(y / 2) * frame->linesize[2] + x / 2] = quad[q][2];
            }
        }
    uint8_t *whole = NULL, *part = NULL;
    size_t whole_len = 0, part_len = 0;
    const int crop_x = 26, crop_y = 18, crop_width = 20, crop_height = 16;
    CHECK(ph_shot_png_rect(frame, 0, 0, 64, 48, &whole, &whole_len) == 0);
    CHECK(ph_shot_png_rect(frame, crop_x, crop_y, crop_width, crop_height, &part, &part_len) == 0);
    CHECK(be32(part + 16) == (uint32_t)crop_width && be32(part + 20) == (uint32_t)crop_height);
    AVFrame *a = decode_png(whole, whole_len), *b = decode_png(part, part_len);
    CHECK(b->width == crop_width && b->height == crop_height);
    for (int y = 0; y < crop_height; y++)
        CHECK(memcmp(b->data[0] + y * b->linesize[0],
                     a->data[0] + (y + crop_y) * a->linesize[0] + crop_x * 3,
                     (size_t)crop_width * 3) == 0);
    /* The crop crosses both quadrant boundaries. */
    CHECK(memcmp(b->data[0], b->data[0] + (crop_height - 1) * b->linesize[0], 3) != 0);
    CHECK(memcmp(b->data[0], b->data[0] + (crop_width - 1) * 3, 3) != 0);
    av_frame_free(&a);
    av_frame_free(&b);
    free(whole);
    free(part);
    uint8_t *none = NULL;
    size_t none_len = 1;
    CHECK(ph_shot_png_rect(frame, 60, 40, 8, 8, &none, &none_len) == -1 && !none && !none_len);
    CHECK(ph_shot_png_rect(frame, 0, 0, 1, 1, &none, &none_len) == -1);
    CHECK(ph_shot_png_rect(NULL, 0, 0, 4, 4, &none, &none_len) == -1);
    av_frame_free(&frame);
}

int main(void)
{
    AVFrame *bad = av_frame_alloc();

    CHECK(bad);
    if (bad) {
        bad->format = AV_PIX_FMT_RGB24;
        bad->width = 16;
        bad->height = 16;
        CHECK(ph_shot_write_png(bad, "/tmp/porthole-shot-unused.png") == -1);
        CHECK(ph_shot_write_png(NULL, "/tmp/porthole-shot-unused.png") == -1);
        CHECK(ph_shot_write_png(bad, NULL) == -1);
    }
    av_frame_free(&bad);
    write_one(AV_PIX_FMT_YUV420P);
    write_one(AV_PIX_FMT_YUVJ420P);
    test_png_rect();

    if (g_failures) {
        fprintf(stderr, "%d shot check(s) failed\n", g_failures);
        return 1;
    }
    printf("png signature and 16x16 IHDR passed\n");
    return 0;
}
