/* Exercise the real software-rendered UI, including its modal/phone boundary.
 * Optional --screenshots DIR writes actual app renders for visual review. */
#ifdef _WIN32
#define COBJMACROS
#include <oleacc.h>
#include <SDL_syswm.h>
#endif
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>

#include <SDL.h>
#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>

#include "control/setup.h"
#include "core/config.h"
#include "core/secure_link.h"
#include "core/upath.h"
#include "files/hostclip.h"
#include "files/thumbs.h"
#include "files/places.h"
#include "media/ocr.h"
#include "polish/runtime.h"
#include "temp_path.h"
#include "core/version.h"
#include "ui/control_icons.h"
#include "ui/drawing.h"
#include "ui/text.h"
#include "ui/theme.h"
#include "ui/transfer_card.h"
#include "ui/vendor/qrcodegen.h"
#include "ui/window.h"

#define CHECK(condition) do { if (!(condition)) { \
    fprintf(stderr, "%s:%d: %s (%s)\n", __FILE__, __LINE__, #condition, SDL_GetError()); \
    exit(1); } } while (0)

static void screenshot_renderer(SDL_Renderer *renderer, const char *dir, const char *name)
{
    if (!dir) return;
    int width, height;
    CHECK(SDL_GetRendererOutputSize(renderer, &width, &height) == 0);
    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->width = width; frame->height = height; frame->format = AV_PIX_FMT_RGBA;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    CHECK(SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_RGBA32,
                                frame->data[0], frame->linesize[0]) == 0);
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    CHECK(codec);
    AVCodecContext *ctx = avcodec_alloc_context3(codec);
    CHECK(ctx);
    ctx->width = width; ctx->height = height; ctx->pix_fmt = AV_PIX_FMT_RGBA;
    ctx->time_base = (AVRational){1, 1};
    CHECK(avcodec_open2(ctx, codec, NULL) == 0);
    AVPacket *packet = av_packet_alloc();
    CHECK(packet && avcodec_send_frame(ctx, frame) == 0);
    CHECK(avcodec_receive_packet(ctx, packet) == 0);
    char path[1024];
    CHECK(snprintf(path, sizeof path, "%s/%s.png", dir, name) < (int)sizeof path);
    FILE *file = fopen(path, "wb");
    CHECK(file);
    CHECK(fwrite(packet->data, 1, (size_t)packet->size, file) == (size_t)packet->size);
    CHECK(fclose(file) == 0);
    av_packet_free(&packet); avcodec_free_context(&ctx); av_frame_free(&frame);
}

static void screenshot(ph_window *window, const char *dir, const char *name)
{
    screenshot_renderer(SDL_GetRenderer(SDL_GetWindowFromID(ph_window_id(window))), dir, name);
}

static Uint8 pixel_red(const SDL_Surface *surface, int x, int y)
{
    return ((const Uint8 *)surface->pixels)[y * surface->pitch + x * 4];
}

static void test_scaled_corners_and_icons(SDL_Surface *surface, SDL_Renderer *renderer, float dpi)
{
    CHECK(SDL_RenderSetScale(renderer, dpi, dpi) == 0);
    CHECK(SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255) == 0);
    CHECK(SDL_RenderClear(renderer) == 0);
    SDL_Rect clip = {0, 0, 96, 62};
    CHECK(SDL_RenderSetClipRect(renderer, &clip) == 0);
    ph_ui_round_rect(renderer, (SDL_Rect){12, 12, 48, 28}, 8, (SDL_Color){0, 0, 0, 255});
    ph_ui_round_rect(renderer, (SDL_Rect){92, 42, 20, 20}, 6, (SDL_Color){0, 0, 0, 255});
    ph_icon_draw(renderer, PH_ICON_CLOSE, (SDL_Rect){68, 12, 20, 20}, (SDL_Color){0, 0, 0, 255});
    SDL_Rect actual;
    SDL_RenderGetClipRect(renderer, &actual);
    CHECK(SDL_RenderIsClipEnabled(renderer) && SDL_RectEquals(&clip, &actual));
    float sx, sy;
    SDL_RenderGetScale(renderer, &sx, &sy);
    CHECK(sx == dpi && sy == dpi);
    SDL_RenderPresent(renderer);

    int left = (int)lroundf(12 * dpi), top = left, right = (int)lroundf(60 * dpi);
    int radius = (int)lroundf(8 * dpi);
    CHECK(pixel_red(surface, left, top) == 255);
    for (int x = left + radius; x < right - radius; x++)
        CHECK(pixel_red(surface, x, top) == 0);
    CHECK(pixel_red(surface, (int)(101 * dpi), (int)(53 * dpi)) == 255);
    int corner_pixels = 0, icon_pixels = 0;
    for (int y = 0; y < radius; y++)
        for (int x = 0; x < radius; x++) {
            Uint8 red = pixel_red(surface, left + x, top + y);
            CHECK(red == pixel_red(surface, right - 1 - x, top + y));
            corner_pixels += red > 0 && red < 255;
        }
    for (int y = (int)(12 * dpi); y < (int)(32 * dpi); y++)
        for (int x = (int)(68 * dpi); x < (int)(88 * dpi); x++) {
            Uint8 red = pixel_red(surface, x, y);
            icon_pixels += red > 0 && red < 255;
        }
    CHECK(corner_pixels >= radius && icon_pixels > 8);
    CHECK(SDL_RenderSetClipRect(renderer, NULL) == 0);
}

static void workspace_click(ph_workspace *workspace, int x, int y)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = x;
    event.button.y = y;
    CHECK(ph_workspace_event(workspace, &event, 1.0f));
    event.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_workspace_event(workspace, &event, 1.0f));
}

static void test_short_settings_menu(ph_workspace *workspace, SDL_Renderer *renderer,
                                     const ph_workspace_live *live)
{
    SDL_Rect area = {0, 0, 640, 235};
    ph_workspace_open_section(workspace, 0);
    ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_SETTINGS, live);
    workspace_click(workspace, 45, 20);
    ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_SETTINGS, live);

    SDL_Event end;
    SDL_zero(end);
    end.type = SDL_KEYDOWN;
    end.key.keysym.sym = SDLK_END;
    CHECK(ph_workspace_event(workspace, &end, 1.0f));
    ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_SETTINGS, live);
    workspace_click(workspace, 60, area.h - 20);
    CHECK(ph_workspace_current_section(workspace) == PH_SETTINGS_ABOUT);
}

static void test_scaled_workspace(ph_history *history, const char *dir)
{
    enum { WIDTH = 1120, HEIGHT = 650 };
    const int scales[] = {100, 125, 150, 200};
    for (size_t i = 0; i < SDL_arraysize(scales); i++) {
        ph_workspace *workspace = ph_workspace_create();
        CHECK(workspace);
        ph_workspace_set_history(workspace, history);
        int percent = scales[i], x, y;
        SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(
            0, WIDTH * percent / 100, HEIGHT * percent / 100, 32, SDL_PIXELFORMAT_RGBA32);
        CHECK(surface);
        SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
        CHECK(renderer && ph_text_attach(renderer));
        test_scaled_corners_and_icons(surface, renderer, percent / 100.f);
        SDL_Rect area = {0, 0, WIDTH, HEIGHT};
        ph_workspace_live live = {.pc = "Porthole Windows", .address = "192.0.2.42:47731",
                                  .code = "SAMPLE42", .share_available = true};
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &x, &y) && x < WIDTH * 2 / 3);
        CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_COPY_ADDRESS, &x, &y));
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETUP, &x, &y) && x > WIDTH / 2);
        SDL_RenderPresent(renderer);
        char label[40];
        snprintf(label, sizeof label, "connect-%d-percent", percent);
        screenshot_renderer(renderer, dir, label);

        live.paired = live.connected = live.clipboard_available = true;
        if (percent == 100) {
            // "Unknown" is a valid phone-reported name. It used to render as "iPhone".
            SDL_Rect title = {175, 70, 174, 45};
            Uint32 generic[174 * 45], named[174 * 45];
            ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
            CHECK(SDL_RenderReadPixels(renderer, &title, SDL_PIXELFORMAT_RGBA32, generic, 174 * 4) == 0);
            snprintf(live.phone, sizeof live.phone, "Unknown");
            ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
            CHECK(SDL_RenderReadPixels(renderer, &title, SDL_PIXELFORMAT_RGBA32, named, 174 * 4) == 0);
            CHECK(memcmp(generic, named, sizeof named) != 0);
        }
        snprintf(live.phone, sizeof live.phone, "Unknown");
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &x, &y) && x > WIDTH / 2);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIPBOARD_OPEN, &x, &y));
        SDL_RenderPresent(renderer);
        snprintf(label, sizeof label, "connected-%d-percent", percent);
        screenshot_renderer(renderer, dir, label);
        live.connected = false;
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &x, &y) && x > WIDTH / 2);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &x, &y));
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_REVEAL, &x, &y));
        test_short_settings_menu(workspace, renderer, &live);
        SDL_Rect compact = {0, 0, 320, 288};
        snprintf(live.phone, sizeof live.phone, "A long iPhone name for a narrow Windows layout");
        ph_workspace_draw(workspace, renderer, compact, PH_WORKSPACE_HOME, &live);
        int settings_x, settings_y;
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &settings_x, &settings_y));
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIPBOARD_OPEN, &x, &y));
        CHECK(y < settings_y && x < compact.w);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &x, &y));
        CHECK(y < settings_y && x < compact.w);
        CHECK(!ph_workspace_hover(workspace, 140, 28, 100));
        CHECK(ph_workspace_hover(workspace, 140, 28, 700));
        CHECK(ph_workspace_hover(workspace, -1, -1, 800));

        SDL_Event end = {.key = {.type = SDL_KEYDOWN, .keysym.sym = SDLK_END}};
        CHECK(ph_workspace_event(workspace, &end, 1.0f));
        ph_workspace_draw(workspace, renderer, compact, PH_WORKSPACE_HOME, &live);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &x, &y) && y < compact.h);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_REVEAL, &x, &y) && y < compact.h);
        /* The workspace owns thumbnail textures allocated by this renderer. */
        ph_workspace_destroy(workspace);
        ph_ui_release_drawing(renderer);
        ph_icon_release(renderer);
        ph_text_detach(renderer);
        SDL_DestroyRenderer(renderer);
        SDL_FreeSurface(surface);
    }
}

static bool named_control(ph_workspace *workspace, const char *name, ph_workspace_control *out)
{
    for (int i = 0; i < ph_workspace_accessible_count(workspace); i++)
        if (ph_workspace_accessible_control(workspace, i, out) && !strcmp(out->name, name))
            return true;
    return false;
}

static void click_control(ph_workspace *workspace, const ph_workspace_control *control)
{
    workspace_click(workspace, control->bounds.x + control->bounds.w / 2,
                    control->bounds.y + control->bounds.h / 2);
}

/* The QR code carries the certificate fingerprint, so the pairing screen leaves it out.
 * Connect manually shows everything the iPhone needs typed, fingerprint included. */
static void test_manual_pairing(const char *dir)
{
    const SDL_Rect areas[] = {{0, 0, 1120, 650}, {0, 0, 460, 700}, {0, 0, 352, 760}};
    CHECK(strlen(ph_tls_fingerprint()) == 64);
    for (size_t i = 0; i < SDL_arraysize(areas); i++) {
        SDL_Rect area = areas[i];
        SDL_Surface *surface =
            SDL_CreateRGBSurfaceWithFormat(0, area.w, area.h, 32, SDL_PIXELFORMAT_RGBA32);
        CHECK(surface);
        SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
        CHECK(renderer && ph_text_attach(renderer));
        ph_workspace *workspace = ph_workspace_create();
        CHECK(workspace);
        ph_workspace_live live = {.pc = "Porthole Windows", .address = "192.0.2.42:47731",
                                  .code = "SAMPLE42", .share_available = true};
        ph_workspace_control control;
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(!named_control(workspace, "Copy address", &control));
        CHECK(!named_control(workspace, "Copy connection code", &control));
        CHECK(!named_control(workspace, "Certificate fingerprint", &control));
        CHECK(!named_control(workspace, "Copy certificate fingerprint", &control));
        CHECK(named_control(workspace, "New code", &control));
        CHECK(named_control(workspace, "Connect manually", &control));
        CHECK(control.bounds.x >= 0 && control.bounds.y >= 0 &&
              control.bounds.x + control.bounds.w <= area.w &&
              control.bounds.y + control.bounds.h <= area.h);
        click_control(workspace, &control);

        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(!named_control(workspace, "Connect manually", &control));
        CHECK(named_control(workspace, "Copy address", &control) &&
              !strcmp(control.value, live.address));
        int tip_x = control.bounds.x + control.bounds.w / 2;
        int tip_y = control.bounds.y + control.bounds.h / 2;
        CHECK(!ph_workspace_hover(workspace, tip_x, tip_y, 100));
        CHECK(ph_workspace_hover(workspace, tip_x, tip_y, 700));
        CHECK(ph_workspace_hover(workspace, -1, -1, 800));
        CHECK(named_control(workspace, "Copy connection code", &control) &&
              !strcmp(control.value, live.code));
        CHECK(named_control(workspace, "Copy certificate fingerprint", &control) &&
              !strcmp(control.value, ph_tls_fingerprint()));
        CHECK(control.bounds.y + control.bounds.h <= area.h);
        click_control(workspace, &control);
        char *copied = SDL_GetClipboardText();
        CHECK(copied && !strcmp(copied, ph_tls_fingerprint()));
        SDL_free(copied);
        SDL_RenderPresent(renderer);
        char label[40];
        snprintf(label, sizeof label, "connect-manually-%d", area.w);
        screenshot_renderer(renderer, dir, label);

        /* Pairing finishes the job, so the dialog closes. */
        live.paired = live.connected = true;
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HOME, &live);
        CHECK(!named_control(workspace, "Copy certificate fingerprint", &control));

        ph_workspace_destroy(workspace);
        ph_ui_release_drawing(renderer);
        ph_icon_release(renderer);
        ph_text_detach(renderer);
        SDL_DestroyRenderer(renderer);
        SDL_FreeSurface(surface);
    }
}

