/* Pictures on the Windows clipboard. Browsers and Office put a "PNG" format there;
 * screenshots and Paint put only a bitmap (CF_DIB), which is turned into PNG here.
 * A picture from the iPhone goes on as both, so any app can paste it. */
#include "files/winclip.h"

#ifdef _WIN32

#include "core/log.h"
#include "files/clip.h"

#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>

#include <libavcodec/avcodec.h>
#include <libavutil/frame.h>
#include <libavutil/imgutils.h>
#include <libavutil/intreadwrite.h>
#include <libswscale/swscale.h>

#include <stdint.h>
#include <stdlib.h>
#include <string.h>
#include <wchar.h>

#define MAX_IMAGE_PIXELS (4096u * 4096u)

static HWND owner;

/* Porthole writes are local copies. Publish the Windows privacy flag while
 * holding the clipboard, before making any of the actual content available. */
static bool begin_local_copy(void)
{
    UINT format = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    HGLOBAL marker = format ? GlobalAlloc(GMEM_MOVEABLE | GMEM_ZEROINIT, sizeof(DWORD)) : NULL;
    if (!marker)
        return false;
    if (EmptyClipboard() && SetClipboardData(format, marker))
        return true;
    GlobalFree(marker);
    return false;
}

void ph_winclip_init(void)
{
    owner = CreateWindowExW(0, L"STATIC", L"", 0, 0, 0, 0, 0, HWND_MESSAGE, NULL,
                            GetModuleHandleW(NULL), NULL);
}

void ph_winclip_shutdown(void)
{
    if (owner)
        DestroyWindow(owner);
    owner = NULL;
}

uint32_t ph_winclip_sequence(void)
{
    return GetClipboardSequenceNumber();
}

static bool image_size_ok(uint32_t width, uint32_t height)
{
    return width && height && width <= 8192 && height <= 8192 &&
           (uint64_t)width * height <= MAX_IMAGE_PIXELS;
}

bool ph_winclip_image_supported(const void *data, size_t len)
{
    static const uint8_t png_ihdr[] = {137, 80, 78, 71, 13, 10, 26, 10, 0, 0, 0, 13,
                                       'I', 'H', 'D', 'R'};
    const uint8_t *bytes = data;
    return bytes && len >= 33 && len <= PH_CLIP_IMAGE_MAX &&
           memcmp(bytes, png_ihdr, sizeof png_ihdr) == 0 &&
           image_size_ok(AV_RB32(bytes + 16), AV_RB32(bytes + 20));
}

static UINT png_format(void)
{
    static UINT format;
    if (!format)
        format = RegisterClipboardFormatW(L"PNG");
    return format;
}

static bool open_board(HWND clipboard_owner)
{
    /* Another app may hold the clipboard for a moment. */
    for (int i = 0; i < 5; i++) {
        if (OpenClipboard(clipboard_owner))
            return true;
        Sleep(10);
    }
    return false;
}

static uint8_t *encode_png(const AVFrame *frame, size_t *len)
{
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_PNG);
    AVCodecContext *ctx = codec ? avcodec_alloc_context3(codec) : NULL;
    AVPacket *pkt = av_packet_alloc();
    uint8_t *png = NULL;

    if (!ctx || !pkt)
        goto done;
    ctx->width = frame->width;
    ctx->height = frame->height;
    ctx->pix_fmt = AV_PIX_FMT_RGBA;
    ctx->time_base = (AVRational){1, 25};
    if (avcodec_open2(ctx, codec, NULL) < 0 || avcodec_send_frame(ctx, frame) < 0 ||
        avcodec_send_frame(ctx, NULL) < 0 || avcodec_receive_packet(ctx, pkt) < 0 ||
        pkt->size <= 0 || (size_t)pkt->size > PH_CLIP_IMAGE_MAX)
        goto done;
    png = malloc((size_t)pkt->size);
    if (png) {
        memcpy(png, pkt->data, (size_t)pkt->size);
        *len = (size_t)pkt->size;
    }
done:
    av_packet_free(&pkt);
    avcodec_free_context(&ctx);
    return png;
}

