#include "ui/text.h"
#include "ui/window.h"

#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <stdio.h>
#include <ft2build.h>
#include FT_FREETYPE_H
#include FT_MULTIPLE_MASTERS_H

#include "ui/generated/font_face.h"
#ifdef PH_HAVE_FONTCONFIG
#include <fontconfig/fontconfig.h>
#elif defined(_WIN32)
#include "core/upath.h"
#endif

typedef struct raster_font {
    unsigned first;
    int pixels;
    int style;
    FT_Face face;
    uint64_t used;
    SDL_Texture *atlas;
    SDL_Rect glyph[95];
    int bearing_x[95], bearing_y[95];
    struct raster_font *next;
} raster_font;

typedef struct font_context {
    SDL_Renderer *renderer;
    raster_font *sizes;
    unsigned atlas_count;
    uint64_t draw_serial;
    struct font_context *next;
} font_context;

/* Main-thread-only renderer/face ownership. Each size and weight is rasterized once at
 * the actual display DPI; glyph bitmaps are copied one-for-one to physical pixels. */
static font_context *fonts;
static FT_Library library;
static FT_Face faces[PH_FONT_STYLES];
static float advances[PH_FONT_STYLES][95];
static bool faces_ready;
static struct {
    unsigned codepoint;
    FT_Face face;
} fallback_glyphs[512];
#if defined(PH_HAVE_FONTCONFIG) || defined(_WIN32)
static FT_Face fallback_faces[32];
static size_t fallback_count;
#endif
#ifdef PH_HAVE_FONTCONFIG
static FcConfig *font_config;
#endif

/* Legacy scales 1..8 are regular Geist; PH_TEXT(px, style) picks both. */
static int font_size(int scale)
{
    if (scale >= 1000)
        return scale % 100 > 0 ? scale % 100 : 13;
    if (scale <= 1) return 13;
    if (scale == 2) return 14;
    if (scale == 3) return 20;
    if (scale > 8) scale = 8;
    return 26 + (scale - 4) * 6;
}

static int font_style(int scale)
{
    int style = scale >= 1000 ? (scale - 1000) / 100 : PH_FONT_REGULAR;
    return style >= 0 && style < PH_FONT_STYLES ? style : PH_FONT_REGULAR;
}

/* Decode one scalar. Invalid or truncated sequences consume one byte. */
static unsigned next_character(const char **cursor)
{
    const unsigned char *p = (const unsigned char *)*cursor;
    unsigned c = *p++;
    *cursor = (const char *)p;
    if (c < 128)
        return c;
    int count = c >= 0xF0 && c <= 0xF4  ? 3
                : c >= 0xE0 && c < 0xF0 ? 2
                : c >= 0xC2 && c < 0xE0 ? 1
                                        : 0;
    if (!count)
        return '?';
    unsigned value = c & (0x7Fu >> (count + 1));
    for (int i = 0; i < count; i++) {
        if ((p[i] & 0xC0) != 0x80)
            return '?';
        value = (value << 6) | (p[i] & 0x3F);
    }
    if ((count == 2 && value < 0x800) || (count == 3 && value < 0x10000) ||
        (value >= 0xD800 && value <= 0xDFFF) || value > 0x10FFFF)
        return '?';
    *cursor = (const char *)p + count;
    return value;
}

static void unload_faces(void)
{
#if defined(PH_HAVE_FONTCONFIG) || defined(_WIN32)
    for (size_t i = 0; i < fallback_count; ++i)
        FT_Done_Face(fallback_faces[i]);
    fallback_count = 0;
#endif
#ifdef PH_HAVE_FONTCONFIG
    if (font_config)
        FcConfigDestroy(font_config);
    font_config = NULL;
#endif
    memset(fallback_glyphs, 0, sizeof fallback_glyphs);
    for (int i = 0; i < PH_FONT_STYLES; i++) {
        if (faces[i])
            FT_Done_Face(faces[i]);
        faces[i] = NULL;
    }
    if (library)
        FT_Done_FreeType(library);
    library = NULL;
    faces_ready = false;
}