/* The switch prompt fits from a phone-sized window to a wide one. */
static void test_switch_prompt(const char *dir)
{
    const SDL_Rect areas[] = {{0, 0, 1120, 650}, {0, 0, 460, 700}, {0, 0, 300, 540}};
    for (size_t i = 0; i < SDL_arraysize(areas); i++) {
        SDL_Rect area = areas[i];
        SDL_Surface *surface =
            SDL_CreateRGBSurfaceWithFormat(0, area.w, area.h, 32, SDL_PIXELFORMAT_RGBA32);
        CHECK(surface);
        SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
        CHECK(renderer && ph_text_attach(renderer));
        ph_workspace *workspace = ph_workspace_create();
        CHECK(workspace);
        ph_workspace_live live = {.pc = "Porthole Windows", .paired = true, .connected = true,
                                  .mirroring = true};
        ph_workspace_control control;
        ph_workspace_set_switch_prompt(workspace, "Work iPhone", "Home iPhone");
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_SWITCH_PHONE, &live);
        const char *const buttons[] = {"Switch", "Not now"};
        const ph_workspace_action actions[] = {PH_WORKSPACE_SWITCH_ACCEPT, PH_WORKSPACE_SWITCH_DECLINE};
        for (size_t b = 0; b < SDL_arraysize(buttons); b++) {
            CHECK(named_control(workspace, buttons[b], &control));
            CHECK(control.bounds.x >= 0 && control.bounds.y >= 0 &&
                  control.bounds.x + control.bounds.w <= area.w &&
                  control.bounds.y + control.bounds.h <= area.h);
            click_control(workspace, &control);
            CHECK(ph_workspace_take_action(workspace, NULL) == actions[b]);
            ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_SWITCH_PHONE, &live);
        }
        SDL_RenderPresent(renderer);
        char label[40];
        snprintf(label, sizeof label, "switch-iphone-%d", area.w);
        screenshot_renderer(renderer, dir, label);
        ph_workspace_destroy(workspace);
        ph_ui_release_drawing(renderer);
        ph_icon_release(renderer);
        ph_text_detach(renderer);
        SDL_DestroyRenderer(renderer);
        SDL_FreeSurface(surface);
    }
}

static bool reddish(const SDL_Surface *surface, SDL_Rect area)
{
    for (int y = area.y; y < area.y + area.h; y++)
        for (int x = area.x; x < area.x + area.w; x++) {
            if (x < 0 || y < 0 || x >= surface->w || y >= surface->h)
                continue;
            const Uint8 *p = (const Uint8 *)surface->pixels + y * surface->pitch + x * 4;
            if (p[0] > 200 && p[1] < 80 && p[2] < 80)
                return true;
        }
    return false;
}

/* File history shows the file's own picture in its row and in the Preview
 * pane, with its details beside it. */
static void test_history_pictures(const char *dir)
{
    char temp[512], photo[600];
    int fd = ph_test_temp_file(temp, sizeof temp);
    CHECK(fd >= 0);
    close(fd);
    CHECK(snprintf(photo, sizeof photo, "%s-Beach.bmp", temp) < (int)sizeof photo);
    SDL_Surface *picture = SDL_CreateRGBSurfaceWithFormat(0, 160, 120, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(picture);
    SDL_FillRect(picture, NULL, SDL_MapRGB(picture->format, 230, 30, 30));
    SDL_Rect lower = {0, 60, 160, 60};
    SDL_FillRect(picture, &lower, SDL_MapRGB(picture->format, 30, 60, 200));
    CHECK(SDL_SaveBMP(picture, photo) == 0);
    SDL_FreeSurface(picture);

    ph_history *history = ph_history_open(NULL);
    CHECK(history);
    ph_file_entry received = {.name = "Beach.bmp", .incoming = true, .bytes = 57654, .confirmed = 57654,
                              .time = (int64_t)time(NULL), .state = PH_TRANSFER_COMPLETE};
    snprintf(received.device, sizeof received.device, "Alex’s iPhone");
    snprintf(received.path, sizeof received.path, "%s", photo);
    CHECK(ph_history_add_file(history, &received));

    ph_workspace *workspace = ph_workspace_create();
    CHECK(workspace);
    ph_workspace_set_history(workspace, history);
    enum { WIDTH = 1120, HEIGHT = 720 };
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, WIDTH, HEIGHT, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer && ph_text_attach(renderer));
    SDL_Rect area = {0, 0, WIDTH, HEIGHT};
    ph_workspace_live live = {.pc = "Porthole Windows", .paired = true, .connected = true};
    snprintf(live.phone, sizeof live.phone, "Alex’s iPhone");
    ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HISTORY, &live);
    /* Click the row (UI_SELECT in workspace.c) to open its Preview and Details panes. */
    enum { HISTORY_ROW = 140 };
    int rx, ry;
    CHECK(ph_workspace_target(workspace, (ph_workspace_action)HISTORY_ROW, &rx, &ry));
    SDL_Event press;
    SDL_zero(press);
    press.type = SDL_MOUSEBUTTONDOWN;
    press.button.button = SDL_BUTTON_LEFT;
    press.button.x = rx;
    press.button.y = ry;
    ph_workspace_event(workspace, &press, 1.f);
    press.type = SDL_MOUSEBUTTONUP;
    ph_workspace_event(workspace, &press, 1.f);
    /* The pictures are made in the background: draw until both are in. */
    bool row = false, preview = false;
    for (int tries = 0; tries < 300 && !(row && preview); tries++) {
        SDL_Delay(10);
        ph_workspace_draw(workspace, renderer, area, PH_WORKSPACE_HISTORY, &live);
        SDL_RenderPresent(renderer);
        row = reddish(surface, (SDL_Rect){0, 0, WIDTH - 380, HEIGHT});
        preview = reddish(surface, (SDL_Rect){WIDTH - 380, 0, 380, HEIGHT});
    }
    CHECK(row && preview);
    int x, y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_OPEN_FILE, &x, &y) && x > WIDTH - 420);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_REVEAL, &x, &y));
    screenshot_renderer(renderer, dir, "file-history-preview");

    ph_workspace_destroy(workspace);
    ph_ui_release_drawing(renderer);
    ph_icon_release(renderer);
    ph_text_detach(renderer);
    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(surface);
    ph_history_close(history);
    remove(photo);
    remove(temp);
}

static void click_at(ph_window *window, int x, int y)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.button = SDL_BUTTON_LEFT;
    event.button.windowID = ph_window_id(window);
    event.button.x = x;
    event.button.y = y;
    CHECK(ph_window_chrome_event(window, &event));
    event.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(window, &event));
}

static void click_workspace(ph_window *window, ph_workspace_action action)
{
    int x, y;
    CHECK(ph_workspace_target(ph_window_workspace(window), action, &x, &y));
    click_at(window, x, y);
}

static void test_unicode_labels(void)
{
    enum { WIDTH = 260, HEIGHT = 26 };
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, WIDTH, HEIGHT, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(surface);
    SDL_Renderer *renderer = SDL_CreateSoftwareRenderer(surface);
    CHECK(renderer && ph_text_attach(renderer));
    const char *const names[] = {"写真.png", "書類.png", "صورة.png", "ملف.png", "📷.png", "📂.png", "??.png"};
    Uint32 pixels[SDL_arraysize(names)][WIDTH * HEIGHT];
    for (size_t i = 0; i < SDL_arraysize(names); i++) {
        CHECK(SDL_SetRenderDrawColor(renderer, 255, 255, 255, 255) == 0);
        CHECK(SDL_RenderClear(renderer) == 0);
        ph_text_draw(renderer, names[i], 0, 0, WIDTH, PH_TEXT(13, PH_FONT_REGULAR),
                     (SDL_Color){0, 0, 0, 255});
        CHECK(SDL_RenderReadPixels(renderer, NULL, SDL_PIXELFORMAT_RGBA32, pixels[i], WIDTH * 4) == 0);
    }
    for (size_t i = 0; i < SDL_arraysize(names); i++)
        for (size_t j = i + 1; j < SDL_arraysize(names); j++)
            CHECK(memcmp(pixels[i], pixels[j], sizeof pixels[i]) != 0);
    ph_text_detach(renderer);
    SDL_DestroyRenderer(renderer);
    SDL_FreeSurface(surface);
}

static void test_receive_card_identity(void)
{
    ph_transfer_card *card = ph_transfer_card_create();
    CHECK(card);
    SDL_Window *window = SDL_GetWindowFromID(ph_transfer_card_id(card));
    CHECK(window);
    ph_transfer_card_set_receive_batch(card, 1);
    ph_transfer_card_receiving(card, "First file", 4, 16, 0, 1, 10);
    int height;
    SDL_GetWindowSize(window, NULL, &height);
    SDL_Event click = {.button = {.type = SDL_MOUSEBUTTONDOWN, .windowID = ph_transfer_card_id(card),
                                  .button = SDL_BUTTON_LEFT, .x = 40, .y = height - 32}};
    CHECK(ph_transfer_card_event(card, &click, 20) && !ph_transfer_card_take_cancel(card));
    ph_transfer_card_set_receive_batch(card, 2);
    ph_transfer_card_receiving(card, "Next file", 4, 16, 0, 1, 30);
    CHECK(ph_transfer_card_event(card, &click, 40) && !ph_transfer_card_take_cancel(card));
    CHECK(ph_transfer_card_event(card, &click, 50));
    ph_transfer_card_set_receive_batch(card, 3);
    CHECK(ph_transfer_card_take_cancel(card) == 2 && !ph_transfer_card_take_cancel(card));
    ph_transfer_card_destroy(card);
}

static void click_role(ph_window *w, const char *name)
{
    ph_workspace *workspace = ph_window_workspace(w);
    for (int i = 0; i < ph_workspace_accessible_count(workspace); i++) {
        ph_workspace_control control;
        if (!ph_workspace_accessible_control(workspace, i, &control) || strcmp(control.name, name))
            continue;
        click_at(w, control.bounds.x + control.bounds.w / 2,
                 control.bounds.y + control.bounds.h / 2);
        return;
    }
    fprintf(stderr, "Missing UI control: %s\n", name);
    exit(1);
}

static void click_shortcut(ph_window *w, int x, int y, SDL_Scancode expected);

static const unsigned char clipboard_image[] = {
    0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a, 0x00, 0x00, 0x00, 0x0d,
    0x49, 0x48, 0x44, 0x52, 0x00, 0x00, 0x00, 0x02, 0x00, 0x00, 0x00, 0x02,
    0x08, 0x02, 0x00, 0x00, 0x00, 0xfd, 0xd4, 0x9a, 0x73, 0x00, 0x00, 0x00,
    0x16, 0x49, 0x44, 0x41, 0x54, 0x78, 0x9c, 0x63, 0x78, 0xe6, 0x66, 0x23,
    0xb2, 0x20, 0x80, 0xc1, 0x3c, 0xef, 0xe1, 0xaf, 0x43, 0xba, 0x00, 0x26,
    0x13, 0x05, 0xdc, 0xeb, 0x07, 0xdf, 0x59, 0x00, 0x00, 0x00, 0x00, 0x49,
    0x45, 0x4e, 0x44, 0xae, 0x42, 0x60, 0x82,
};

static void check_clipboard_thumbnail(SDL_Renderer *renderer)
{
    SDL_Rect thumbnail = {78, 230, 120, 114};
    SDL_Surface *pixels = SDL_CreateRGBSurfaceWithFormat(
        0, thumbnail.w, thumbnail.h, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(pixels);
    CHECK(SDL_RenderReadPixels(renderer, &thumbnail, pixels->format->format,
                               pixels->pixels, pixels->pitch) == 0);
    int colored = 0;
    for (int y = 0; y < pixels->h; y++)
        for (int x = 0; x < pixels->w; x++) {
            const Uint8 *point = (const Uint8 *)pixels->pixels + y * pixels->pitch + x * 4;
            colored += point[0] > 200 && point[1] < 95 && point[2] < 95;
        }
    SDL_FreeSurface(pixels);
    CHECK(colored > 100);
}

static void check_titlebar_brand(SDL_Window *window, bool dark, bool show_wordmark)
{
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    int width, height, pixel_width, pixel_height;
    SDL_GetWindowSize(window, &width, &height);
    CHECK(SDL_GetRendererOutputSize(renderer, &pixel_width, &pixel_height) == 0);
    SDL_Rect tail = {12 * pixel_width / width, 0,
                     88 * pixel_width / width, PH_WINDOW_BAR_PX * pixel_height / height};
    SDL_Surface *pixels = SDL_CreateRGBSurfaceWithFormat(
        0, tail.w, tail.h, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(pixels);
    CHECK(SDL_RenderReadPixels(renderer, &tail, pixels->format->format,
                               pixels->pixels, pixels->pitch) == 0);
    int visible = 0, wordmark = 0;
    int pad = 4 * pixel_height / height;
    int wordmark_start = 38 * pixel_width / width;
    for (int y = 0; y < pixels->h; y++)
        for (int x = 0; x < pixels->w; x++) {
            const Uint8 *point = (const Uint8 *)pixels->pixels + y * pixels->pitch + x * 4;
            if (dark ? point[0] > 180 : point[0] < 90) {
                CHECK(y >= pad - 1 && y < pixels->h - pad + 1);
                visible++;
                if (x >= wordmark_start)
                    wordmark++;
            }
        }
    SDL_FreeSurface(pixels);
    CHECK(visible > 12);
    CHECK(show_wordmark ? wordmark > 12 : wordmark == 0);
}

static void check_titlebar_sharing(SDL_Window *window, bool dark)
{
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    int width, height, pixel_width, pixel_height;
    SDL_GetWindowSize(window, &width, &height);
    CHECK(SDL_GetRendererOutputSize(renderer, &pixel_width, &pixel_height) == 0);
    /* The connection dot follows the compact logo even in a wide sharing window. */
    SDL_Rect point = {42 * pixel_width / width, 16 * pixel_height / height, 1, 1};
    Uint8 pixel[4];
    CHECK(SDL_RenderReadPixels(renderer, &point, SDL_PIXELFORMAT_RGBA32, pixel, sizeof pixel) == 0);
    SDL_Color connected = ph_theme(dark)->positive;
    CHECK(pixel[0] == connected.r && pixel[1] == connected.g && pixel[2] == connected.b);
}

static void check_live_chrome_theme(SDL_Window *window, int toolbar_x, bool dark)
{
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    int width, height, output_width, output_height;
    SDL_GetWindowSize(window, &width, &height);
    CHECK(SDL_GetRendererOutputSize(renderer, &output_width, &output_height) == 0);
    const SDL_Point samples[] = {{2, 2}, {toolbar_x + 3, PH_WINDOW_BAR_PX + 5}};
    for (size_t i = 0; i < SDL_arraysize(samples); i++) {
        SDL_Rect point = {samples[i].x * output_width / width, samples[i].y * output_height / height, 1, 1};
        Uint8 pixel[4];
        CHECK(SDL_RenderReadPixels(renderer, &point, SDL_PIXELFORMAT_RGBA32, pixel, sizeof pixel) == 0);
        CHECK(dark ? pixel[0] < 60 && pixel[1] < 60 && pixel[2] < 60
                   : pixel[0] > 230 && pixel[1] > 230 && pixel[2] > 230);
    }
}

static void check_toolbar_resize(ph_window *w, SDL_Window *window)
{
    int width, height, base_min, toolbar_min;
    SDL_GetWindowMinimumSize(window, NULL, &base_min);
    SDL_SetWindowSize(window, 420, base_min);
    ph_window_redraw(w);
    click_at(w, 420 - 120 - 9 - 64 + 15, 16);
    SDL_GetWindowMinimumSize(window, NULL, &toolbar_min);
    SDL_GetWindowSize(window, &width, &height);
    CHECK(toolbar_min > base_min && height == toolbar_min);
    SDL_SetWindowSize(window, width, base_min);
    SDL_GetWindowSize(window, NULL, &height);
    CHECK(height == toolbar_min);
    click_at(w, width - 30, height - 24); /* Feed scrolling, the last shortcut. */
    uint64_t shortcut = 0;
    CHECK(ph_window_take_workspace_action(w, &shortcut) == PH_WORKSPACE_PHONE_SHORTCUT &&
          shortcut == SDL_SCANCODE_F4);
    click_at(w, width - 120 - 9 - 64 + 15, 16);
    SDL_SetWindowSize(window, 420, base_min);
    SDL_GetWindowSize(window, NULL, &height);
    CHECK(height == base_min);
}

static void check_fullscreen_chrome(ph_window *w, SDL_Window *window)
{
    int width, height, restored_width, restored_height;
    SDL_GetWindowSize(window, &width, NULL);
    click_at(w, width - 120 - 9 - 64 + 15, 16);
    SDL_ShowWindow(window);
    SDL_GetWindowSize(window, &restored_width, &restored_height);
    int toggle_y = PH_WINDOW_BAR_PX + 10 + 4 * 44 + 13 + 20;
    click_at(w, restored_width - 30, toggle_y);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_FULLSCREEN);

    ph_polish *polish = ph_polish_create(NULL);
    CHECK(polish);
    SDL_KeyboardEvent shortcut = {.type = SDL_KEYDOWN,
                                  .keysym = {.scancode = SDL_SCANCODE_RETURN, .mod = KMOD_LALT}};
    CHECK(ph_polish_key(polish, &shortcut, NULL, window, 0, 0, NULL, true));
    CHECK(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
    ph_window_redraw(w);
    SDL_GetWindowSize(window, &width, &height);
    const int fullscreen_width = width;
    double before_x, before_y, after_x, after_y;
    CHECK(ph_window_picture_point(w, width / 2, 2, &before_x, &before_y));
    SDL_Event motion = {.motion = {.type = SDL_MOUSEMOTION, .x = width - 30, .y = toggle_y}};
    CHECK(!ph_window_chrome_event(w, &motion));
    motion.motion.y = 16;
    CHECK(!ph_window_chrome_event(w, &motion));
    motion.motion.y = 1;
    CHECK(ph_window_chrome_event(w, &motion));
    CHECK(!ph_window_picture_point(w, width / 2, 2, &after_x, &after_y));
    motion.motion.y = toggle_y;
    CHECK(ph_window_chrome_event(w, &motion));
    motion.motion.x = width / 2;
    CHECK(!ph_window_chrome_event(w, &motion));
    CHECK(ph_window_picture_point(w, width / 2, 2, &after_x, &after_y));
    CHECK(before_x == after_x && before_y == after_y);

    ph_window_open_settings(w);
    SDL_Event key = {.key = shortcut};
    CHECK(ph_window_chrome_event(w, &key));
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_FULLSCREEN);
    click_workspace(w, PH_WORKSPACE_CLOSE);

    motion.motion.y = 1;
    CHECK(ph_window_chrome_event(w, &motion));
    click_at(w, width - 30, toggle_y);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_FULLSCREEN);
    CHECK(ph_polish_key(polish, &shortcut, NULL, window, 0, 0, NULL, true));
    CHECK(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    SDL_GetWindowSize(window, &width, &height);
    CHECK(width == restored_width && height == restored_height);
    CHECK(ph_polish_key(polish, &shortcut, NULL, window, 0, 0, NULL, true));
    CHECK(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN);
    ph_window_redraw(w);
    motion.motion.x = fullscreen_width - 60;
    CHECK(ph_window_chrome_event(w, &motion));
    click_at(w, fullscreen_width - 20, 16);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_HIDE);
    click_at(w, fullscreen_width - 60, 16);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_FULLSCREEN);
    CHECK(ph_polish_key(polish, &shortcut, NULL, window, 0, 0, NULL, true));
    CHECK(!(SDL_GetWindowFlags(window) & SDL_WINDOW_FULLSCREEN));
    SDL_GetWindowSize(window, &width, &height);
    CHECK(width == restored_width && height == restored_height);
    click_at(w, width - 120 - 9 - 64 + 15, 16);
    SDL_HideWindow(window);
    ph_polish_destroy(polish);
}