/* PNG bytes to top-down BGRA pixels. */
static uint8_t *decode_png(const void *png, size_t len, int *w, int *h)
{
    const AVCodec *codec = avcodec_find_decoder(AV_CODEC_ID_PNG);
    AVCodecContext *ctx = codec ? avcodec_alloc_context3(codec) : NULL;
    AVFrame *frame = av_frame_alloc();
    AVPacket *pkt = av_packet_alloc();
    struct SwsContext *sws = NULL;
    uint8_t *bgra = NULL;

    if (!ctx || !frame || !pkt)
        goto done;
    ctx->max_pixels = MAX_IMAGE_PIXELS;
    if (avcodec_open2(ctx, codec, NULL) < 0
        || av_new_packet(pkt, (int)len) < 0)
        goto done;
    memcpy(pkt->data, png, len);
    if (avcodec_send_packet(ctx, pkt) < 0 || avcodec_receive_frame(ctx, frame) < 0 ||
        !image_size_ok((uint32_t)frame->width, (uint32_t)frame->height))
        goto done;
    sws = sws_getContext(frame->width, frame->height, (enum AVPixelFormat)frame->format,
                         frame->width, frame->height, AV_PIX_FMT_BGRA, SWS_POINT, NULL, NULL, NULL);
    bgra = sws ? malloc((size_t)frame->width * (size_t)frame->height * 4) : NULL;
    if (bgra) {
        uint8_t *dst[4] = {bgra, NULL, NULL, NULL};
        int dst_stride[4] = {frame->width * 4, 0, 0, 0};
        if (sws_scale(sws, (const uint8_t *const *)frame->data, frame->linesize, 0,
                      frame->height, dst, dst_stride) != frame->height) {
            free(bgra);
            bgra = NULL;
            goto done;
        }
        *w = frame->width;
        *h = frame->height;
    }
done:
    sws_freeContext(sws);
    av_packet_free(&pkt);
    av_frame_free(&frame);
    avcodec_free_context(&ctx);
    return bgra;
}

typedef struct dib_channel {
    uint32_t mask, max;
    unsigned shift;
} dib_channel;

typedef struct dib_layout {
    dib_channel red, green, blue, alpha;
    int width, height, bytes_per_pixel;
    size_t offset, stride, size;
    bool top_down, bitfields;
} dib_layout;

static bool parse_channel(dib_channel *channel, uint32_t mask)
{
    *channel = (dib_channel){.mask = mask};
    if (!mask)
        return true;
    while (!(mask & 1)) {
        mask >>= 1;
        channel->shift++;
    }
    channel->max = mask;
    return (mask & (mask + 1)) == 0;
}

static bool parse_dib(dib_layout *dib, const uint8_t *bytes, size_t size)
{
    BITMAPINFOHEADER bi;
    if (size < sizeof bi)
        return false;
    memcpy(&bi, bytes, sizeof bi);
    size_t header = bi.biSize;
    int64_t height = bi.biHeight;
    if (height < 0)
        height = -height;
    if (header > size || (header != sizeof bi && header != 52 && header != 56 &&
        header != sizeof(BITMAPV4HEADER) && header != sizeof(BITMAPV5HEADER)) ||
        bi.biPlanes != 1 || bi.biClrUsed || bi.biWidth <= 0 ||
        !image_size_ok((uint32_t)bi.biWidth, (uint32_t)height))
        return false;
    /* Packed layouts with an embedded colour profile need separate offset handling. */
    if (header == sizeof(BITMAPV5HEADER) &&
        AV_RL32(bytes + offsetof(BITMAPV5HEADER, bV5ProfileSize)))
        return false;

    *dib = (dib_layout){
        .width = bi.biWidth, .height = (int)height, .top_down = bi.biHeight < 0,
        .bytes_per_pixel = bi.biBitCount / 8, .offset = header,
        .bitfields = bi.biCompression == BI_BITFIELDS,
    };
    if (dib->bitfields) {
        if (header == sizeof bi)
            dib->offset += 12; /* A BITMAPINFOHEADER stores its masks after the header. */
        if (bi.biBitCount != 32 || dib->offset > size)
            return false;
        uint32_t r = AV_RL32(bytes + sizeof bi);
        uint32_t g = AV_RL32(bytes + sizeof bi + 4);
        uint32_t b = AV_RL32(bytes + sizeof bi + 8);
        uint32_t a = header >= 56 ? AV_RL32(bytes + sizeof bi + 12) : 0;
        if (!r || !g || !b || (r & g) || ((r | g) & b) || ((r | g | b) & a) ||
            !parse_channel(&dib->red, r) || !parse_channel(&dib->green, g) ||
            !parse_channel(&dib->blue, b) || !parse_channel(&dib->alpha, a))
            return false;
    } else if (bi.biCompression != BI_RGB || (bi.biBitCount != 24 && bi.biBitCount != 32)) {
        return false;
    }
    dib->stride = ((size_t)dib->width * (size_t)dib->bytes_per_pixel + 3) & ~(size_t)3;
    dib->size = dib->offset + dib->stride * (size_t)dib->height;
    return dib->size <= size;
}

