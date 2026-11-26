// render.c - CoreText glyph atlas and CPU frame renderer. See render.h.

#include "render.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include <CoreGraphics/CoreGraphics.h>
#include <CoreText/CoreText.h>

#define LOOKUP_SIZE 0x2900          // codepoints below this can be looked up

struct GlyphAtlas {
    int cell_w;
    int cell_h;
    int glyph_count;
    uint8_t *masks;                 // glyph_count masks of cell_w * cell_h bytes
    bool *empty;                    // mask has no visible pixels
    int16_t lookup[LOOKUP_SIZE];    // codepoint -> mask index, -1 = none
    int fallback;                   // mask used for unknown codepoints ('?')
};

// Codepoint ranges included in every atlas.
static const int RANGES[][2] = {
    { 0x0020, 0x007E },   // ASCII
    { 0x00A0, 0x00FF },   // Latin-1
    { 0x2500, 0x257F },   // box drawing
    { 0x2580, 0x259F },   // block elements (generated, not from the font)
    { 0x25A0, 0x25FF },   // geometric shapes
    { 0x2800, 0x28FF },   // braille patterns
};
#define RANGE_COUNT ((int)(sizeof(RANGES) / sizeof(RANGES[0])))

static void set_error(char *err, size_t size, const char *msg)
{
    if (err != NULL && size > 0) snprintf(err, size, "%s", msg);
}

static bool is_block_element(int cp)
{
    return cp >= 0x2580 && cp <= 0x259F;
}

// Coverage (0..255) of block element cp at pixel (x, y) of a w x h cell,
// generated so blocks tile seamlessly in every font.
static uint8_t block_coverage(int cp, int x, int y, int w, int h)
{
    float fx = ((float)x + 0.5f) / (float)w;
    float fy = ((float)y + 0.5f) / (float)h;

    if (cp == 0x2580) return fy < 0.5f ? 255 : 0;                       // upper half
    if (cp >= 0x2581 && cp <= 0x2588) {                                  // lower eighths, full block
        float fill = (float)(cp - 0x2580) / 8.0f;
        return fy >= 1.0f - fill ? 255 : 0;
    }
    if (cp >= 0x2589 && cp <= 0x258F) {                                  // left eighths
        float fill = (float)(0x2590 - cp) / 8.0f;
        return fx < fill ? 255 : 0;
    }
    if (cp == 0x2590) return fx >= 0.5f ? 255 : 0;                      // right half
    if (cp == 0x2591) return 64;                                         // light shade
    if (cp == 0x2592) return 128;                                        // medium shade
    if (cp == 0x2593) return 192;                                        // dark shade
    if (cp == 0x2594) return fy < 0.125f ? 255 : 0;                     // upper eighth
    if (cp == 0x2595) return fx >= 0.875f ? 255 : 0;                    // right eighth

    // Quadrants: 1 = upper-left, 2 = upper-right, 4 = lower-left, 8 = lower-right
    static const uint8_t QUADS[10] = { 4, 8, 1, 1 | 4 | 8, 1 | 8, 1 | 2 | 4, 1 | 2 | 8, 2, 2 | 4, 2 | 4 | 8 };
    int bits = QUADS[cp - 0x2596];
    int q = (fy < 0.5f ? 0 : 2) + (fx < 0.5f ? 0 : 1);
    return (bits & (1 << q)) ? 255 : 0;
}

// Creates the CoreText font for a font spec (see render.h).
static CTFontRef create_font(const char *spec, int size, char *err, size_t err_size)
{
    if (strcmp(spec, RENDER_SYSTEM_MONO) == 0) {
        CTFontRef f = CTFontCreateUIFontForLanguage(kCTFontUIFontUserFixedPitch, size, NULL);
        if (f == NULL) set_error(err, err_size, "System monospaced font unavailable");
        return f;
    }

    size_t len = strlen(spec);
    bool is_file = strchr(spec, '/') != NULL ||
                   (len > 4 && (strcasecmp(spec + len - 4, ".ttf") == 0 ||
                                strcasecmp(spec + len - 4, ".otf") == 0 ||
                                strcasecmp(spec + len - 4, ".ttc") == 0));
    if (is_file) {
        CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)spec,
                                                               (CFIndex)strlen(spec), false);
        CFArrayRef descs = url ? CTFontManagerCreateFontDescriptorsFromURL(url) : NULL;
        if (url) CFRelease(url);
        if (descs == NULL || CFArrayGetCount(descs) == 0) {
            if (descs) CFRelease(descs);
            set_error(err, err_size, "Cannot read font file");
            return NULL;
        }
        CTFontDescriptorRef d = CFArrayGetValueAtIndex(descs, 0);
        CTFontRef f = CTFontCreateWithFontDescriptor(d, size, NULL);
        CFRelease(descs);
        if (f == NULL) set_error(err, err_size, "Not a valid font file");
        return f;
    }

    // PostScript name. CoreText silently substitutes another font for unknown
    // names, so check that we got what was asked for.
    CFStringRef name = CFStringCreateWithCString(NULL, spec, kCFStringEncodingUTF8);
    if (name == NULL) {
        set_error(err, err_size, "Invalid font name");
        return NULL;
    }
    CTFontRef f = CTFontCreateWithName(name, size, NULL);
    CFStringRef got = f ? CTFontCopyPostScriptName(f) : NULL;
    bool ok = got != NULL && CFStringCompare(got, name, 0) == kCFCompareEqualTo;
    if (got) CFRelease(got);
    CFRelease(name);
    if (!ok) {
        if (f) CFRelease(f);
        set_error(err, err_size, "Font not installed");
        return NULL;
    }
    return f;
}