static void check_restore_toolbar(ph_window *w, SDL_Window *window)
{
    SDL_SetWindowSize(window, 360, 700);
    SDL_ShowWindow(window);
    ph_window_redraw(w);
    double original_x, original_y;
    CHECK(ph_window_picture_point(w, 180, 360, &original_x, &original_y));
    const int restored_widths[] = {420, 420, 360, 360};
    for (size_t pass = 0; pass < SDL_arraysize(restored_widths); pass++) {
        CHECK(SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) == 0);
        ph_window_redraw(w);
        int fullscreen_width;
        SDL_GetWindowSize(window, &fullscreen_width, NULL);
        SDL_Event motion = {.motion = {.type = SDL_MOUSEMOTION, .x = fullscreen_width - 178, .y = 1}};
        CHECK(ph_window_chrome_event(w, &motion));
        click_at(w, fullscreen_width - 178, 16);
        if (pass == 1)
            click_at(w, fullscreen_width - 178, 16);
        ph_window_tick(w);
        int width, height;
        SDL_GetWindowSize(window, &width, NULL);
        CHECK(width == fullscreen_width);
        CHECK(SDL_SetWindowFullscreen(window, 0) == 0);
        if (pass == 3)
            click_at(w, 360 - 178, 16); /* Switch it back before the restored size is reconciled. */
        ph_window_tick(w);
        ph_window_tick(w);
        SDL_GetWindowSize(window, &width, &height);
        CHECK(width == restored_widths[pass] && height == 700);
        double x, y;
        CHECK(ph_window_picture_point(w, 180, 360, &x, &y));
        CHECK(x == original_x && y == original_y);
    }
    SDL_HideWindow(window);
}

static void check_restore_side_panes(ph_window *w, SDL_Window *window)
{
    SDL_SetWindowSize(window, 360, 700);
    SDL_ShowWindow(window);
    for (int pass = 0; pass < 4; pass++) {
        CHECK(SDL_SetWindowFullscreen(window, SDL_WINDOW_FULLSCREEN_DESKTOP) == 0);
        ph_window_redraw(w);
        int fullscreen_width;
        SDL_GetWindowSize(window, &fullscreen_width, NULL);
        SDL_Event motion = {.motion = {.type = SDL_MOUSEMOTION, .x = fullscreen_width - 210, .y = 1}};
        CHECK(ph_window_chrome_event(w, &motion));
        if (pass == 0) {
            click_at(w, fullscreen_width - 178, 16); /* Toolbar */
            click_at(w, fullscreen_width - 210, 16); /* Settings */
        } else if (pass == 1) {
            click_at(w, fullscreen_width - 146, 16); /* File History replaces Settings. */
        } else if (pass == 2) {
            click_at(w, fullscreen_width - 146, 16); /* Back to Settings. */
            click_at(w, fullscreen_width - 210, 16); /* Close Settings. */
            click_at(w, fullscreen_width - 178, 16); /* Close the toolbar. */
        } else {
            ph_window_open_received_history(w);
        }
        ph_window_tick(w);
        int width, height;
        SDL_GetWindowSize(window, &width, NULL);
        CHECK(width == fullscreen_width);
        CHECK(SDL_SetWindowFullscreen(window, 0) == 0);
        ph_window_tick(w);
        ph_window_tick(w);
        SDL_GetWindowSize(window, &width, &height);
        const int expected[] = {800, 800, 360, 740};
        CHECK(width == expected[pass] && height == 700);
    }
    click_workspace(w, PH_WORKSPACE_CLOSE);
    int width;
    SDL_GetWindowSize(window, &width, NULL);
    CHECK(width == 360);
    SDL_HideWindow(window);
}

static void check_caption_hover_reset(ph_window *w, SDL_Window *window)
{
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    int width, height, output_width, output_height;
    SDL_GetWindowSize(window, &width, &height);
    CHECK(SDL_GetRendererOutputSize(renderer, &output_width, &output_height) == 0);
    SDL_Rect point = {(width - 100) * output_width / width, 8 * output_height / height, 1, 1};
    Uint32 neutral, hovered, after;
    CHECK(SDL_RenderReadPixels(renderer, &point, SDL_PIXELFORMAT_RGBA32, &neutral, sizeof neutral) == 0);
    const Uint8 resets[] = {SDL_WINDOWEVENT_LEAVE, SDL_WINDOWEVENT_FOCUS_LOST, SDL_WINDOWEVENT_MINIMIZED};
    for (size_t i = 0; i < SDL_arraysize(resets); i++) {
        SDL_Event motion = {.motion = {.type = SDL_MOUSEMOTION, .x = width - 100, .y = 8}};
        CHECK(ph_window_chrome_event(w, &motion));
        CHECK(SDL_RenderReadPixels(renderer, &point, SDL_PIXELFORMAT_RGBA32, &hovered, sizeof hovered) == 0);
        CHECK(hovered != neutral);
        SDL_Event state = {.window = {.type = SDL_WINDOWEVENT, .event = resets[i]}};
        ph_window_chrome_event(w, &state);
        ph_window_redraw(w);
        CHECK(SDL_RenderReadPixels(renderer, &point, SDL_PIXELFORMAT_RGBA32, &after, sizeof after) == 0);
        CHECK(after == neutral);
    }
}

static int section_y(int index)
{
    return PH_WINDOW_BAR_PX + 47 + 18 + index * 41 + 19;
}

static void capture_settings_pages(ph_window *w, const char *dir, const char *prefix)
{
    const char *names[] = {"appearance", "screen-and-audio", "controls", "transfers",
                          "notifications", "help", "connection-check", "devices", "about"};
#ifdef _WIN32
    const char *labels[] = {"General", "Screen and audio", "Controls", "Transfers", "Notifications",
                           "Help and shortcuts", "Connection check", "Devices", "About"};
#endif
    SDL_Window *native = SDL_GetWindowFromID(ph_window_id(w));
    ph_workspace *workspace = ph_window_workspace(w);
    SDL_SetWindowSize(native, 1280, 800);
    for (int i = 0; i < (int)SDL_arraysize(names); i++) {
        ph_window_redraw(w);
#ifdef _WIN32
        click_role(w, labels[i]);
#else
        click_at(w, 65, section_y(i));
#endif
        CHECK(ph_workspace_current_section(workspace) == i);
        char name[64];
        snprintf(name, sizeof name, "%s%s", prefix, names[i]);
        screenshot(w, dir, name);
    }
}

static void capture_settings(ph_window *w, const char *dir)
{
    ph_workspace *workspace = ph_window_workspace(w);
    capture_settings_pages(w, dir, "");
    int section = ph_workspace_current_section(workspace);
    ph_window_toggle_statistics(w);
    CHECK(ph_workspace_current_section(workspace) == 6 && ph_window_help_visible(w));
    ph_window_toggle_statistics(w);
    CHECK(ph_workspace_current_section(workspace) == section && ph_window_help_visible(w));
    click_workspace(w, PH_WORKSPACE_CLOSE);
    CHECK(!ph_window_help_visible(w));
    ph_window_toggle_help(w);
    CHECK(ph_workspace_current_section(workspace) == 5);
#ifdef _WIN32
    click_role(w, "Connect your iPhone");
#else
    click_at(w, 350, 335);
#endif
    screenshot(w, dir, "help-guide-open");
#ifdef _WIN32
    click_role(w, "Keyboard shortcuts");
#else
    click_at(w, 350, 263);
#endif
    screenshot(w, dir, "keyboard-shortcuts");
    ph_window_toggle_help(w);
    CHECK(!ph_window_help_visible(w));
}

static void workspace_key(ph_window *window, SDL_Scancode key, SDL_Keymod mod)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_KEYDOWN;
    event.key.windowID = ph_window_id(window);
    event.key.keysym.scancode = key;
    event.key.keysym.sym = SDL_GetKeyFromScancode(key);
    event.key.keysym.mod = mod;
    CHECK(ph_window_chrome_event(window, &event));
}

static void assert_setup_instructions(SDL_Window *window)
{
    SDL_Renderer *renderer = SDL_GetRenderer(window);
    SDL_Rect body = {50, 214, 350, 210};
    uint32_t *pixels = malloc((size_t)body.w * (size_t)body.h * sizeof *pixels);
    SDL_PixelFormat *format = SDL_AllocFormat(SDL_PIXELFORMAT_RGBA8888);
    CHECK(pixels && format);
    CHECK(SDL_RenderReadPixels(renderer, &body, format->format, pixels,
                                body.w * (int)sizeof *pixels) == 0);
    int lines = 0;
    for (int y = 0; y < body.h; y++) {
        int dark = 0;
        for (int x = 0; x < body.w; x++) {
            Uint8 r, g, b;
            SDL_GetRGB(pixels[y * body.w + x], format, &r, &g, &b);
            dark += r < 96 && g < 96 && b < 96;
        }
        if (dark > 24)
            lines++;
    }
    CHECK(lines > 10);
    SDL_FreeFormat(format);
    free(pixels);
}

#ifdef _WIN32
static IAccessible *accessible_root(HWND window)
{
    IAccessible *root = NULL;
    CHECK(SUCCEEDED(AccessibleObjectFromWindow(window, OBJID_CLIENT, &IID_IAccessible,
                                               (void **)&root)) && root);
    LONG count = 0;
    CHECK(IAccessible_get_accChildCount(root, &count) == S_OK && count > 3);
    return root;
}

/* The child with this name, or VT_EMPTY when the window has none. */
static VARIANT accessible_child(IAccessible *root, const wchar_t *wanted)
{
    LONG count = 0;
    CHECK(IAccessible_get_accChildCount(root, &count) == S_OK);
    VARIANT child;
    VariantInit(&child);
    for (LONG i = 1; i <= count; i++) {
        V_VT(&child) = VT_I4;
        V_I4(&child) = i;
        BSTR name = NULL;
        CHECK(IAccessible_get_accName(root, child, &name) == S_OK && name);
        bool match = wcscmp(name, wanted) == 0;
        SysFreeString(name);
        if (match)
            return child;
    }
    VariantInit(&child);
    return child;
}

static void test_windows_accessibility(ph_window *w, SDL_Window *window)
{
    ph_window_show(w);
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    CHECK(SDL_GetWindowWMInfo(window, &info) && info.subsystem == SDL_SYSWM_WINDOWS);
    /* The pairing screen shows only the QR code; Connect manually holds the typed details. */
    IAccessible *root = accessible_root(info.info.win.window);
    VARIANT hidden = accessible_child(root, L"Copy address");
    CHECK(V_VT(&hidden) == VT_EMPTY);
    VARIANT manual = accessible_child(root, L"Connect manually");
    CHECK(V_VT(&manual) == VT_I4);
    CHECK(IAccessible_accDoDefaultAction(root, manual) == S_OK);
    IAccessible_Release(root);

    root = accessible_root(info.info.win.window);
    VARIANT child = accessible_child(root, L"Copy address");
    CHECK(V_VT(&child) == VT_I4);
    VARIANT role;
    CHECK(IAccessible_get_accRole(root, child, &role) == S_OK &&
          V_I4(&role) == ROLE_SYSTEM_PUSHBUTTON);
    BSTR value = NULL;
    CHECK(IAccessible_get_accValue(root, child, &value) == S_OK && value);
    CHECK(!wcscmp(value, L"192.0.2.42:47731"));
    SysFreeString(value);
    CHECK(IAccessible_accDoDefaultAction(root, child) == S_OK);
    char *text = SDL_GetClipboardText();
    CHECK(text && !strcmp(text, "192.0.2.42:47731"));
    SDL_free(text);
    IAccessible_Release(root);
    /* Back to the pairing screen for the review that follows. */
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    ph_window_redraw(w);
    int tx, ty;
    CHECK(!ph_workspace_target(ph_window_workspace(w), PH_WORKSPACE_COPY_ADDRESS, &tx, &ty));
}

