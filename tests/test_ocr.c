/* Screen snip text recognition, end to end: text drawn the way the iPhone shows
 * it, cropped from a YUV frame into an in-memory PNG, read by Tesseract through
 * pipes. Exits 77 (skipped) when Tesseract isn't installed on this machine. */
#include <SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavutil/frame.h>
#include <libswscale/swscale.h>

#include "media/ocr.h"
#include "media/shot.h"
#include "core/upath.h"
#include "ui/text.h"
#include "temp_path.h"

#define CHECK(x) do { if (!(x)) { fprintf(stderr, "%s:%d: %s\n", __FILE__, __LINE__, #x); exit(1); } } while (0)

/* Lines of text on white, as a YUV 4:2:0 frame like the decoder's. */
static AVFrame *text_frame(const char *const *lines, int count, int width, int height)
{
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer && ph_text_attach(renderer));
    SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255);
    SDL_RenderClear(renderer);
    for (int i = 0; i < count; i++)
        ph_text_draw(renderer, lines[i], 24, 20 + i * 52, width - 48, PH_TEXT(30, PH_FONT_REGULAR),
                     (SDL_Color){20, 20, 24, 255});
    SDL_RenderPresent(renderer);
    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->format = AV_PIX_FMT_YUV420P;
    frame->width = width;
    frame->height = height;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    struct SwsContext *sws = sws_getContext(width, height, AV_PIX_FMT_RGBA, width, height,
                                            AV_PIX_FMT_YUV420P, SWS_BILINEAR, NULL, NULL, NULL);
    CHECK(sws);
    const uint8_t *src[1] = {surface->pixels};
    int stride[1] = {surface->pitch};
    CHECK(sws_scale(sws, src, stride, 0, height, frame->data, frame->linesize) == height);
    sws_freeContext(sws);
    ph_text_detach(renderer);
    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(surface);
    return frame;
}