static uint8_t dib_component(uint32_t pixel, const dib_channel *channel)
{
    if (!channel->mask)
        return 255;
    uint32_t value = (pixel & channel->mask) >> channel->shift;
    if (channel->max == 255)
        return (uint8_t)value;
    return (uint8_t)(((uint64_t)value * 255 + channel->max / 2) / channel->max);
}

uint8_t *ph_winclip_convert_dib(ph_winclip_snapshot *snapshot, size_t *len)
{
    dib_layout dib;
    *len = 0;
    if (!parse_dib(&dib, snapshot->bytes, snapshot->size))
        return NULL;
    AVFrame *frame = av_frame_alloc();
    if (!frame)
        return NULL;
    frame->format = AV_PIX_FMT_RGBA;
    frame->width = dib.width;
    frame->height = dib.height;
    if (av_frame_get_buffer(frame, 32) < 0) {
        av_frame_free(&frame);
        return NULL;
    }

    const uint8_t *pixels = snapshot->bytes + dib.offset;
    bool any_alpha = false;
    for (int y = 0; y < dib.height; y++) {
        int source_row = dib.top_down ? y : dib.height - 1 - y;
        const uint8_t *src = pixels + dib.stride * (size_t)source_row;
        uint8_t *dst = frame->data[0] + (size_t)y * (size_t)frame->linesize[0];
        for (int x = 0; x < dib.width; x++, src += dib.bytes_per_pixel, dst += 4) {
            if (dib.bitfields) {
                uint32_t pixel = AV_RL32(src);
                dst[0] = dib_component(pixel, &dib.red);
                dst[1] = dib_component(pixel, &dib.green);
                dst[2] = dib_component(pixel, &dib.blue);
                dst[3] = dib_component(pixel, &dib.alpha);
            } else {
                dst[0] = src[2];
                dst[1] = src[1];
                dst[2] = src[0];
                dst[3] = dib.bytes_per_pixel == 4 ? src[3] : 255;
                any_alpha |= dst[3] != 0;
            }
        }
    }
    /* Many BI_RGB screenshots put zero in every reserved alpha byte. */
    if (!dib.bitfields && !any_alpha) {
        for (int y = 0; y < dib.height; y++) {
            uint8_t *row = frame->data[0] + (size_t)y * (size_t)frame->linesize[0];
            for (int x = 0; x < dib.width; x++)
                row[x * 4 + 3] = 255;
        }
    }
    free(snapshot->bytes);
    snapshot->bytes = NULL;
    uint8_t *png = encode_png(frame, len);
    av_frame_free(&frame);
    return png;
}

static DWORD baseline_seq, last_png_seq;

void ph_winclip_baseline(void)
{
    baseline_seq = last_png_seq = GetClipboardSequenceNumber();
}

static bool snapshot_format(ph_winclip_snapshot *snapshot, UINT format, bool dib)
{
    HANDLE data = format ? GetClipboardData(format) : NULL;
    if (!data)
        return false;
    size_t size = GlobalSize(data);
    const uint8_t *bytes = GlobalLock(data);
    if (!bytes)
        return false;
    dib_layout layout;
    bool valid = dib ? parse_dib(&layout, bytes, size) : ph_winclip_image_supported(bytes, size);
    if (valid) {
        /* Copy pixels and the parsed header only. Clipboard allocations can have trailing data. */
        snapshot->size = dib ? layout.size : size;
        snapshot->bytes = malloc(snapshot->size);
        if (snapshot->bytes) {
            memcpy(snapshot->bytes, bytes, snapshot->size);
            snapshot->dib = dib;
        }
    }
    GlobalUnlock(data);
    return snapshot->bytes != NULL;
}