static void close_workspace_view(ph_window *w)
{
    click_workspace(w, PH_WORKSPACE_CLOSE);
}

static void set_clipboard_format(UINT format, const void *contents, size_t len)
{
    HGLOBAL memory = GlobalAlloc(GMEM_MOVEABLE, len);
    CHECK(memory);
    void *target = GlobalLock(memory);
    CHECK(target);
    memcpy(target, contents, len);
    GlobalUnlock(memory);
    CHECK(SetClipboardData(format, memory));
}

static void test_multiformat_clipboard(HWND window)
{
    const wchar_t text[] = L"Image caption";
    UINT png = RegisterClipboardFormatW(L"PNG");
    CHECK(png);
    CHECK(OpenClipboard(window));
    CHECK(EmptyClipboard());
    set_clipboard_format(CF_UNICODETEXT, text, sizeof text);
    set_clipboard_format(png, clipboard_image, sizeof clipboard_image);
    CHECK(CloseClipboard());

    ph_hostclip_init();
    char kind;
    void *data;
    size_t len;
    CHECK(ph_hostclip_changed(true, &kind, &data, &len) && kind == 'T');
    free(data);
    CHECK(ph_hostclip_changed(true, &kind, &data, &len) && kind == 'P');
    free(data);
    CHECK(!ph_hostclip_changed(true, &kind, &data, &len));
    ph_hostclip_shutdown();
}

static LRESULT windows_hit_at(HWND window, POINT point)
{
    CHECK(ClientToScreen(window, &point));
    return SendMessageW(window, WM_NCHITTEST, 0, MAKELPARAM(point.x, point.y));
}

static RECT windows_work_area(HWND window)
{
    MONITORINFO monitor = {.cbSize = sizeof monitor};
    CHECK(GetMonitorInfoW(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST), &monitor));
    return monitor.rcWork;
}

static void check_windows_client_bounds(SDL_Window *native, HWND window, RECT expected)
{
    RECT client;
    POINT origin = {0, 0};
    CHECK(GetClientRect(window, &client) && ClientToScreen(window, &origin));
    int pixel_w, pixel_h, output_w, output_h;
    SDL_GetWindowSizeInPixels(native, &pixel_w, &pixel_h);
    CHECK(SDL_GetRendererOutputSize(SDL_GetRenderer(native), &output_w, &output_h) == 0);
    CHECK(pixel_w == client.right && pixel_h == client.bottom);
    CHECK(output_w == pixel_w && output_h == pixel_h);
    OffsetRect(&client, origin.x, origin.y);
    if (!EqualRect(&client, &expected)) {
        fprintf(stderr, "Client (%ld,%ld) to (%ld,%ld), expected (%ld,%ld) to (%ld,%ld)\n",
                client.left, client.top, client.right, client.bottom,
                expected.left, expected.top, expected.right, expected.bottom);
        CHECK(EqualRect(&client, &expected));
    }
}

static void test_caption_pixels(SDL_Window *native, int center)
{
    SDL_Renderer *renderer = SDL_GetRenderer(native);
    int width, height, output_w, output_h;
    SDL_GetWindowSize(native, &width, &height);
    CHECK(SDL_GetRendererOutputSize(renderer, &output_w, &output_h) == 0);
    SDL_Rect box = {(width - center - 9) * output_w / width, 7 * output_h / height,
                    18 * output_w / width, 18 * output_h / height};
    SDL_Surface *pixels = SDL_CreateRGBSurfaceWithFormat(0, box.w, box.h, 32, SDL_PIXELFORMAT_RGBA32);
    CHECK(pixels && SDL_RenderReadPixels(renderer, &box, pixels->format->format,
                                        pixels->pixels, pixels->pitch) == 0);
    Uint8 low = 255, high = 0;
    for (int y = 0; y < pixels->h; y++) {
        for (int x = 0; x < pixels->w; x++) {
            Uint8 red = pixel_red(pixels, x, y);
            low = SDL_min(low, red);
            high = SDL_max(high, red);
        }
    }
    SDL_FreeSurface(pixels);
    CHECK(high - low > 100);
}

static void click_windows_caption(HWND window, WPARAM button, POINT point)
{
    POINT screen = point;
    CHECK(ClientToScreen(window, &screen));
    SendMessageW(window, WM_NCLBUTTONDOWN, button, MAKELPARAM(screen.x, screen.y));
    SendMessageW(window, WM_LBUTTONUP, 0, MAKELPARAM(point.x, point.y));
    SDL_PumpEvents();
}

static void check_windows_caption(SDL_Window *native, HWND window, POINT points[3])
{
    RECT client;
    CHECK(GetClientRect(window, &client));
    int width, height;
    SDL_GetWindowSize(native, &width, &height);
    CHECK(width > 170 && height > PH_WINDOW_BAR_PX);
    const int offsets[] = {115, 69, 23};
    const LRESULT buttons[] = {HTMINBUTTON, HTMAXBUTTON, HTCLOSE};
    for (int i = 0; i < 3; i++) {
        points[i] = (POINT){client.right * (width - offsets[i]) / width,
                            client.bottom * (PH_WINDOW_BAR_PX / 2) / height};
        CHECK(windows_hit_at(window, points[i]) == buttons[i]);
        test_caption_pixels(native, offsets[i]);
    }
}

static void test_windows_caption(SDL_Window *native, HWND window)
{
    POINT points[3];
    check_windows_caption(native, window, points);
    click_windows_caption(window, HTMAXBUTTON, points[1]);
    CHECK(IsZoomed(window));
    check_windows_client_bounds(native, window, windows_work_area(window));
    SendMessageW(window, WM_SYSCOMMAND, SC_RESTORE, 0);
    CHECK(!IsZoomed(window));
    click_windows_caption(window, HTMINBUTTON, points[0]);
    CHECK(IsIconic(window));
    SendMessageW(window, WM_SYSCOMMAND, SC_RESTORE, 0);
    CHECK(!IsIconic(window) && !IsZoomed(window));

    click_windows_caption(window, HTCLOSE, points[2]);
    SDL_Event event;
    bool closed = false;
    while (SDL_PeepEvents(&event, 1, SDL_GETEVENT, SDL_WINDOWEVENT, SDL_WINDOWEVENT) == 1)
        if (event.window.windowID == SDL_GetWindowID(native) && event.window.event == SDL_WINDOWEVENT_CLOSE)
            closed = true;
    CHECK(closed);
    puts("Windows caption pixels, hit targets, maximize, minimize, restore and close passed");
}

static void test_windows_mirror_edges(ph_window *w, SDL_Window *native, HWND hwnd, const AVFrame *frame)
{
    ph_rect square = {0, 0, frame->width, frame->width};
    CHECK(frame->height >= frame->width);
    ph_window_present(w, frame, &square);
    SDL_SetWindowSize(native, 493, 420);
    ph_window_keep_aspect(w); /* An OS placement sends SIZE_CHANGED without a border drag. */
    int width, height;
    SDL_GetWindowSize(native, &width, &height);
    CHECK(width == 493 && height == 420);
    ph_window_redraw(w);
    POINT buttons[3];
    check_windows_caption(native, hwnd, buttons);

    RECT client;
    CHECK(GetClientRect(hwnd, &client));
    CHECK(windows_hit_at(hwnd, (POINT){0, client.bottom / 2}) == HTLEFT);
    CHECK(windows_hit_at(hwnd, (POINT){client.right - 1, client.bottom / 2}) == HTRIGHT);
    CHECK(windows_hit_at(hwnd, (POINT){client.right / 2, 0}) == HTTOP);
    CHECK(windows_hit_at(hwnd, (POINT){client.right / 2, client.bottom - 1}) == HTBOTTOM);
    CHECK(windows_hit_at(hwnd, (POINT){0, 0}) == HTTOPLEFT);
    CHECK(windows_hit_at(hwnd, (POINT){client.right - 1, client.bottom - 1}) == HTBOTTOMRIGHT);

    int dpi = (int)GetDpiForWindow(hwnd);
    RECT proposed = {0, 0, MulDiv(430, dpi, 96), MulDiv(405, dpi, 96)};
    const WPARAM edges[] = {WMSZ_LEFT, WMSZ_RIGHT, WMSZ_TOP, WMSZ_BOTTOM};
    for (size_t i = 0; i < sizeof edges / sizeof *edges; i++) {
        RECT drag = proposed;
        SendMessageW(hwnd, WM_SIZING, edges[i], (LPARAM)&drag);
        CHECK(EqualRect(&drag, &proposed));
    }
    ph_window_clear(w);
    puts("Windows mirror exposes all resize edges and leaves non-interactive sizing alone");
}

static void test_windows_mirror_placement(ph_window *w, SDL_Window *native)
{
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    CHECK(SDL_GetWindowWMInfo(native, &info) && info.subsystem == SDL_SYSWM_WINDOWS);
    HWND hwnd = info.info.win.window;
    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->width = 360;
    frame->height = 780;
    frame->format = AV_PIX_FMT_YUV420P;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    for (int plane = 0; plane < 3; plane++)
        memset(frame->data[plane], plane ? 128 : 100,
               (size_t)frame->linesize[plane] * (plane ? frame->height / 2 : frame->height));
    ph_rect portrait = {0, 0, frame->width, frame->height};
    ph_window_set_status(w, true, true, "on");
    ph_window_show(w);
    ph_window_present(w, frame, &portrait);

    RECT restored;
    CHECK(GetWindowRect(hwnd, &restored));
    int caption_offset = MulDiv(69, (int)GetDpiForWindow(hwnd), 96);
    int caption_y = MulDiv(PH_WINDOW_BAR_PX / 2, (int)GetDpiForWindow(hwnd), 96);
    RECT work = windows_work_area(hwnd);
    click_windows_caption(hwnd, HTMAXBUTTON, (POINT){restored.right - restored.left - caption_offset, caption_y});
    CHECK(IsZoomed(hwnd));
    check_windows_client_bounds(native, hwnd, work);

    /* A video size change while maximized must leave the maximized client area alone. */
    ph_rect square = {0, 0, frame->width, frame->width};
    ph_window_present(w, frame, &square);
    SDL_Delay(500);
    ph_window_tick(w);
    check_windows_client_bounds(native, hwnd, work);
    ph_window_present(w, frame, &portrait);
    click_windows_caption(hwnd, HTMAXBUTTON, (POINT){work.right - work.left - caption_offset, caption_y});
    CHECK(!IsZoomed(hwnd));
    check_windows_client_bounds(native, hwnd, restored);

    /* Use two real HWND rectangles to exercise placement without invoking the Windows 11 shell. */
    int width = work.right - work.left, height = work.bottom - work.top;
    const RECT placements[] = {
        {work.left, work.top, work.left + width / 2, work.bottom},
        {work.left + width / 3, work.top, work.right, work.top + 2 * height / 3},
    };
    for (size_t i = 0; i < SDL_arraysize(placements); i++) {
        RECT rect = placements[i];
        CHECK(SetWindowPos(hwnd, NULL, rect.left, rect.top, rect.right - rect.left, rect.bottom - rect.top,
                           SWP_NOACTIVATE | SWP_NOZORDER));
        SDL_PumpEvents();
        ph_window_keep_aspect(w);
        ph_window_present(w, frame, &portrait);
        ph_window_tick(w);
        check_windows_client_bounds(native, hwnd, rect);
    }
    SDL_RendererInfo renderer;
    CHECK(SDL_GetRendererInfo(SDL_GetRenderer(native), &renderer) == 0);
    printf("Windows mirror maximize, restore and two native placements passed with %s\n", renderer.name);
    av_frame_free(&frame);
}