// Finds a glyph for cp in font, or in a fallback font chosen by CoreText.
// Returns the font to draw with (+1 retained) or NULL if nothing has it.
static CTFontRef glyph_for(CTFontRef font, int cp, CGGlyph *glyph)
{
    UniChar ch = (UniChar)cp;
    if (CTFontGetGlyphsForCharacters(font, &ch, glyph, 1) && *glyph != 0) {
        CFRetain(font);
        return font;
    }
    CFStringRef str = CFStringCreateWithCharacters(NULL, &ch, 1);
    if (str == NULL) return NULL;
    CTFontRef fb = CTFontCreateForString(font, str, CFRangeMake(0, 1));
    CFRelease(str);
    if (fb && CTFontGetGlyphsForCharacters(fb, &ch, glyph, 1) && *glyph != 0) return fb;
    if (fb) CFRelease(fb);
    return NULL;
}

GlyphAtlas *render_atlas_create(const char *font_spec, int size, char *err, size_t err_size)
{
    if (size < RENDER_MIN_FONT) size = RENDER_MIN_FONT;
    if (size > RENDER_MAX_FONT) size = RENDER_MAX_FONT;

    CTFontRef font = create_font(font_spec, size, err, err_size);
    if (font == NULL) return NULL;

    GlyphAtlas *a = calloc(1, sizeof(*a));
    if (a == NULL) {
        CFRelease(font);
        set_error(err, err_size, "Out of memory");
        return NULL;
    }

    // Cell: advance of 'M' wide, ascent + descent tall.
    CGFloat ascent = CTFontGetAscent(font), descent = CTFontGetDescent(font);
    CGGlyph mg;
    UniChar m = 'M';
    CGSize adv = { size * 0.6, 0 };
    if (CTFontGetGlyphsForCharacters(font, &m, &mg, 1)) {
        CTFontGetAdvancesForGlyphs(font, kCTFontOrientationHorizontal, &mg, &adv, 1);
    }
    a->cell_w = (int)lround(adv.width) < 1 ? 1 : (int)lround(adv.width);
    a->cell_h = (int)ceil(ascent + descent) < 1 ? 1 : (int)ceil(ascent + descent);
    CGFloat baseline = round(descent);   // from the bottom of the cell

    int total = 0;
    for (int r = 0; r < RANGE_COUNT; r++) total += RANGES[r][1] - RANGES[r][0] + 1;
    size_t cell_px = (size_t)a->cell_w * (size_t)a->cell_h;
    a->masks = calloc((size_t)total, cell_px);
    a->empty = calloc((size_t)total, sizeof(bool));
    uint8_t *canvas = calloc(1, cell_px);
    CGColorSpaceRef gray = CGColorSpaceCreateDeviceGray();
    CGContextRef ctx = canvas && gray
        ? CGBitmapContextCreate(canvas, (size_t)a->cell_w, (size_t)a->cell_h, 8,
                                (size_t)a->cell_w, gray, kCGImageAlphaNone)
        : NULL;
    if (a->masks == NULL || a->empty == NULL || ctx == NULL) {
        if (ctx) CGContextRelease(ctx);
        if (gray) CGColorSpaceRelease(gray);
        free(canvas);
        CFRelease(font);
        render_atlas_destroy(a);
        set_error(err, err_size, "Out of memory");
        return NULL;
    }
    CGContextSetGrayFillColor(ctx, 1.0, 1.0);
    CGContextSetShouldAntialias(ctx, true);
    CGContextSetShouldSmoothFonts(ctx, false);   // grayscale antialiasing only

    for (int cp = 0; cp < LOOKUP_SIZE; cp++) a->lookup[cp] = -1;

    int n = 0;
    for (int r = 0; r < RANGE_COUNT; r++) {
        for (int cp = RANGES[r][0]; cp <= RANGES[r][1]; cp++) {
            uint8_t *mask = a->masks + (size_t)n * cell_px;
            bool have = true;

            if (is_block_element(cp)) {
                for (int y = 0; y < a->cell_h; y++)
                    for (int x = 0; x < a->cell_w; x++)
                        mask[y * a->cell_w + x] = block_coverage(cp, x, y, a->cell_w, a->cell_h);
            } else {
                CGGlyph g;
                CTFontRef f = glyph_for(font, cp, &g);
                if (f != NULL) {
                    // Center glyphs whose advance differs from the cell (fallback fonts).
                    CGSize gadv;
                    CTFontGetAdvancesForGlyphs(f, kCTFontOrientationHorizontal, &g, &gadv, 1);
                    CGPoint pos = { round((a->cell_w - gadv.width) / 2.0), baseline };
                    memset(canvas, 0, cell_px);
                    CTFontDrawGlyphs(f, &g, &pos, 1, ctx);
                    CGContextFlush(ctx);
                    memcpy(mask, canvas, cell_px);   // bitmap rows are stored top-down
                    CFRelease(f);
                } else {
                    have = false;
                }
            }

            bool empty = true;
            for (size_t p = 0; p < cell_px; p++) {
                if (mask[p] != 0) {
                    empty = false;
                    break;
                }
            }
            a->empty[n] = empty;
            bool blank_char = cp == ' ' || cp == 0xA0 || cp == 0x2800;
            if (have && (!empty || blank_char)) a->lookup[cp] = (int16_t)n;
            if (cp == '?') a->fallback = n;
            n++;
        }
    }
    a->glyph_count = n;

    CGContextRelease(ctx);
    CGColorSpaceRelease(gray);
    free(canvas);
    CFRelease(font);
    return a;
}