bool ph_winclip_snapshot_image(ph_winclip_snapshot *snapshot)
{
    DWORD seq = GetClipboardSequenceNumber();

    *snapshot = (ph_winclip_snapshot){0};
    /* Only look again after the clipboard changed: reading a big bitmap is not free. */
    if (seq == last_png_seq)
        return false;
    UINT png = png_format();
    if ((!png || !IsClipboardFormatAvailable(png)) && !IsClipboardFormatAvailable(CF_DIBV5) &&
        !IsClipboardFormatAvailable(CF_DIB)) {
        last_png_seq = seq;
        return false;
    }
    if (!OpenClipboard(NULL))
        return false;
    last_png_seq = GetClipboardSequenceNumber();
    bool ok = false;
    if (last_png_seq != baseline_seq && (!owner || GetClipboardOwner() != owner)) {
        ok = snapshot_format(snapshot, png, false) ||
             snapshot_format(snapshot, CF_DIBV5, true) ||
             snapshot_format(snapshot, CF_DIB, true);
        /* A delayed clipboard renderer can advance the sequence during GetClipboardData. */
        snapshot->sequence = last_png_seq = GetClipboardSequenceNumber();
    }
    CloseClipboard();
    return ok;
}

static HGLOBAL global_copy(const void *bytes, size_t len)
{
    HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, len);
    void *p = g ? GlobalLock(g) : NULL;

    if (!p) {
        if (g)
            GlobalFree(g);
        return NULL;
    }
    memcpy(p, bytes, len);
    GlobalUnlock(g);
    return g;
}

struct ph_winclip_image {
    HGLOBAL png, dib;
};

ph_winclip_image *ph_winclip_prepare_image(const void *png, size_t len)
{
    int w = 0, h = 0;
    if (!ph_winclip_image_supported(png, len))
        return NULL;
    uint8_t *bgra = decode_png(png, len, &w, &h);
    if (!bgra)
        return NULL;
    ph_winclip_image *image = calloc(1, sizeof *image);
    if (!image) {
        free(bgra);
        return NULL;
    }

    image->png = global_copy(png, len);
    {
        BITMAPINFOHEADER bi = {0};
        size_t pixels = (size_t)w * (size_t)h * 4;
        image->dib = GlobalAlloc(GMEM_MOVEABLE, sizeof bi + pixels);
        uint8_t *dib = image->dib ? GlobalLock(image->dib) : NULL;
        bi.biSize = sizeof bi;
        bi.biWidth = w;
        bi.biHeight = -h; /* top-down rows */
        bi.biPlanes = 1;
        bi.biBitCount = 32;
        bi.biCompression = BI_RGB;
        bi.biSizeImage = (DWORD)pixels;
        if (dib) {
            memcpy(dib, &bi, sizeof bi);
            memcpy(dib + sizeof bi, bgra, pixels);
            GlobalUnlock(image->dib);
        } else if (image->dib) {
            GlobalFree(image->dib);
            image->dib = NULL;
        }
    }
    free(bgra);
    if (!image->png && !image->dib) {
        free(image);
        return NULL;
    }
    return image;
}

int ph_winclip_publish_image(ph_winclip_image *image, uint32_t expected)
{
    int result = -1;
    if (GetClipboardSequenceNumber() != expected)
        return 0;
    if (!image || !owner || !open_board(owner))
        return result;
    if (GetClipboardSequenceNumber() != expected) {
        result = 0;
    } else if (begin_local_copy()) {
        if (image->png && SetClipboardData(png_format(), image->png)) {
            image->png = NULL;
            result = 1;
        }
        if (image->dib && SetClipboardData(CF_DIB, image->dib)) {
            image->dib = NULL;
            result = 1;
        }
    }
    CloseClipboard();
    return result;
}

void ph_winclip_discard_image(ph_winclip_image *image)
{
    if (!image)
        return;
    if (image->png)
        GlobalFree(image->png);
    if (image->dib)
        GlobalFree(image->dib);
    free(image);
}