static void windows_visual_review(ph_window *w, SDL_Window *native, const char *dir)
{
    test_windows_accessibility(w, native);
    ph_window_redraw(w);
    SDL_SysWMinfo info;
    SDL_VERSION(&info.version);
    CHECK(SDL_GetWindowWMInfo(native, &info) && info.subsystem == SDL_SYSWM_WINDOWS);
    test_windows_caption(native, info.info.win.window);
    test_multiformat_clipboard(info.info.win.window);
    SDL_RendererInfo renderer;
    CHECK(SDL_GetRendererInfo(SDL_GetRenderer(native), &renderer) == 0);
    printf("Windows native SDL backend: %s, renderer: %s, window DPI: %u\n",
           SDL_GetCurrentVideoDriver(), renderer.name, (unsigned)GetDpiForWindow(info.info.win.window));

    ph_workspace *workspace = ph_window_workspace(w);
    SDL_SetWindowSize(native, 1280, 800);
    ph_window_redraw(w);
    click_role(w, "Settings");
    click_role(w, "General");
    click_role(w, "Light");
    CHECK(!ph_workspace_dark(workspace));
    close_workspace_view(w);
    screenshot(w, dir, "connect");
    const int sizes[][2] = {{1024, 680}, {460, 740}};
    const char *sizes_names[] = {"connect-1024", "connect-compact"};
    for (size_t i = 0; i < SDL_arraysize(sizes_names); i++) {
        SDL_SetWindowSize(native, sizes[i][0], sizes[i][1]);
        ph_window_redraw(w);
        screenshot(w, dir, sizes_names[i]);
    }
    puts("Pairing window and accessible copy action passed");
    SDL_SetWindowSize(native, 1024, 680);
    ph_window_set_pairing_status(w, PH_ORIGIN_START_LISTENER);
    ph_window_set_pull_hint(w, "");
    int retry_x, retry_y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_RETRY_PAIRING, &retry_x, &retry_y));
    screenshot(w, dir, "pairing-recovery");
    ph_window_set_pairing_status(w, PH_ORIGIN_START_OK);
    ph_window_set_pull_hint(w, "192.0.2.42:47731  SAMPLE42");
    click_role(w, "Settings");
    click_role(w, "Devices");
    CHECK(ph_workspace_current_section(workspace) == PH_SETTINGS_DEVICES);
    screenshot(w, dir, "devices-first-pairing");
    click_role(w, "Pair iPhone");
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_ADD_PHONE);
    click_role(w, "About");
    CHECK(ph_workspace_current_section(workspace) == PH_SETTINGS_ABOUT);
    close_workspace_view(w);

    ph_window_set_code_open(w, false);
    ph_window_set_companion(w, true, false, 72);
    ph_window_set_phone_name(w, "iPhone");
    ph_window_set_clipboard_available(w, true);
    ph_history *history = ph_history_open(NULL);
    CHECK(history);
    ph_workspace_set_history(workspace, history);
    SDL_SetWindowSize(native, 1120, 680);
    ph_window_open_received_history(w);
    screenshot(w, dir, "received-history-empty");
    close_workspace_view(w);
    ph_file_entry sent = {.name = "Boarding pass.pdf", .bytes = 624000, .confirmed = 624000,
                          .state = PH_TRANSFER_COMPLETE};
    ph_file_entry received = {.name = "Café photo.png", .incoming = true, .bytes = 3800000,
                              .confirmed = 3800000, .state = PH_TRANSFER_COMPLETE};
    char folder[1024];
    CHECK(ph_test_temp_dir(folder, sizeof folder));
    CHECK(snprintf(received.path, sizeof received.path, "%s/%s", folder, received.name)
          < (int)sizeof received.path);
    FILE *saved = ph_fopen(received.path, "wb");
    CHECK(saved && fwrite(clipboard_image, sizeof clipboard_image, 1, saved) == 1);
    CHECK(fclose(saved) == 0);
    CHECK(ph_history_add_file(history, &sent) && ph_history_add_file(history, &received));
    SDL_SetWindowSize(native, 1120, 680);
    ph_window_redraw(w);
    screenshot(w, dir, "connected");
    ph_window_set_receiving(w, 0, 1);
    ph_window_set_incoming(w, "Presentation.pdf", 1800000, 4000000);
    screenshot(w, dir, "receiving");
    ph_window_set_incoming(w, "", 0, 0);
    ph_window_set_receiving(w, 0, 0);
    ph_window_open_received_history(w);
    screenshot(w, dir, "received-history");
    click_role(w, received.name);
    screenshot(w, dir, "received-file-detail");
    click_workspace(w, PH_WORKSPACE_REVEAL);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_REVEAL);
    CHECK(ph_place_reveal(received.path, true));
    close_workspace_view(w);
    puts("File history and Explorer reveal with a Unicode filename passed");

    ph_transfer_card *receipt = ph_transfer_card_create();
    CHECK(receipt);
    SDL_Window *receipt_window = SDL_GetWindowFromID(ph_transfer_card_id(receipt));
    CHECK(receipt_window && (SDL_GetWindowFlags(receipt_window) & SDL_WINDOW_ALLOW_HIGHDPI));
    Uint64 now = SDL_GetTicks64();
    ph_transfer_card_set_phone(receipt, "Work iPhone");
    ph_transfer_card_place(receipt, "Downloads");
    ph_transfer_card_show(receipt, received.path, 1, 1, true, now);
    ph_transfer_card_tick(receipt, now + 500);
    screenshot_renderer(SDL_GetRenderer(receipt_window), dir, "receipt-light");
    ph_transfer_card_set_theme(receipt, true);
    ph_transfer_card_tick(receipt, now + 501);
    screenshot_renderer(SDL_GetRenderer(receipt_window), dir, "receipt-dark");
    ph_transfer_card_set_phone(receipt, "Conference Room iPhone 17 Pro Max");
    ph_transfer_card_tick(receipt, now + 502);
    screenshot_renderer(SDL_GetRenderer(receipt_window), dir, "receipt-long-name");
    ph_transfer_card_destroy(receipt);

    SDL_SetWindowSize(native, 1280, 800);
    ph_window_open_settings(w);
    capture_settings(w, dir);
    ph_window_toggle_help(w);
    click_role(w, "Guides");
    click_role(w, "Search help and shortcuts");
    SDL_Event input;
    SDL_zero(input);
    input.type = SDL_TEXTINPUT;
    input.text.windowID = ph_window_id(w);
    snprintf(input.text.text, sizeof input.text.text, "broadcast");
    CHECK(ph_window_chrome_event(w, &input));
    screenshot(w, dir, "help-search-broadcast");
    workspace_key(w, SDL_SCANCODE_A, KMOD_LCTRL);
    snprintf(input.text.text, sizeof input.text.text, "no-matching-guide");
    CHECK(ph_window_chrome_event(w, &input));
    screenshot(w, dir, "help-search-no-results");
    click_role(w, "Controls");
    const ph_control_policy idle_verified = {
        .managed = true, .connected = true, .enabled = true, .verified = true, .screen_only = true
    };
    ph_window_set_input_policy(w, true, idle_verified);
    screenshot(w, dir, "controls-verified-waiting-for-sharing");
    int setup_x, setup_y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETUP, &setup_x, &setup_y));
    click_shortcut(w, setup_x, setup_y, SDL_SCANCODE_F2);
    screenshot(w, dir, "controls-with-setup-button");
    ph_setup setup;
    ph_setup_open(&setup, true, false);
    ph_window_set_setup(w, &setup);
    screenshot(w, dir, "setup-from-settings");
    int client_width;
    SDL_GetWindowSize(native, &client_width, NULL);
    CHECK(ph_window_setup_click(w, client_width - 24, PH_WINDOW_BAR_PX + 24) == PH_SETUP_ACTION_CLOSE);
    ph_setup_close(&setup);
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_help_visible(w) && ph_workspace_current_section(workspace) == 2);
    click_role(w, "Enable PC controls (on)");
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_PAUSE);
    click_role(w, "Feed");
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_FEED);
    click_role(w, "Screen and audio");
    click_role(w, "Keep the iPhone aspect ratio (on)");
    CHECK(!ph_workspace_keep_aspect(workspace));
    click_role(w, "Keep the iPhone aspect ratio (off)");
    CHECK(ph_workspace_keep_aspect(workspace));
    click_role(w, "Notifications");
    click_role(w, "Transfer notifications (on)");
    CHECK(!ph_workspace_notifications(workspace));
    click_role(w, "Transfer notifications (off)");
    CHECK(ph_workspace_notifications(workspace));
    click_role(w, "Transfers");
    CHECK(!ph_workspace_clip_send(workspace) && !ph_workspace_clip_receive(workspace));
    click_role(w, "Clipboard sync (off)");
    CHECK(ph_workspace_clip_send(workspace) && ph_workspace_clip_receive(workspace));
    click_role(w, "Downloads");
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_PICK_FOLDER);
    int history_close_x, history_close_y, clip_close_x, clip_close_y;
    click_workspace(w, PH_WORKSPACE_HISTORY_OPEN);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &history_close_x, &history_close_y));
    close_workspace_view(w);
    CHECK(ph_window_help_visible(w) && ph_workspace_current_section(workspace) == 3);
    click_workspace(w, PH_WORKSPACE_CLIPBOARD_OPEN);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &clip_close_x, &clip_close_y));
    CHECK(history_close_x == clip_close_x && history_close_y == clip_close_y);
    screenshot(w, dir, "clipboard-history-empty");
    CHECK(ph_history_add_clip(history, 'T', "Clipboard sample", 16, true));
    CHECK(ph_history_add_clip(history, 'P', clipboard_image, sizeof clipboard_image, false));
    ph_window_redraw(w);
    screenshot(w, dir, "clipboard-history-with-thumbnail");
    click_role(w, "Select all");
    screenshot(w, dir, "clipboard-history-selected");
    click_role(w, "Deselect all");
    SDL_SetWindowSize(native, 400, 540);
    ph_window_redraw(w);
    screenshot(w, dir, "clipboard-history-compact");
    click_role(w, "Select clipboard item");
    click_role(w, "Delete selected");
    CHECK(ph_history_clip_count(history) == 1 && ph_history_clip(history, 0)->kind == 'T');
    SDL_SetWindowSize(native, 1280, 800);
    ph_window_redraw(w);
    close_workspace_view(w);
    CHECK(ph_window_help_visible(w) && ph_workspace_current_section(workspace) == 3);
    click_role(w, "General");
    if (!ph_config_launch_managed() && !ph_config_launch_at_sign_in()) {
        click_role(w, "Launch at sign-in (off)");
        bool enabled = ph_config_launch_at_sign_in();
        if (enabled)
            click_role(w, "Launch at sign-in (on)");
        bool removed = !ph_config_launch_at_sign_in();
        CHECK(enabled && removed);
    }
    click_role(w, "Dark");
    CHECK(ph_workspace_dark(workspace));
    capture_settings_pages(w, dir, "dark-");
    SDL_SetWindowSize(native, 460, 480);
    ph_window_redraw(w);
    click_role(w, "Settings menu");
    click_role(w, "Devices");
    CHECK(ph_workspace_current_section(workspace) == 7);
    screenshot(w, dir, "devices-compact");
    SDL_SetWindowSize(native, 1280, 800);
    ph_window_redraw(w);
    click_role(w, "General");
    click_role(w, "System");
    char prefs[96];
    CHECK(ph_config_read_line("desktop-preferences", prefs, sizeof prefs) && prefs[0] == '2');
    click_role(w, "Light");
    close_workspace_view(w);
    puts("All Settings pages, themes, Help search and preference actions passed");

    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->width = 360;
    frame->height = 780;
    frame->format = AV_PIX_FMT_YUV420P;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    for (int plane = 0; plane < 3; plane++) {
        for (int y = 0; y < (plane ? frame->height / 2 : frame->height); y++)
            memset(frame->data[plane] + y * frame->linesize[plane], plane ? 128 : 100,
                   (size_t)(plane ? frame->width / 2 : frame->width));
    }
    ph_rect screen = {0, 0, 360, 780};
    ph_window_set_status(w, true, true, "on");
    test_windows_mirror_edges(w, native, info.info.win.window, frame);
    ph_window_present(w, frame, &screen);
    screenshot(w, dir, "sharing");
    ph_window_open_settings(w);
    click_role(w, "Devices");
    CHECK(ph_workspace_current_section(workspace) == 7);
    screenshot(w, dir, "sharing-devices");
    ph_workspace_open_section(workspace, 0);
    ph_window_redraw(w);
    screenshot(w, dir, "sharing-settings");
    ph_workspace_open_section(workspace, 2);
    ph_window_redraw(w);
    const ph_control_policy unverified = {.managed = true, .connected = true, .enabled = true,
                                           .screen_only = true};
    ph_window_set_input_policy(w, true, unverified);
    ph_window_set_status(w, true, false, "Verify Bluetooth on iPhone");
    screenshot(w, dir, "sharing-controls-verification-required");
    ph_control_policy verified = unverified;
    verified.verified = true;
    ph_window_set_input_policy(w, true, verified);
    ph_window_set_status(w, true, true, "on");
    screenshot(w, dir, "sharing-controls");
    close_workspace_view(w);
    CHECK(!ph_window_help_visible(w));
    ph_metrics_snapshot metrics = {.fps_known = true, .fps = 60,
                                   .receive_to_present = {.known = true, .mean_ms = 7.2}};
    ph_window_set_metrics(w, &metrics, 0, 0, 0);
    ph_window_toggle_statistics(w);
    CHECK(ph_workspace_current_section(workspace) == 6);
    screenshot(w, dir, "sharing-statistics");
    close_workspace_view(w);
    av_frame_free(&frame);
    test_scaled_workspace(history, dir);
    ph_workspace_set_history(workspace, NULL);
    ph_history_close(history);
    CHECK(ph_remove(received.path) == 0);
    puts("Screen sharing fixture and 100%, 125%, 150%, 200% raster checks passed");
}
#endif

static void snip_mouse(ph_window *w, Uint32 type, int x, int y)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = type;
    if (type == SDL_MOUSEMOTION) {
        event.motion.windowID = ph_window_id(w);
        event.motion.x = x;
        event.motion.y = y;
        event.motion.state = SDL_BUTTON_LMASK;
    } else {
        event.button.windowID = ph_window_id(w);
        event.button.button = SDL_BUTTON_LEFT;
        event.button.x = x;
        event.button.y = y;
    }
    CHECK(ph_window_chrome_event(w, &event));
}

static bool snip_key(ph_window *w, SDL_Scancode key, SDL_Keymod mod)
{
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_KEYDOWN;
    event.key.windowID = ph_window_id(w);
    event.key.keysym.scancode = key;
    event.key.keysym.sym = SDL_GetKeyFromScancode(key);
    event.key.keysym.mod = mod;
    return ph_window_chrome_event(w, &event);
}

/* Screen snip on the shared picture: a drag, the keyboard, the buttons, and no
 * input leaking to the iPhone. */