static bool load_faces(void)
{
    static const struct { int mono; FT_Fixed weight; } wanted[PH_FONT_STYLES] = {
        [PH_FONT_REGULAR] = {0, 400}, [PH_FONT_MEDIUM] = {0, 500}, [PH_FONT_SEMIBOLD] = {0, 600},
        [PH_FONT_MONO] = {1, 400}, [PH_FONT_MONO_MEDIUM] = {1, 500},
    };

    if (faces_ready) return true;
    if (FT_Init_FreeType(&library)) return false;
    for (int i = 0; i < PH_FONT_STYLES; i++) {
        const unsigned char *bytes = wanted[i].mono ? font_mono_bytes : font_sans_bytes;
        FT_Long size = wanted[i].mono ? (FT_Long)sizeof font_mono_bytes : (FT_Long)sizeof font_sans_bytes;
        FT_MM_Var *axes = NULL;

        if (FT_New_Memory_Face(library, bytes, size, 0, &faces[i])) {
            unload_faces();
            return false;
        }
        /* Variable fonts: set the weight axis. A font without axes keeps its own weight. */
        if (FT_Get_MM_Var(faces[i], &axes) == 0 && axes) {
            FT_Fixed coords[8];
            FT_UInt n = axes->num_axis < 8 ? axes->num_axis : 8;
            for (FT_UInt a = 0; a < n; a++) {
                coords[a] = axes->axis[a].def;
                if (axes->axis[a].tag == FT_MAKE_TAG('w', 'g', 'h', 't'))
                    coords[a] = wanted[i].weight * 65536;
            }
            FT_Set_Var_Design_Coordinates(faces[i], n, coords);
            FT_Done_MM_Var(library, axes);
        }
        for (unsigned int c = 0; c < 95; c++) {
            FT_Load_Char(faces[i], c + 32, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING);
            advances[i][c] = (float)faces[i]->glyph->metrics.horiAdvance / (float)faces[i]->units_per_EM;
        }
    }
    faces_ready = true;
    return true;
}

static FT_Face load_fallback(unsigned c)
{
#if defined(PH_HAVE_FONTCONFIG) || defined(_WIN32)
    for (size_t i = 0; i < fallback_count; ++i)
        if (FT_Get_Char_Index(fallback_faces[i], c))
            return fallback_faces[i];
    if (fallback_count == SDL_arraysize(fallback_faces))
        return NULL;
    FT_Face face = NULL;
#endif
#ifdef PH_HAVE_FONTCONFIG
    if (!font_config)
        font_config = FcInitLoadConfigAndFonts();
    FcCharSet *charset = FcCharSetCreate();
    FcPattern *pattern = FcPatternCreate();
    if (font_config && charset && pattern && FcCharSetAddChar(charset, c) &&
        FcPatternAddCharSet(pattern, FC_CHARSET, charset)) {
        FcPatternAddBool(pattern, FC_SCALABLE, FcTrue);
        FcConfigSubstitute(font_config, pattern, FcMatchPattern);
        FcDefaultSubstitute(pattern);
        FcResult result;
        FcPattern *match = FcFontMatch(font_config, pattern, &result);
        if (match) {
            FcChar8 *path;
            int index = 0;
            FcPatternGetInteger(match, FC_INDEX, 0, &index);
            if (FcPatternGetString(match, FC_FILE, 0, &path) == FcResultMatch &&
                FT_New_Face(library, (const char *)path, index, &face) == 0 &&
                (!FT_IS_SCALABLE(face) || !FT_Get_Char_Index(face, c))) {
                FT_Done_Face(face);
                face = NULL;
            }
            FcPatternDestroy(match);
        }
    }
    if (pattern)
        FcPatternDestroy(pattern);
    if (charset)
        FcCharSetDestroy(charset);
#elif defined(_WIN32)
    static const wchar_t *const filenames[] = {
        L"segoeui.ttf", L"seguisym.ttf", L"seguiemj.ttf", L"YuGothM.ttc", L"meiryo.ttc",
        L"msyh.ttc", L"msjh.ttc", L"malgun.ttf", L"LeelawUI.ttf", L"Nirmala.ttf", L"arial.ttf",
    };
    wchar_t directory[MAX_PATH], filename[MAX_PATH];
    UINT length = GetWindowsDirectoryW(directory, SDL_arraysize(directory));
    if (length && length < SDL_arraysize(directory)) {
        for (size_t i = 0; i < SDL_arraysize(filenames); ++i) {
            char path[MAX_PATH * 4];
            FT_Face candidate;
            int written = swprintf(filename, SDL_arraysize(filename), L"%ls\\Fonts\\%ls",
                                   directory, filenames[i]);
            if (written <= 0 || (size_t)written >= SDL_arraysize(filename) ||
                !ph_narrow(filename, path, sizeof path) || FT_New_Face(library, path, 0, &candidate))
                continue;
            if (FT_IS_SCALABLE(candidate) && FT_Get_Char_Index(candidate, c)) {
                face = candidate;
                break;
            }
            FT_Done_Face(candidate);
        }
    }
#else
    (void)c;
#endif
#if defined(PH_HAVE_FONTCONFIG) || defined(_WIN32)
    if (face)
        fallback_faces[fallback_count++] = face;
    return face;
#else
    return NULL;
#endif
}

static FT_Face glyph_face(unsigned c, int style)
{
    if (c < 127 || FT_Get_Char_Index(faces[style], c))
        return faces[style];
    size_t slot = c % SDL_arraysize(fallback_glyphs);
    if (fallback_glyphs[slot].codepoint != c) {
        fallback_glyphs[slot].codepoint = c;
        fallback_glyphs[slot].face = load_fallback(c);
    }
    return fallback_glyphs[slot].face;
}