static bool read_text(char **out, size_t *len, size_t max, bool observe)
{
    HANDLE data;
    const wchar_t *wide;
    char *utf8, *norm;
    int bytes;
    size_t n, j, k;

    if (out)
        *out = NULL;
    if (len)
        *len = 0;
    if (!out || !len || !max || !open_board(NULL))
        return false;
    if (observe && (GetClipboardSequenceNumber() == baseline_seq ||
                    (owner && GetClipboardOwner() == owner))) {
        CloseClipboard();
        return false;
    }
    data = GetClipboardData(CF_UNICODETEXT);
    wide = data ? GlobalLock(data) : NULL;
    size_t size = data ? GlobalSize(data) / sizeof *wide : 0;
    if (size > max)
        size = max + 1;
    const wchar_t *end = wide ? wmemchr(wide, L'\0', size) : NULL;
    if (!end || end == wide) {
        if (wide)
            GlobalUnlock(data);
        CloseClipboard();
        return false;
    }
    bytes = WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, NULL, 0, NULL, NULL);
    if (bytes <= 1 || (size_t)bytes > max + 1) {
        GlobalUnlock(data);
        CloseClipboard();
        return false;
    }
    utf8 = malloc((size_t)bytes);
    if (!utf8 || WideCharToMultiByte(CP_UTF8, WC_ERR_INVALID_CHARS, wide, -1, utf8, bytes, NULL, NULL)
                   != bytes) {
        free(utf8);
        GlobalUnlock(data);
        CloseClipboard();
        return false;
    }
    GlobalUnlock(data);
    CloseClipboard();
    n = (size_t)bytes - 1;
    norm = malloc(n + 1);
    if (!norm) {
        free(utf8);
        return false;
    }
    k = 0;
    for (j = 0; j < n; j++) {
        if (utf8[j] == '\r') {
            norm[k++] = '\n';
            if (j + 1 < n && utf8[j + 1] == '\n')
                j++;
            continue;
        }
        norm[k++] = utf8[j];
    }
    norm[k] = 0;
    free(utf8);
    if (k == 0 || k > max) {
        free(norm);
        return false;
    }
    *out = norm;
    *len = k;
    return true;
}

bool ph_winclip_read_text(char **out, size_t *len, size_t max)
{
    return read_text(out, len, max, false);
}

bool ph_winclip_read_new_text(char **out, size_t *len, size_t max)
{
    return read_text(out, len, max, true);
}

bool ph_winclip_write_text(const char *utf8, size_t len)
{
    char *crlf;
    wchar_t *wide = NULL;
    HGLOBAL mem = NULL;
    size_t i, out = 0;
    int wchars;
    bool ok = false;

    if (!utf8 || !len || len > (SIZE_MAX / 2) - 1)
        return false;
    crlf = malloc(len * 2 + 1);
    if (!crlf)
        return false;
    for (i = 0; i < len; i++) {
        if (utf8[i] == '\r') {
            crlf[out++] = '\r';
            crlf[out++] = '\n';
            if (i + 1 < len && utf8[i + 1] == '\n')
                i++;
            continue;
        }
        if (utf8[i] == '\n') {
            crlf[out++] = '\r';
            crlf[out++] = '\n';
            continue;
        }
        crlf[out++] = utf8[i];
    }
    crlf[out] = 0;
    wchars = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, crlf, -1, NULL, 0);
    if (wchars > 1)
        wide = calloc((size_t)wchars, sizeof *wide);
    if (wide && MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, crlf, -1, wide, wchars) == wchars)
        mem = global_copy(wide, (size_t)wchars * sizeof *wide);
    if (mem && owner && open_board(owner)) {
        if (begin_local_copy() && SetClipboardData(CF_UNICODETEXT, mem)) {
            mem = NULL;
            ok = true;
        }
        CloseClipboard();
    }
    if (mem)
        GlobalFree(mem);
    free(wide);
    free(crlf);
    return ok;
}

#else

bool ph_winclip_read_text(char **out, size_t *len, size_t max)
{
    (void)max;
    if (out)
        *out = NULL;
    if (len)
        *len = 0;
    return false;
}

bool ph_winclip_write_text(const char *utf8, size_t len)
{
    (void)utf8;
    (void)len;
    return false;
}

#endif