static void test_snip_ui(ph_window *w, const AVFrame *frame, const ph_rect *screen, const char *dir)
{
    ph_rect area;
    unsigned serial;
    CHECK(!ph_window_snip_active(w));
    CHECK(ph_window_open_snip(w, frame, screen, true));
    CHECK(ph_window_snip_active(w) && !ph_window_open_snip(w, frame, screen, true));
    screenshot(w, dir, "snip-open");
    /* Every key belongs to the snip, including ones that would go to the iPhone. */
    CHECK(snip_key(w, SDL_SCANCODE_A, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_H, KMOD_LALT));
    SDL_Event text;
    SDL_zero(text);
    text.type = SDL_TEXTINPUT;
    text.text.windowID = ph_window_id(w);
    snprintf(text.text.text, sizeof text.text.text, "a");
    CHECK(ph_window_chrome_event(w, &text));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_NONE);
    /* Drag an area; the press and the move never reach the phone. */
    unsigned before = ph_window_snip_serial(w);
    snip_mouse(w, SDL_MOUSEBUTTONDOWN, 150, 200);
    snip_mouse(w, SDL_MOUSEMOTION, 220, 300);
    snip_mouse(w, SDL_MOUSEMOTION, 300, 400);
    snip_mouse(w, SDL_MOUSEBUTTONUP, 300, 400);
    CHECK(ph_window_snip_serial(w) != before);
    screenshot(w, dir, "snip-selection");
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_COPY_IMAGE);
    CHECK(serial == ph_window_snip_serial(w));
    CHECK(area.x % 2 == 0 && area.y % 2 == 0 && area.w % 2 == 0 && area.h % 2 == 0);
    CHECK(area.x >= 86 && area.x <= 96 && area.y >= 180 && area.y <= 190);
    CHECK(area.w >= 160 && area.w <= 172 && area.h >= 214 && area.h <= 226);
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_NONE);
    unsigned copied_serial = ph_window_snip_serial(w);
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_RIGHT, KMOD_LSHIFT));
    ph_rect queued_crop;
    CHECK(ph_window_take_snip(w, &queued_crop, &serial) == PH_SNIP_COPY_IMAGE);
    CHECK(serial == copied_serial && queued_crop.x == area.x && queued_crop.y == area.y &&
          queued_crop.w == area.w && queued_crop.h == area.h);
    CHECK(snip_key(w, SDL_SCANCODE_LEFT, KMOD_LSHIFT));
    /* Keyboard: move, resize, Copy text with Ctrl+Shift+C. */
    ph_rect moved = area;
    CHECK(snip_key(w, SDL_SCANCODE_RIGHT, KMOD_LSHIFT));
    CHECK(snip_key(w, SDL_SCANCODE_DOWN, KMOD_LCTRL));
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL | KMOD_LSHIFT));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_COPY_ALL_TEXT);
    CHECK(moved.x >= area.x + PH_SNIP_BIG_STEP - 2 && moved.h >= area.h);
    ph_window_snip_note(w, NULL, true);
    screenshot(w, dir, "snip-reading");
    /* Copy text waits while text is read; Copy image never does. */
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL | KMOD_LSHIFT));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_NONE);
    ph_window_snip_note(w, "No text found", false);
    screenshot(w, dir, "snip-no-text");
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_COPY_IMAGE);
    /* Tab reaches the buttons; Enter presses the focused one. */
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_CANCEL);
    /* Read the full visible frame, then copy a dragged word range or all text. */
    CHECK(snip_key(w, SDL_SCANCODE_A, KMOD_LCTRL));
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_READ_TEXT);
    ph_ocr_word words[] = {
        {{50, 218, 110, 60}, "Choose", 1, 1},
        {{185, 218, 105, 60}, "words", 1, 1},
        {{60, 330, 140, 65}, "Next line", 2, 1},
    };
    ph_ocr_result *result = calloc(1, sizeof *result);
    CHECK(result && (result->words = malloc(sizeof words)));
    result->count = SDL_arraysize(words);
    memcpy(result->words, words, sizeof words);
    ph_window_snip_show_text(w, moved, result);
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_NONE);
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_NONE);
    snip_mouse(w, SDL_MOUSEBUTTONDOWN, 270, 225);
    snip_mouse(w, SDL_MOUSEMOTION, 160, 225);
    snip_mouse(w, SDL_MOUSEBUTTONUP, 160, 225);
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_COPY_SELECTED_TEXT);
    char *copied = ph_window_snip_selected_text(w);
    CHECK(copied && !strcmp(copied, "Choose words"));
    free(copied);
    screenshot(w, dir, "snip-text-selection");
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE)); /* Select all */
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_COPY_SELECTED_TEXT);
    copied = ph_window_snip_selected_text(w);
    CHECK(copied && !strcmp(copied, "Choose words\nNext line"));
    free(copied);
    CHECK(snip_key(w, SDL_SCANCODE_LEFT, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_A, KMOD_LCTRL));
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL));
    CHECK(ph_window_take_snip(w, &area, &serial) == PH_SNIP_COPY_SELECTED_TEXT);
    copied = ph_window_snip_selected_text(w);
    CHECK(copied && !strcmp(copied, "Choose words\nNext line"));
    free(copied);
    CHECK(snip_key(w, SDL_SCANCODE_TAB, KMOD_NONE));
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(!ph_window_snip_selected_text(w));
    /* A disconnect while choosing keeps the frozen picture until the snip closes. */
    ph_window_clear(w);
    CHECK(ph_window_snip_active(w));
    double vx, vy;
    CHECK(ph_window_picture_point(w, 230, 390, &vx, &vy));
    CHECK(snip_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_CANCEL);
    ph_window_close_snip(w);
    CHECK(!ph_window_snip_active(w));
    CHECK(!ph_window_picture_point(w, 230, 390, &vx, &vy));
    /* Without OCR installed, Copy text stays off and says why. */
    ph_window_present(w, frame, screen);
    CHECK(ph_window_open_snip(w, frame, screen, false));
    screenshot(w, dir, "snip-no-ocr");
    CHECK(snip_key(w, SDL_SCANCODE_C, KMOD_LCTRL | KMOD_LSHIFT));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_NONE);
    /* Nothing chosen: Copy image takes the whole screen. */
    CHECK(snip_key(w, SDL_SCANCODE_RETURN, KMOD_NONE));
    CHECK(ph_window_take_snip(w, &moved, &serial) == PH_SNIP_COPY_IMAGE);
    CHECK(moved.x == 0 && moved.y == 0 && moved.w == 360 && moved.h == 780);
    ph_window_close_snip(w);
}

static void click_shortcut(ph_window *w, int x, int y, SDL_Scancode expected)
{
    SDL_FlushEvents(SDL_FIRSTEVENT, SDL_LASTEVENT);
    SDL_Event event;
    SDL_zero(event);
    event.type = SDL_MOUSEBUTTONDOWN;
    event.button.windowID = ph_window_id(w);
    event.button.button = SDL_BUTTON_LEFT;
    event.button.x = x; event.button.y = y;
    CHECK(ph_window_chrome_event(w, &event));
    event.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(w, &event));
    SDL_Event queued;
    unsigned int down = 0, up = 0;
    while (SDL_PollEvent(&queued)) {
        if (queued.type == SDL_KEYDOWN || queued.type == SDL_KEYUP) {
            CHECK(queued.key.windowID == ph_window_id(w));
            CHECK(queued.key.keysym.scancode == expected);
            if (queued.type == SDL_KEYDOWN) down++; else up++;
        }
    }
    CHECK(down == 1 && up == 1);
}

int main(int argc, char **argv)
{
    const char *dir = argc == 3 && !strcmp(argv[1], "--screenshots") ? argv[2] : NULL;
#ifdef _WIN32
    bool test_accessibility = argc == 2 && !strcmp(argv[1], "--accessibility");
    bool native_review = argc == 3 && !strcmp(argv[1], "--windows-visual-review");
    bool placement_review = argc == 2 && !strcmp(argv[1], "--windows-placement-review");
    if (native_review)
        dir = argv[2];
    if (native_review || placement_review) {
        SDL_SetHint(SDL_HINT_WINDOWS_DPI_AWARENESS, "permonitorv2");
        SDL_SetHint(SDL_HINT_WINDOWS_DPI_SCALING, "1");
        SDL_setenv("SDL_VIDEODRIVER", "windows", 1);
    }
#else
    const bool test_accessibility = false;
    const bool native_review = false;
    const bool placement_review = false;
#endif
    char config[1024];
    CHECK(ph_test_temp_dir(config, sizeof config));
#ifdef _WIN32
    SDL_setenv("APPDATA", config, 1);
#else
    SDL_setenv("XDG_CONFIG_HOME", config, 1);
#endif
    if (!test_accessibility && !native_review && !placement_review)
        SDL_setenv("SDL_VIDEODRIVER", "dummy", 1);
    if (!placement_review)
        SDL_setenv("SDL_RENDER_DRIVER", "software", 1);
    CHECK(SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) == 0);
    CHECK(ph_config_write_line("desktop-preferences", "2 1 1 1 1 1 1")); /* Old implicit On. */
    ph_window *w = ph_window_create("Porthole v" PORTHOLE_VERSION);
    CHECK(w);
    SDL_Window *native = SDL_GetWindowFromID(ph_window_id(w));
#ifdef _WIN32
    if (placement_review) {
        test_windows_mirror_placement(w, native);
        ph_thumbs_stop();
        ph_window_destroy(w);
        SDL_Quit();
        return 0;
    }
#endif
    SDL_SetWindowSize(native, 460, 740);
    ph_window_set_pull_hint(w, "192.0.2.42:47731  SAMPLE42");
    ph_window_set_pc_name(w, "Porthole Windows");
    ph_window_set_share_available(w, true);
    ph_window_redraw(w);
    if (!native_review && !test_accessibility) {
        check_caption_hover_reset(w, native);
        check_titlebar_brand(native, false, true);
    }
#ifdef _WIN32
    if (native_review || test_accessibility) {
        SDL_SysWMinfo info;
        SDL_VERSION(&info.version);
        CHECK(SDL_GetWindowWMInfo(native, &info) && info.subsystem == SDL_SYSWM_WINDOWS);
        LONG_PTR style = GetWindowLongPtrW(info.info.win.window, GWL_STYLE);
        const LONG_PTR caption = WS_CAPTION | WS_SYSMENU | WS_MINIMIZEBOX | WS_MAXIMIZEBOX;
        CHECK((style & caption) == caption);
        CHECK(!strcmp(SDL_GetWindowTitle(native), PORTHOLE_NAME));
    }
    if (native_review) {
        windows_visual_review(w, native, dir);
        ph_thumbs_stop(); /* as the app does: no picture is made while the process exits */
        ph_window_destroy(w);
        SDL_Quit();
        return 0;
    }
    if (test_accessibility) {
        test_windows_accessibility(w, native);
        ph_thumbs_stop();
        ph_window_destroy(w);
        SDL_Quit();
        puts("Windows accessibility: named controls, roles, values and actions passed");
        return 0;
    }