static ph_ocr_state read_text(const AVFrame *frame, int x, int y, int w, int h, ph_ocr_result **result)
{
    uint8_t *png = NULL;
    size_t len = 0;
    CHECK(ph_shot_png_rect(frame, x, y, w, h, &png, &len) == 0 && png && len > 8);
    ph_ocr *ocr = ph_ocr_start(png, len);
    free(png);
    CHECK(ocr);
    ph_ocr_state state;
    Uint64 deadline = SDL_GetTicks64() + PH_OCR_TIMEOUT_MS + 5000;
    while ((state = ph_ocr_poll(ocr, result)) == PH_OCR_RUNNING && SDL_GetTicks64() < deadline)
        SDL_Delay(10);
    ph_ocr_cancel(ocr);
    return state;
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    CHECK(SDL_Init(SDL_INIT_VIDEO) == 0);
    /* Too big, or nothing: never started. */
    CHECK(!ph_ocr_start(NULL, 0));
    if (!ph_ocr_available()) {
        puts("ocr: Tesseract isn't installed here; recognition checks skipped");
        SDL_Quit();
        return 77;
    }
    static uint8_t big[8];
    CHECK(!ph_ocr_start(big, PH_OCR_MAX_INPUT + 1));

    /* A short English corpus: a UI label, a tracking number, and several lines. */
    const char *const lines[] = {"Tracking number", "1Z999AA10123456784", "Delivered Quietly",
                                 "Settings  Wi-Fi  Bluetooth"};
    AVFrame *frame = text_frame(lines, 4, 900, 260);
    ph_ocr_result *result = NULL;
    CHECK(read_text(frame, 0, 0, 900, 260, &result) == PH_OCR_DONE && result && result->count > 2);
    char *text = ph_ocr_result_text(result, 0, result->count);
    CHECK(text);
    printf("ocr: read \"%s\"\n", text);
    CHECK(strstr(text, "Tracking number") && strstr(text, "1Z999AA10123456784") &&
          strstr(text, "Delivered Quietly") && strstr(text, "Bluetooth") && strchr(text, '\n'));
    free(text);
    CHECK(!strcmp(result->words[0].text, "Tracking") && !strcmp(result->words[1].text, "number"));
    CHECK(result->words[0].box.x >= 20 && result->words[0].box.x < result->words[1].box.x);
    CHECK(result->words[0].line == result->words[1].line);
    text = ph_ocr_result_text(result, 1, 2);
    CHECK(text && !strcmp(text, "number"));
    free(text);
    CHECK(!ph_ocr_result_text(result, 1, 1));
    CHECK(!ph_ocr_result_text(result, 0, result->count + 1));
    ph_ocr_result_free(result);
    /* Only the chosen part is read. */
    CHECK(read_text(frame, 0, 60, 900, 52, &result) == PH_OCR_DONE && result && result->count == 1);
    CHECK(!strcmp(result->words[0].text, "1Z999AA10123456784"));
    CHECK(result->words[0].box.y >= 0 && result->words[0].box.y + result->words[0].box.h <= 52);
    ph_ocr_result_free(result);
    /* No text: done, and empty. */
    const char *const none[] = {""};
    AVFrame *blank = text_frame(none, 1, 400, 200);
    CHECK(read_text(blank, 0, 0, 400, 200, &result) == PH_OCR_DONE && result && !result->count);
    ph_ocr_result_free(result);
    av_frame_free(&blank);

    /* Cancelled while it reads: stops at once, nothing leaks out. */
    uint8_t *png = NULL;
    size_t len = 0;
    CHECK(ph_shot_png_rect(frame, 0, 0, 900, 260, &png, &len) == 0);
    for (int i = 0; i < 5; i++) {
        ph_ocr *ocr = ph_ocr_start(png, len);
        CHECK(ocr);
        if (i)
            SDL_Delay((Uint32)(i * 20));
        Uint64 started = SDL_GetTicks64();
        ph_ocr_cancel(ocr);
        CHECK(SDL_GetTicks64() - started < 2000);
    }
    CHECK(read_text(frame, 0, 60, 900, 52, &result) == PH_OCR_DONE && result && result->count == 1);
    CHECK(!strcmp(result->words[0].text, "1Z999AA10123456784"));
    ph_ocr_result_free(result);

    /* Tesseract without its English model. */
#ifndef _WIN32
    char empty[1024], exe[1100];
    CHECK(ph_test_temp_dir(empty, sizeof empty));
    const char *path = getenv("PATH");
    exe[0] = 0;
    char dirs[4096];
    snprintf(dirs, sizeof dirs, "%s", path ? path : "/usr/bin");
    for (char *save = NULL, *dir = strtok_r(dirs, ":", &save); dir && !exe[0];
         dir = strtok_r(NULL, ":", &save)) {
        snprintf(exe, sizeof exe, "%s/tesseract", dir);
        FILE *f = fopen(exe, "rb");
        if (f)
            fclose(f);
        else
            exe[0] = 0;
    }
    if (exe[0]) {
        SDL_setenv("PORTHOLE_TESSERACT", exe, 1);
        SDL_setenv("PORTHOLE_TESSDATA", empty, 1);
        ph_ocr *ocr = ph_ocr_start(png, len);
        CHECK(ocr);
        ph_ocr_state state;
        while ((state = ph_ocr_poll(ocr, &result)) == PH_OCR_RUNNING)
            SDL_Delay(10);
        CHECK(state == PH_OCR_NO_MODEL && !result);
        ph_ocr_cancel(ocr);
        SDL_setenv("PORTHOLE_TESSERACT", "", 1);
        SDL_setenv("PORTHOLE_TESSDATA", "", 1);
        puts("ocr: missing English model handled");
    } else
        puts("ocr: missing model check skipped because no PATH executable was found");
    ph_rmdir(empty);
#else
    puts("ocr: missing model check skipped on Windows");
#endif
    free(png);
    av_frame_free(&frame);
    SDL_Quit();
    puts("ocr: label, tracking number, lines, selection, no text and restart after cancellation passed");
    return 0;
}