void render_atlas_destroy(GlyphAtlas *a)
{
    if (a == NULL) return;
    free(a->masks);
    free(a->empty);
    free(a);
}

int render_cell_width(const GlyphAtlas *a)
{
    return a->cell_w;
}

int render_cell_height(const GlyphAtlas *a)
{
    return a->cell_h;
}

float render_cell_aspect(const GlyphAtlas *a)
{
    return (float)a->cell_w / (float)a->cell_h;
}

void render_output_size(const GlyphAtlas *a, int cols, int rows, int *width, int *height)
{
    *width = cols * a->cell_w;
    *height = rows * a->cell_h;
}

static int glyph_index(const GlyphAtlas *a, int cp)
{
    if (cp >= 0 && cp < LOOKUP_SIZE && a->lookup[cp] >= 0) return a->lookup[cp];
    return a->fallback;
}

void render_frame_rgb(const GlyphAtlas *a, const AsciiFrame *frame, const RenderStyle *style,
                      uint8_t *dst, int stride)
{
    const int cw = a->cell_w, ch = a->cell_h;
    const size_t cell_px = (size_t)cw * (size_t)ch;
    const bool colored = style->use_cell_colors && frame->has_color;
    const int br = style->bg[0], bgc = style->bg[1], bb = style->bg[2];

    for (int r = 0; r < frame->rows; r++) {
        for (int c = 0; c < frame->cols; c++) {
            int i = r * frame->cols + c;
            int gi = glyph_index(a, frame->glyphs[i]);
            const uint8_t *fg = colored ? frame->colors + i * 3 : style->fg;
            const uint8_t *mask = a->masks + (size_t)gi * cell_px;
            uint8_t *out = dst + (size_t)(r * ch) * (size_t)stride + (size_t)(c * cw) * 3;
            const int fr = fg[0], fgc = fg[1], fb = fg[2];

            for (int y = 0; y < ch; y++, out += stride, mask += cw) {
                uint8_t *px = out;
                if (a->empty[gi]) {
                    for (int x = 0; x < cw; x++, px += 3) {
                        px[0] = (uint8_t)br;
                        px[1] = (uint8_t)bgc;
                        px[2] = (uint8_t)bb;
                    }
                    continue;
                }
                // bg * (1 - alpha) + fg * alpha, all non-negative so rounding is right
                for (int x = 0; x < cw; x++, px += 3) {
                    int m = mask[x], inv = 255 - m;
                    px[0] = (uint8_t)((br * inv + fr * m + 127) / 255);
                    px[1] = (uint8_t)((bgc * inv + fgc * m + 127) / 255);
                    px[2] = (uint8_t)((bb * inv + fb * m + 127) / 255);
                }
            }
        }
    }
}

void render_frame_coverage(const GlyphAtlas *a, const AsciiFrame *frame,
                           uint8_t *dst, int stride)
{
    const int cw = a->cell_w, ch = a->cell_h;
    const size_t cell_px = (size_t)cw * (size_t)ch;

    for (int r = 0; r < frame->rows; r++) {
        for (int c = 0; c < frame->cols; c++) {
            int gi = glyph_index(a, frame->glyphs[r * frame->cols + c]);
            const uint8_t *mask = a->masks + (size_t)gi * cell_px;
            uint8_t *out = dst + (size_t)(r * ch) * (size_t)stride + (size_t)(c * cw);
            for (int y = 0; y < ch; y++) {
                memcpy(out + (size_t)y * (size_t)stride, mask + (size_t)y * (size_t)cw, (size_t)cw);
            }
        }
    }
}