#endif
    screenshot(w, dir, "01-connect");

    int tx, ty;
    ph_workspace *workspace = ph_window_workspace(w);
    ph_window_open_settings(w);
    ph_workspace_open_section(workspace, PH_SETTINGS_DEVICES);
    ph_window_redraw(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_ADD_PHONE, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_ADD_PHONE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    click_at(w, tx, ty);
    ph_window_set_pull_hint(w, "this-pc:47731  SAMPLE42");
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_RETRY_PAIRING, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_RETRY_PAIRING);
    ph_window_set_pull_hint(w, "192.0.2.42:47731  SAMPLE42");
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETUP, &tx, &ty));
    click_shortcut(w, tx, ty, SDL_SCANCODE_F2);
    /* The pairing screen shows only the QR code; typing details come from Connect manually. */
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_COPY_ADDRESS, &tx, &ty));
    click_role(w, "Connect manually");
    ph_window_redraw(w);
    SDL_Event copy;
    SDL_zero(copy);
    copy.type = SDL_MOUSEBUTTONDOWN;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_COPY_ADDRESS, &tx, &ty));
    copy.button.button = SDL_BUTTON_LEFT; copy.button.x = tx; copy.button.y = ty;
    CHECK(ph_window_chrome_event(w, &copy));
    copy.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(w, &copy));
    char *clipboard = SDL_GetClipboardText();
    CHECK(clipboard && !strcmp(clipboard, "192.0.2.42:47731"));
    SDL_free(clipboard);
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    ph_window_redraw(w);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_COPY_ADDRESS, &tx, &ty));
    /* The tray's Connect manually brings up the same dialog, even from Settings. */
    ph_window_open_settings(w);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    ph_window_open_manual_pairing(w);
    ph_window_redraw(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_COPY_ADDRESS, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_COPY_CODE, &tx, &ty));
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    ph_window_redraw(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    SDL_Event fresh;
    SDL_zero(fresh);
    fresh.type = SDL_MOUSEBUTTONDOWN;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    fresh.button.button = SDL_BUTTON_LEFT; fresh.button.x = tx; fresh.button.y = ty;
    CHECK(ph_window_chrome_event(w, &fresh));
    fresh.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(w, &fresh));
    CHECK(ph_window_take_new_code(w));
    CHECK(!ph_window_take_new_code(w));

    {
        uint8_t qr[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
        uint8_t temp[qrcodegen_BUFFER_LEN_FOR_VERSION(8)];
        char uri[200];
        snprintf(uri, sizeof uri, "porthole://192.0.2.42:47731/SAMPLE42?pin=%s",
                 ph_tls_fingerprint());
        CHECK(strlen(ph_tls_fingerprint()) == 64);
        CHECK(qrcodegen_encodeText(uri, temp, qr,
                                   qrcodegen_Ecc_MEDIUM, 1, 8, qrcodegen_Mask_AUTO, true));
        CHECK(qrcodegen_getSize(qr) >= 21);
        CHECK(qrcodegen_getModule(qr, 0, 0));
    }
    SDL_Event gear;
    SDL_zero(gear);
    gear.type = SDL_MOUSEBUTTONDOWN;
    gear.button.button = SDL_BUTTON_LEFT;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &tx, &ty));
    gear.button.x = tx; gear.button.y = ty;
    CHECK(ph_window_chrome_event(w, &gear));
    gear.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(w, &gear));
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_NONE);
    screenshot(w, dir, "11-settings");
    SDL_SetWindowSize(native, 960, 720);
    ph_window_redraw(w);
    click_at(w, 65, section_y(2));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETUP, &tx, &ty));
    click_shortcut(w, tx, ty, SDL_SCANCODE_F2);
    CHECK(ph_workspace_current_section(workspace) == 2 && ph_window_help_visible(w));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_FEED, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_FEED);
    workspace_key(w, SDL_SCANCODE_PAGEDOWN, KMOD_NONE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_MEDIA, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(!ph_window_media_keys(w));
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_SAVE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(!ph_window_help_visible(w));
    ph_window_set_code_open(w, false);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &tx, &ty));
    ph_window_set_companion(w, true, false, 100);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &tx, &ty));
    ph_window_set_phone_name(w, "iPhone");
    ph_history *history = ph_history_open(NULL);
    ph_workspace_set_history(workspace, history);
    ph_file_entry received = {.incoming = true,
                              .state = PH_TRANSFER_COMPLETE,
                              .name = "Sample photo.heic",
                              .bytes = 3800000,
                              .confirmed = 3800000};
    CHECK(snprintf(received.path, sizeof received.path, "%s/moved-folder/Sample photo.heic",
                   config) < (int)sizeof received.path);
    CHECK(ph_history_add_file(history, &received) != 0);
    ph_window_redraw(w);
    screenshot(w, dir, "12-connected");
    ph_window_set_receiving(w, 0, 1);
    ph_window_set_incoming(w, "Presentation.pdf", 2000000, 4000000);
    screenshot(w, dir, "14-receiving");
    ph_window_set_active_transfer(w, "Sending example.txt");
    static const char history_profile[] =
        "0123456789abcdef0123456789abcdef0123456789abcdef0123456789abcdef";
    char unread_key[80];
    snprintf(unread_key, sizeof unread_key, "unread-%s", history_profile);
    ph_window_set_history_profile(w, history_profile);
    ph_window_note_received(w, 2);
    char count[16];
    CHECK(ph_config_read_line(unread_key, count, sizeof count) && !strcmp(count, "2"));
    ph_window_set_history_profile(w, NULL);
    ph_window_set_history_profile(w, history_profile);
    const int widths[] = {320, 960};
    for (size_t i = 0; i < SDL_arraysize(widths); ++i) {
        uint64_t clicked_id = 20 + i;
        ph_window_set_transfer_identity(w, clicked_id, 0);
        SDL_SetWindowSize(native, widths[i], 480);
        ph_window_redraw(w);
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &tx, &ty));
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_REVEAL, &tx, &ty));
        CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CANCEL_SEND, &tx, &ty));
        click_at(w, tx, ty);
        CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_NONE);
        ph_window_set_transfer_identity(w, clicked_id + 10, 0);
        ph_window_redraw(w);
        CHECK(ph_workspace_confirm_target(workspace, &tx, &ty));
        click_at(w, tx, ty);
        uint64_t confirmed_id = 0;
        CHECK(ph_window_take_workspace_action(w, &confirmed_id) == PH_WORKSPACE_CANCEL_SEND &&
              confirmed_id == clicked_id);
    }
    ph_window_set_transfer_identity(w, 0, 0);
    SDL_SetWindowSize(native, 960, 720);
    ph_window_set_active_transfer(w, "");
    ph_window_set_incoming(w, "", 0, 0);
    ph_window_set_receiving(w, 0, 0);
    SDL_HideWindow(native);
    ph_window_open_received_history(w);
    ph_window_note_received(w, 1);
    CHECK(ph_config_read_line(unread_key, count, sizeof count) && !strcmp(count, "3"));
    const char other_profile[] = "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa";
    char other_key[80];
    snprintf(other_key, sizeof other_key, "unread-%s", other_profile);
    ph_window_note_received_for(w, other_profile, 2);
    CHECK(ph_config_read_line(unread_key, count, sizeof count) && !strcmp(count, "3"));
    CHECK(ph_config_read_line(other_key, count, sizeof count) && !strcmp(count, "2"));
    /* Select the first row on File history. The recorded parent has moved. */
    click_at(w, 122, PH_WINDOW_BAR_PX + 160 + 10 + 44 + 14);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_LOCATE, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &tx, &ty));
    click_at(w, tx, ty);
    ph_workspace_open_section(workspace, PH_SETTINGS_CONTROLS);
    ph_window_redraw(w);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_POINTER, &tx, &ty));
    ph_window_set_prefs(w, ph_window_ctrl_is_command(w), ph_window_release_on_blur(w), true);
    ph_window_redraw(w);
    click_role(w, "Use Absolute");
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_POINTER_MODE);
    CHECK(!ph_window_relative(w));
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_POINTER, &tx, &ty));
    ph_workspace_open_section(workspace, 0);
    ph_window_redraw(w);
    click_role(w, "Dark");
    CHECK(ph_workspace_dark(workspace));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    click_at(w, tx, ty);
    check_titlebar_brand(native, true, true);
    screenshot(w, dir, "15-connected-dark");
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &tx, &ty));
    click_at(w, tx, ty);
    ph_workspace_open_section(workspace, 7);
    ph_session_state devices = {
        .count = 2,
        .devices = {
            {.id = "phone:one", .name = "First iPhone", .connected = true, .active = true,
             .companion = true},
            {.id = "phone:two", .name = "Second iPhone", .companion = true},
        },
    };
    CHECK(ph_workspace_set_sessions(workspace, &devices));
    ph_window_redraw(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_DEVICE_SELECT);
    CHECK(!strcmp(ph_workspace_device(workspace), "phone:two"));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_ADD_PHONE, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_ADD_PHONE);
    screenshot(w, dir, "16-devices-dark");
    ph_workspace_open_section(workspace, 0);
    ph_window_redraw(w);
    click_role(w, "Light");
    CHECK(!ph_workspace_dark(workspace));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    click_at(w, tx, ty);

    int saved_link_x, saved_link_y, settings_link_x, settings_link_y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_REVEAL, &tx, &ty));
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_FOLDER, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SAVED_IPHONES, &saved_link_x, &saved_link_y));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &settings_link_x, &settings_link_y));
    CHECK(saved_link_x < settings_link_x && saved_link_y == settings_link_y);
    click_at(w, saved_link_x, saved_link_y);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SEND_FILES, &tx, &ty));

    /* Connection check: four rows, one next step each, Check again and Copy diagnostics. */
    ph_check_snapshot check = {.now_ms = 50000, .paired = true, .connected = true, .saved_phones = 1,
                               .source = PH_CHECK_SOURCE_BROADCAST, .source_since_ms = 40000,
                               .last_received_ms = 49950, .last_presented_ms = 49960,
                               .fps_known = true, .fps = 30, .bluetooth = PH_CHECK_BT_ON,
                               .policy_managed = true, .policy_connected = true,
                               .policy_allowed = true, .screen_only = true, .controls_wanted = true,
                               .broadcast = true, .to_phone = {PH_CHECK_DIR_READY, PH_CHECK_REASON_NONE},
                               .to_pc = {PH_CHECK_DIR_UNAVAILABLE, PH_CHECK_REASON_PC_FOLDER}};
    snprintf(check.phone_name, sizeof check.phone_name, "Sample iPhone");
    ph_window_set_check(w, &check);
    SDL_SetWindowSize(native, 1280, 800);
    ph_window_open_settings(w);
    ph_workspace_open_section(workspace, 6);
    ph_window_redraw(w);
    screenshot(w, dir, "connection-check");
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_FOLDER, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_action(w) == PH_WINDOW_ACTION_PICK_FOLDER);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CHECK_AGAIN, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_CHECK_AGAIN);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_COPY_DIAGNOSTICS, &tx, &ty));
    click_at(w, tx, ty);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_COPY_DIAGNOSTICS);
    /* While a probe runs, Check again waits. */
    check.to_pc = (ph_check_files){PH_CHECK_DIR_CHECKING, PH_CHECK_REASON_NONE};
    ph_window_set_check(w, &check);
    ph_window_redraw(w);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_CHECK_AGAIN, &tx, &ty));
    /* Narrow, as beside the shared screen. */
    check.to_pc = (ph_check_files){PH_CHECK_DIR_UNCHECKED, PH_CHECK_REASON_OLD_COMPANION};
    check.verified = false;
    ph_window_set_check(w, &check);
    SDL_SetWindowSize(native, 460, 740);
    ph_window_redraw(w);
    screenshot(w, dir, "connection-check-narrow");
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CHECK_AGAIN, &tx, &ty));
    click_workspace(w, PH_WORKSPACE_CLOSE);

    ph_window_open_settings(w);
    capture_settings(w, dir);
    SDL_SetWindowSize(native, 960, 720);
    ph_window_open_settings(w);
    ph_workspace_open_section(workspace, 3);
    ph_window_redraw(w);
    CHECK(!ph_workspace_clip_send(workspace) && !ph_workspace_clip_receive(workspace));
    click_role(w, "Clipboard sync (off)");
    CHECK(ph_workspace_clip_send(workspace) && ph_workspace_clip_receive(workspace));
    char preferences[1024], backup[1040];
    CHECK(ph_config_path("desktop-preferences", preferences, sizeof preferences));
    CHECK(snprintf(backup, sizeof backup, "%s.backup", preferences) < (int)sizeof backup);
    CHECK(ph_rename(preferences, backup) == 0 && ph_mkdir(preferences) == 0);
    click_role(w, "Clipboard sync (on)");
    CHECK(!ph_workspace_clip_send(workspace) && !ph_workspace_clip_receive(workspace));
    CHECK(ph_rmdir(preferences) == 0 && ph_rename(backup, preferences) == 0);
    click_role(w, "Clipboard sync (on)");
    ph_workspace *reloaded = ph_workspace_create();
    CHECK(reloaded && !ph_workspace_clip_send(reloaded) && !ph_workspace_clip_receive(reloaded));
    ph_workspace_destroy(reloaded);
    click_role(w, "Clipboard sync (off)");
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIPBOARD_OPEN, &tx, &ty));
    CHECK(ph_history_add_clip(history, 'T', "Clipboard sample", 16, true) != 0);
    click_at(w, tx, ty);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_COPY, &tx, &ty));
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_CLIP_SEND, &tx, &ty));
    ph_window_set_clipboard_available(w, true);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_SEND, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_COPY, &tx, &ty));
    SDL_Event changing;
    SDL_zero(changing);
    changing.type = SDL_MOUSEBUTTONDOWN;
    changing.button.button = SDL_BUTTON_LEFT;
    changing.button.x = tx;
    changing.button.y = ty;
    CHECK(ph_window_chrome_event(w, &changing));
    CHECK(ph_history_add_clip(history, 'T', "Another item", 12, true) != 0);
    ph_window_redraw(w);
    changing.type = SDL_MOUSEBUTTONUP;
    CHECK(ph_window_chrome_event(w, &changing));
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_NONE);
    click_at(w, tx, ty);
    uint64_t item = 0;
    CHECK(ph_window_take_workspace_action(w, &item) == PH_WORKSPACE_CLIP_COPY &&
          item == ph_history_clip(history, 0)->id);
    CHECK(ph_history_add_clip(history, 'P', clipboard_image, sizeof clipboard_image, false));
    ph_window_redraw(w);
    check_clipboard_thumbnail(SDL_GetRenderer(native));
    int send_x, send_y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_COPY, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_SEND, &send_x, &send_y) && send_y == ty);
    CHECK(!ph_workspace_hover(workspace, tx, ty, 100));
    CHECK(ph_workspace_hover(workspace, tx, ty, 700));
    int delete_x = 2 * send_x - tx;
    CHECK(ph_workspace_hover(workspace, delete_x, ty, 800));
    CHECK(ph_workspace_hover(workspace, delete_x, ty, 1400));
    CHECK(ph_workspace_hover(workspace, -1, -1, 1500));
    screenshot(w, dir, "13-clipboard");
    click_at(w, 56, ty);
    screenshot(w, dir, "13-clipboard-selected");
    click_at(w, 56, ty);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLOSE, &tx, &ty));
    workspace_key(w, SDL_SCANCODE_TAB, KMOD_NONE);
    CHECK(ph_workspace_owns_keyboard(workspace));
#ifdef _WIN32
    ph_workspace_control focused = {0};
    for (int i = 0; i < ph_workspace_accessible_count(workspace); ++i) {
        ph_workspace_control control;
        if (ph_workspace_accessible_control(workspace, i, &control) && control.focused)
            focused = control;
    }
    if (focused.action != PH_WORKSPACE_CLOSE)
        fprintf(stderr, "Clipboard Tab focus: %s (action %d)\n", focused.name, focused.action);
    CHECK(focused.action == PH_WORKSPACE_CLOSE);