enum { MISSING_GLYPH_CAPACITY = 16 };

static void missing_glyph(unsigned c, char out[MISSING_GLYPH_CAPACITY])
{
    snprintf(out, MISSING_GLYPH_CAPACITY, "[U+%04X]", c);
}

static float advance(unsigned c, int size, int style)
{
    if (!load_faces())
        return .6f * (float)size;
    if (c < 32)
        c = '?';
    if (c < 127)
        return advances[style][c - 32] * (float)size;
    FT_Face face = glyph_face(c, style);
    if (!face) {
        char missing[MISSING_GLYPH_CAPACITY];
        missing_glyph(c, missing);
        float width = 0;
        for (const char *p = missing; *p; ++p)
            width += advances[style][*p - 32];
        return width * (float)size;
    }
    if (FT_Load_Char(face, c, FT_LOAD_NO_SCALE | FT_LOAD_NO_HINTING))
        return .6f * (float)size;
    return (float)face->glyph->metrics.horiAdvance * (float)size / (float)face->units_per_EM;
}
bool ph_text_attach(SDL_Renderer *renderer)
{
    for (font_context *f = fonts; f; f = f->next)
        if (f->renderer == renderer) return true;
    if (!renderer || !load_faces()) return false;
    font_context *f = calloc(1, sizeof *f);
    if (!f) return false;
    f->renderer = renderer; f->next = fonts; fonts = f;
    return true;
}

static raster_font *rasterize(font_context *context, int pixels, int style, unsigned first, FT_Face face)
{
    raster_font **oldest = &context->sizes;
    for (raster_font **link = &context->sizes; *link; link = &(*link)->next) {
        raster_font *r = *link;
        if (r->pixels == pixels && r->style == style && r->first == first && r->face == face) {
            r->used = ++context->draw_serial;
            return r;
        }
        if (r->used < (*oldest)->used)
            oldest = link;
    }
    if (context->atlas_count >= 48) {
        raster_font *r = *oldest;
        *oldest = r->next;
        SDL_DestroyTexture(r->atlas);
        free(r);
        context->atlas_count--;
    }
    raster_font *r = calloc(1, sizeof *r);
    int cell = (first == 32 ? pixels : 2 * pixels) + 8, row = pixels * 2 + 4;
    int width = cell * 16, height = row * 6;
    SDL_Surface *surface = SDL_CreateRGBSurfaceWithFormat(0, width, height, 32, SDL_PIXELFORMAT_RGBA32);
    if (!r || !surface || FT_Set_Pixel_Sizes(face, 0, (FT_UInt)pixels)) {
        free(r); if (surface) SDL_FreeSurface(surface); return NULL;
    }
    SDL_FillRect(surface, NULL, 0);
    for (unsigned int i = 0; i < 95; i++) {
        if (!FT_Get_Char_Index(face, i + first) ||
            FT_Load_Char(face, i + first, FT_LOAD_RENDER | FT_LOAD_TARGET_LIGHT | FT_LOAD_NO_BITMAP))
            continue;
        FT_GlyphSlot g = face->glyph;
        int x = (int)(i % 16u) * cell, y = (int)(i / 16u) * row;
        r->glyph[i] = (SDL_Rect){x, y, SDL_min(cell, (int)g->bitmap.width),
                                 SDL_min(row, (int)g->bitmap.rows)};
        r->bearing_x[i] = g->bitmap_left; r->bearing_y[i] = g->bitmap_top;
        for (unsigned int gy = 0; gy < (unsigned)r->glyph[i].h; gy++) {
            unsigned char *dst = (unsigned char *)surface->pixels + (y + (int)gy) * surface->pitch + x * 4;
            const unsigned char *src = g->bitmap.buffer + (int)gy * g->bitmap.pitch;
            for (unsigned int gx = 0; gx < (unsigned)r->glyph[i].w; gx++) {
                dst[gx * 4] = dst[gx * 4 + 1] = dst[gx * 4 + 2] = 255;
                dst[gx * 4 + 3] = src[gx];
            }
        }
    }
    r->atlas = SDL_CreateTextureFromSurface(context->renderer, surface);
    SDL_FreeSurface(surface);
    if (!r->atlas) { free(r); return NULL; }
    SDL_SetTextureBlendMode(r->atlas, SDL_BLENDMODE_BLEND);
    SDL_SetTextureScaleMode(r->atlas, SDL_ScaleModeNearest);
    r->first = first;
    r->pixels = pixels;
    r->style = style;
    r->face = face;
    r->used = ++context->draw_serial;
    r->next = context->sizes;
    context->sizes = r;
    context->atlas_count++;
    return r;
}