#endif
    workspace_key(w, SDL_SCANCODE_RETURN, KMOD_NONE);
    CHECK(ph_window_help_visible(w) && ph_workspace_current_section(workspace) == 3);
    /* Search the full saved text in a compact window. Select all and delete
     * must affect only the matching text, even with images in history. */
    char full_clip[420];
    memset(full_clip, 'x', sizeof full_clip);
    const char phrase[] = "Hidden Needle";
    memcpy(full_clip + 360, phrase, sizeof phrase);
    uint64_t matching_clip = ph_history_add_clip(history, 'T', full_clip, strlen(full_clip), true);
    CHECK(matching_clip);
    size_t history_count = ph_history_clip_count(history);
    click_workspace(w, PH_WORKSPACE_CLIPBOARD_OPEN);
    SDL_SetWindowSize(native, 430, 540);
    ph_window_redraw(w);
    click_role(w, "Search clipboard history");
    SDL_Event clipboard_search;
    SDL_zero(clipboard_search);
    clipboard_search.type = SDL_TEXTINPUT;
    clipboard_search.text.windowID = ph_window_id(w);
    snprintf(clipboard_search.text.text, sizeof clipboard_search.text.text, "NEEDLE");
    CHECK(ph_window_chrome_event(w, &clipboard_search));
    click_workspace(w, PH_WORKSPACE_CLIP_COPY);
    CHECK(ph_window_take_workspace_action(w, &item) == PH_WORKSPACE_CLIP_COPY && item == matching_clip);
    screenshot(w, dir, "clipboard-search");
    click_role(w, "Select all");
    click_role(w, "Delete selected");
    CHECK(ph_history_clip_count(history) == history_count - 1);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_CLIP_COPY, &tx, &ty));
    click_role(w, "Search clipboard history");
    workspace_key(w, SDL_SCANCODE_A, KMOD_LCTRL);
    workspace_key(w, SDL_SCANCODE_BACKSPACE, KMOD_NONE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_CLIP_COPY, &tx, &ty));
    click_workspace(w, PH_WORKSPACE_CLOSE);
    SDL_SetWindowSize(native, 960, 720);
    ph_window_redraw(w);
    click_workspace(w, PH_WORKSPACE_CLOSE);
    CHECK(!ph_window_help_visible(w));
    ph_window_set_code_open(w, true);
    ph_window_set_active_transfer(w, "Sending photo.jpg");
    CHECK(!ph_window_set_active_transfer(w, "Sending photo.jpg"));
    ph_window_note_transfer(w, "Sent photo.jpg");
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_NONE);

    SDL_Renderer *renderer = SDL_GetRenderer(native);
    const char *paragraph = "Readable guidance wraps consistently, including longlonglongwords.";
    int wrapped = ph_ui_text_height(paragraph, 130, 2);
    CHECK(wrapped > ph_ui_text_height(paragraph, 700, 2));
    CHECK(ph_ui_draw_text(renderer, paragraph, 10, 17, 130, 2,
                           (SDL_Color){0, 0, 0, 255}) == 17 + wrapped);
    /* Drawing at fractional and integer DPI must preserve layout and renderer state. */
    const float dpis[] = {1.0f, 1.25f, 1.5f, 2.0f};
    for (size_t i = 0; i < sizeof dpis / sizeof dpis[0]; i++) {
        SDL_RenderSetScale(renderer, dpis[i], dpis[i]);
        CHECK(ph_ui_draw_text(renderer, paragraph, 10, 17, 130, 2,
                               (SDL_Color){0, 0, 0, 255}) == 17 + wrapped);
        float sx, sy;
        SDL_RenderGetScale(renderer, &sx, &sy);
        CHECK(sx == dpis[i] && sy == dpis[i]);
    }
    SDL_RenderSetScale(renderer, 1, 1);

    SDL_SetWindowSize(native, 320, 480);
    ph_window_redraw(w);
    check_titlebar_brand(native, false, false);
    screenshot(w, dir, "02-compact");
    SDL_SetWindowSize(native, 352, 796);
    ph_window_redraw(w); screenshot(w, dir, "02b-phone-sized-connect");
    SDL_SetWindowSize(native, 960, 640);
    ph_window_redraw(w);
    check_titlebar_brand(native, false, true);
    screenshot(w, dir, "03-wide");
    SDL_SetWindowSize(native, 1280, 800);
    ph_window_redraw(w); screenshot(w, dir, "connect");
    SDL_SetWindowSize(native, 460, 740);
    ph_setup setup;
    ph_setup_open(&setup, true, false);
    ph_window_set_setup(w, &setup);
    assert_setup_instructions(native);
    screenshot(w, dir, "04-setup");
    SDL_SetWindowSize(native, 960, 680); ph_window_redraw(w);
    screenshot(w, dir, "04b-setup-wide");
    SDL_SetWindowSize(native, 460, 740); ph_window_redraw(w);
    CHECK(ph_window_setup_click(w, 220, 694) == PH_SETUP_ACTION_BACK);
    ph_setup_back(&setup);
    CHECK(!setup.visible);
    ph_setup_open(&setup, true, false);
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_setup_click(w, 370, 694) == PH_SETUP_ACTION_NEXT);
    setup.step = PH_SETUP_BLUETOOTH;
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_setup_click(w, 370, 694) == PH_SETUP_ACTION_NONE); /* disconnected Next */
    ph_setup_update(&setup, true, false);
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_setup_click(w, 370, 694) == PH_SETUP_ACTION_NEXT);
    ph_setup_open(&setup, true, true);
    ph_setup_update(&setup, true, true);
    CHECK(ph_setup_next(&setup) && ph_setup_next(&setup) && ph_setup_next(&setup));
    CHECK(ph_setup_start_calibration(&setup, 100));
    ph_setup_observe(&setup, true, false, 200);
    ph_setup_observe(&setup, false, true, 300);
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_setup_click(w, 370, 694) == PH_SETUP_ACTION_CALIBRATE);
    screenshot(w, dir, "setup-retry-check");
    ph_setup_update(&setup, false, true);
    ph_window_set_setup(w, &setup);
    CHECK(ph_window_setup_click(w, 370, 694) == PH_SETUP_ACTION_RECOVER);
    screenshot(w, dir, "setup-bluetooth-recovery");
    setup.visible = false;
    ph_window_set_setup(w, &setup);
    ph_window_toggle_help(w);
    SDL_SetWindowSize(native, 460, 480);
    ph_window_redraw(w);
    screenshot(w, dir, "05-help");
    workspace_key(w, SDL_SCANCODE_PAGEDOWN, KMOD_NONE);
    screenshot(w, dir, "06-help-scrolled");
    SDL_Event key;
    SDL_zero(key);
    key.type = SDL_KEYDOWN;
    key.key.keysym.scancode = SDL_SCANCODE_HOME;
    ph_window_chrome_event(w, &key);
    ph_window_toggle_help(w);

    AVFrame *frame = av_frame_alloc();
    CHECK(frame);
    frame->width = 360; frame->height = 780; frame->format = AV_PIX_FMT_YUV420P;
    CHECK(av_frame_get_buffer(frame, 32) == 0);
    for (int plane = 0; plane < 3; plane++)
        for (int y = 0; y < (plane ? frame->height / 2 : frame->height); y++)
            memset(frame->data[plane] + y * frame->linesize[plane], plane ? 128 : 96,
                     (size_t)(plane ? frame->width / 2 : frame->width));
    ph_rect screen = {0, 0, 360, 780};
    ph_window_set_status(w, true, true, "on");
    CHECK(ph_window_present(w, frame, &screen));
    CHECK(!ph_window_picture_presented(w)); /* A successful hidden upload is available to setup. */
    SDL_SetWindowSize(native, 460, 740); ph_window_redraw(w);
    check_titlebar_sharing(native, false);
    double vx, vy;
    CHECK(ph_window_to_video(w, 230, 386, &vx, &vy));
    CHECK(vx > .49 && vx < .51 && vy > .49 && vy < .51);
    CHECK(!ph_window_to_video(w, 230, 16, &vx, &vy));
    for (int y = 0; y < frame->height; y++)
        for (int x = 0; x < frame->width; x++)
            frame->data[0][y * frame->linesize[0] + x] = (uint8_t)(((x / 40 + y / 40) & 1) ? 200 : 60);
    ph_window_present(w, frame, &screen);
    test_snip_ui(w, frame, &screen, dir);
    CHECK(ph_window_to_video(w, 230, 386, &vx, &vy));
    ph_workspace_open_section(workspace, PH_SETTINGS_CONTROLS);
    ph_window_open_settings(w);
    CHECK(ph_window_help_visible(w));
    CHECK(ph_window_inline_phone_shortcut(w, SDL_SCANCODE_H, KMOD_LALT));
    CHECK(ph_window_inline_phone_shortcut(w, SDL_SCANCODE_S, KMOD_LALT));
    CHECK(!ph_window_inline_phone_shortcut(w, SDL_SCANCODE_H, KMOD_NONE));
    CHECK(!ph_window_inline_phone_shortcut(w, SDL_SCANCODE_X, KMOD_LALT));
    int settings_width, settings_height;
    SDL_GetWindowSize(native, &settings_width, &settings_height);
    CHECK(ph_window_to_video(w, 180, settings_height / 2, &vx, &vy));
    CHECK(!ph_window_to_video(w, settings_width - 32, settings_height / 2, &vx, &vy));
    CHECK(!ph_window_picture_point(w, 180, settings_height / 2, &vx, &vy));
    click_workspace(w, PH_WORKSPACE_CLOSE);
    CHECK(ph_window_to_video(w, 180, 390, &vx, &vy));

    /* Closing Settings can restore File history beside the picture. The
     * restored panel handles its own input without blocking the preview. */
    ph_window_open_received_history(w);
    ph_window_open_settings(w);
    click_workspace(w, PH_WORKSPACE_CLOSE);
    CHECK(ph_window_help_visible(w)); /* File history is still open. */
    SDL_GetWindowSize(native, &settings_width, &settings_height);
    SDL_Event preview_motion = {.motion = {.type = SDL_MOUSEMOTION,
                                          .x = 180, .y = settings_height / 2}};
    CHECK(!ph_window_chrome_event(w, &preview_motion));
    CHECK(ph_window_to_video(w, preview_motion.motion.x, preview_motion.motion.y, &vx, &vy));
    CHECK(!ph_window_to_video(w, settings_width - 32, settings_height / 2, &vx, &vy));
    click_workspace(w, PH_WORKSPACE_CLOSE);
    CHECK(ph_window_to_video(w, 180, 390, &vx, &vy));

    /* The toolbar and title bar stay usable beside Settings and File history. */
    SDL_SetWindowSize(native, 460, 740);
    ph_window_redraw(w);
    click_at(w, 460 - 120 - 9 - 64 + 15, 16);
    ph_workspace_open_section(workspace, 3);
    ph_window_open_settings(w);
    SDL_SetWindowSize(native, 440, 740);
    ph_window_redraw(w);
    uint64_t shortcut = 0;
    click_at(w, 30, PH_WINDOW_BAR_PX + 30);
    CHECK(ph_window_take_workspace_action(w, &shortcut) == PH_WORKSPACE_PHONE_SHORTCUT &&
          shortcut == SDL_SCANCODE_H);
    const int transfers_x = 440 - 120 - 9 - 32 + 15;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &tx, &ty));
    click_at(w, transfers_x, 16);
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &tx, &ty));
    click_at(w, 30, PH_WINDOW_BAR_PX + 74);
    CHECK(ph_window_take_workspace_action(w, &shortcut) == PH_WORKSPACE_PHONE_SHORTCUT &&
          shortcut == SDL_SCANCODE_S);
    click_at(w, transfers_x, 16);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_HISTORY_OPEN, &tx, &ty));
    click_workspace(w, PH_WORKSPACE_CLOSE);
    int bar_width;
    SDL_GetWindowSize(native, &bar_width, NULL);
    click_at(w, bar_width - 120 - 9 - 64 + 15, 16);
    SDL_SetWindowSize(native, 460, 740);
    ph_window_redraw(w);

    ph_window_open_pairing(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    click_workspace(w, PH_WORKSPACE_SAVED_IPHONES);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    workspace_key(w, SDL_SCANCODE_PAGEDOWN, KMOD_NONE);
    int saved_x, saved_y;
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &saved_x, &saved_y));
    CHECK(saved_x == tx && saved_y == ty);
    click_at(w, saved_x, saved_y);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_DEVICE_SELECT);
    CHECK(!strcmp(ph_workspace_device(workspace), "phone:one"));
    click_workspace(w, PH_WORKSPACE_ADD_PHONE);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_ADD_PHONE);
    ph_window_open_pairing(w);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SAVED_IPHONES, &saved_link_x, &saved_link_y));
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_SETTINGS_OPEN, &settings_link_x, &settings_link_y));
    CHECK(saved_link_x < settings_link_x && saved_link_y == settings_link_y);
    click_at(w, saved_link_x, saved_link_y);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_DEVICE_SELECT, &tx, &ty));
    workspace_key(w, SDL_SCANCODE_TAB, KMOD_NONE);
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    CHECK(ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    CHECK(!ph_window_picture_point(w, 230, 390, &vx, &vy));
    ph_window_set_code_open(w, false);
    CHECK(ph_window_picture_point(w, 230, 390, &vx, &vy));
    ph_window_set_code_open(w, true);
    ph_window_toggle_diagnostics(w);
    CHECK(ph_window_help_visible(w));
    CHECK(!ph_window_picture_point(w, 230, 390, &vx, &vy));
    click_at(w, 230, 390);
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    CHECK(!ph_window_help_visible(w));
    ph_window_toggle_help(w);
    CHECK(ph_window_to_video(w, 230, 410, &vx, &vy));
    SDL_GetWindowSize(native, &settings_width, NULL);
    CHECK(!ph_window_to_video(w, settings_width - 32, 410, &vx, &vy));
    CHECK(!ph_window_inline_phone_shortcut(w, SDL_SCANCODE_H, KMOD_LALT));
    ph_window_toggle_help(w);
    setup.visible = true; ph_window_set_setup(w, &setup);
    CHECK(!ph_window_to_video(w, 230, 410, &vx, &vy));
    CHECK(!ph_window_picture_point(w, 230, 410, &vx, &vy));
    setup.visible = false; ph_window_set_setup(w, &setup);
    ph_window_set_status(w, true, false, "Bluetooth disconnected");
    CHECK(!ph_window_to_video(w, 230, 410, &vx, &vy));
    CHECK(ph_window_picture_point(w, 230, 410, &vx, &vy));
    screenshot(w, dir, "07-viewing-only");
    {
        /* Phone-sized window, then Controls and Transfers open beside the picture. */
        int ww, wh;
        SDL_Event click;
        SDL_zero(click);
        click.type = SDL_MOUSEBUTTONDOWN;
        click.button.button = SDL_BUTTON_LEFT;
        click.button.clicks = 1;
        SDL_SetWindowSize(native, 360, 812);
        ph_window_note_transfer(w, "Received 3 items");
        ph_window_note_transfer(w, "Sent Q3 report.pdf");
        ph_window_note_transfer(w, "Could not send Site photos.zip");
        ph_window_redraw(w);
        screenshot(w, dir, "09-phone-sized");
        click.button.x = 360 - 120 - 9 - 64 + 15; click.button.y = 16;  /* Controls */
        CHECK(ph_window_chrome_event(w, &click));
        click.type = SDL_MOUSEBUTTONUP;
        CHECK(ph_window_chrome_event(w, &click));
        SDL_GetWindowSize(native, &ww, &wh);
        CHECK(ww == 360 + 60);
        check_live_chrome_theme(native, 360, ph_workspace_dark(workspace));
        click.type = SDL_MOUSEBUTTONDOWN;
        click.button.x = ww - 120 - 9 - 32 + 15;                       /* Transfers */
        CHECK(ph_window_chrome_event(w, &click));
        click.type = SDL_MOUSEBUTTONUP;
        CHECK(ph_window_chrome_event(w, &click));
        SDL_GetWindowSize(native, &ww, &wh);
        CHECK(ww == 360 + 60 + 300);
        ph_window_set_active_transfer(w, "Sending IMG_4790.MOV");
        SDL_Event hover;
        SDL_zero(hover);
        hover.type = SDL_MOUSEMOTION;
        hover.motion.x = 360 + 30; hover.motion.y = 32 + 10 + 20;      /* Home */
        ph_window_chrome_event(w, &hover);
        ph_window_redraw(w);
        screenshot(w, dir, "10-controls-transfers");
        click.type = SDL_MOUSEBUTTONDOWN;
        click.button.x = ww - 120 - 9 - 64 + 15;                        /* close Controls */
        CHECK(ph_window_chrome_event(w, &click));
        click.type = SDL_MOUSEBUTTONUP;
        CHECK(ph_window_chrome_event(w, &click));
        click.type = SDL_MOUSEBUTTONDOWN;
        click.button.x = ww - 60 - 120 - 9 - 32 + 15;                   /* close Transfers */
        CHECK(ph_window_chrome_event(w, &click));
        click.type = SDL_MOUSEBUTTONUP;
        CHECK(ph_window_chrome_event(w, &click));
        SDL_GetWindowSize(native, &ww, &wh);
        CHECK(ww == 360);
        ph_window_set_active_transfer(w, "");
    }
    /* Settings was open before the first frame. Fitting must remember the pane width. */
    ph_window_clear(w);
    ph_window_open_settings(w);
    ph_window_present(w, frame, &screen);
    int with_settings, without_settings;
    SDL_GetWindowSize(native, &with_settings, NULL);
    click_workspace(w, PH_WORKSPACE_CLOSE);
    SDL_GetWindowSize(native, &without_settings, NULL);
    CHECK(with_settings - without_settings >= 380);
    check_toolbar_resize(w, native);
    check_fullscreen_chrome(w, native);
    check_restore_toolbar(w, native);
    check_restore_side_panes(w, native);
    av_frame_free(&frame);
    ph_window_clear(w);
    ph_session_state picker_devices = {.count = 2, .devices = {
        {.id = "phone:first", .name = "Personal iPhone", .connected = true, .companion = true},
        {.id = "usb", .name = "USB screen"},
    }};
    CHECK(ph_workspace_set_sessions(workspace, &picker_devices));
    CHECK(ph_window_open_send_target(w, 2));
    CHECK(ph_window_send_target_open(w));
    click_workspace(w, PH_WORKSPACE_SEND_TO_DEVICE);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_SEND_TO_DEVICE);
    CHECK(!ph_window_send_target_open(w) && !strcmp(ph_workspace_device(workspace), "phone:first"));
    CHECK(ph_window_open_send_target(w, 1));
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    CHECK(!ph_window_send_target_open(w));
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_CANCEL_DEVICE_SEND);
    /* Another saved iPhone asks to take over from the one sharing its screen. */
    CHECK(ph_window_open_switch_prompt(w, "Work iPhone", "Home iPhone"));
    CHECK(ph_window_switch_prompt_open(w));
    screenshot(w, dir, "08-switch-iphone");
    click_workspace(w, PH_WORKSPACE_SWITCH_ACCEPT);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_SWITCH_ACCEPT);
    CHECK(!ph_window_switch_prompt_open(w));
    CHECK(ph_window_open_switch_prompt(w, "Work iPhone", "Home iPhone"));
    click_workspace(w, PH_WORKSPACE_SWITCH_DECLINE);
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_SWITCH_DECLINE);
    CHECK(ph_window_open_switch_prompt(w, "Work iPhone", "Home iPhone"));
    workspace_key(w, SDL_SCANCODE_ESCAPE, KMOD_NONE);
    CHECK(!ph_window_switch_prompt_open(w));
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_SWITCH_DECLINE);
    CHECK(ph_window_open_switch_prompt(w, "Work iPhone", "Home iPhone"));
    ph_window_close_switch_prompt(w);
    CHECK(!ph_window_switch_prompt_open(w));
    CHECK(ph_window_take_workspace_action(w, NULL) == PH_WORKSPACE_NONE);
    ph_window_set_pull_hint(w, "");
    ph_window_set_share_available(w, false);
    screenshot(w, dir, "08-sharing-unavailable");
    copy.type = SDL_MOUSEBUTTONDOWN;
    CHECK(!ph_workspace_target(workspace, PH_WORKSPACE_NEW_CODE, &tx, &ty));
    test_scaled_workspace(history, dir);
    test_manual_pairing(dir);
    test_switch_prompt(dir);
    test_history_pictures(dir);
    test_unicode_labels();
    test_receive_card_identity();
    ph_thumbs_stop();
    ph_history_close(history);
    ph_window_destroy(w);

    /* A fresh renderer must receive its own font atlas after the previous one dies. */
    w = ph_window_create("Porthole"); CHECK(w); ph_window_destroy(w);
    SDL_Quit();
    puts("UI: toolbar, setup gates, scrolling, fonts, renderer lifetime and phone mapping passed");
    return 0;
}