void ph_text_detach(SDL_Renderer *renderer)
{
    font_context **link = &fonts;
    while (*link) {
        font_context *f = *link;
        if (f->renderer == renderer) {
            *link = f->next;
            while (f->sizes) {
                raster_font *r = f->sizes; f->sizes = r->next;
                SDL_DestroyTexture(r->atlas); free(r);
            }
            free(f);
            if (!fonts) unload_faces();
            return;
        }
        link = &f->next;
    }
}

int ph_text_line_height(int scale)
{
    return font_size(scale) * 3 / 2;
}

int ph_text_width(const char *text, int scale)
{
    float x = 0, widest = 0;
    int size = font_size(scale), style = font_style(scale);
    if (!text) return 0;
    while (*text) {
        unsigned c = next_character(&text);
        if (c == '\n') {
            if (x > widest)
                widest = x;
            x = 0;
        } else
            x += advance(c, size, style);
    }
    return (int)((x > widest ? x : widest) + 0.99f);
}

static int layout(font_context *context, SDL_Color color, SDL_Renderer *renderer, const char *text,
                  int start_x, int start_y, int width, int scale)
{
    int size = font_size(scale), style = font_style(scale), line = ph_text_line_height(scale), y = start_y;
    float x = 0, sx = 1, sy = 1;
    if (renderer) SDL_RenderGetScale(renderer, &sx, &sy);
    if (sx <= 0) sx = 1;
    if (sy <= 0) sy = 1;
    if (!text || width < 1) return start_y;
    int pixels = SDL_clamp((int)lroundf(size * sy), 1, 256);
    float ascent = context ? (float)faces[style]->ascender * (float)size / (float)faces[style]->units_per_EM
                           : 0;
    raster_font *raster = NULL;
    while (*text) {
        if (*text == '\n') { x = 0; y += line; text++; continue; }
        if (*text == ' ') { if (x > 0) x += advance(' ', size, style); text++; continue; }
        size_t word = strcspn(text, " \n");
        float word_width = 0;
        for (const char *p = text; p < text + word;)
            word_width += advance(next_character(&p), size, style);
        if (x > 0 && x + word_width > (float)width) { x = 0; y += line; }
        for (const char *p = text; p < text + word;) {
            unsigned c = next_character(&p);
            float step = advance(c, size, style);
            if (x > 0 && x + step > (float)width) { x = 0; y += line; }
            if (context) {
                if (c < 32)
                    c = '?';
                FT_Face face = glyph_face(c, style);
                char missing[MISSING_GLYPH_CAPACITY] = "";
                if (!face) {
                    missing_glyph(c, missing);
                    face = faces[style];
                }
                float glyph_x = x;
                size_t glyph_count = missing[0] ? strlen(missing) : 1;
                for (size_t i = 0; i < glyph_count; ++i) {
                    unsigned glyph = missing[0] ? (unsigned char)missing[i] : c;
                    unsigned first = 32 + ((glyph - 32) / 95) * 95, index = glyph - first;
                    if (!raster || raster->first != first || raster->face != face) {
                        raster = rasterize(context, pixels, style, first, face);
                        if (raster) {
                            SDL_SetTextureColorMod(raster->atlas, color.r, color.g, color.b);
                            SDL_SetTextureAlphaMod(raster->atlas, color.a);
                        }
                    }
                    if (raster && raster->glyph[index].w && raster->glyph[index].h) {
                        SDL_Rect src = raster->glyph[index];
                        SDL_FRect dst = {
                            (roundf(((float)start_x + glyph_x) * sx) + (float)raster->bearing_x[index]) / sx,
                            (roundf(((float)y + ascent) * sy) - (float)raster->bearing_y[index]) / sy,
                            (float)src.w / sx, (float)src.h / sy
                        };
                        SDL_RenderCopyF(renderer, raster->atlas, &src, &dst);
                    }
                    if (missing[0])
                        glyph_x += advances[style][glyph - 32] * (float)size;
                }
            }
            x += step;
        }
        text += word;
    }
    return y + line;
}

int ph_text_height(const char *text, int width, int scale)
{
    return layout(NULL, (SDL_Color){0}, NULL, text, 0, 0, width, scale);
}

int ph_text_draw(SDL_Renderer *renderer, const char *text, int x, int y, int width, int scale,
                 SDL_Color color)
{
    font_context *f;
    for (f = fonts; f; f = f->next)
        if (f->renderer == renderer) break;
    if (!f) return y;
    return layout(f, color, renderer, text, x, y, width, scale);
}

int ph_ui_text_height(const char *text, int width, int scale)
{
    return ph_text_height(text, width, scale);
}

int ph_ui_draw_text(SDL_Renderer *renderer, const char *text, int x, int y, int width, int scale,
                    SDL_Color color)
{
    return ph_text_draw(renderer, text, x, y, width, scale, color);
}
