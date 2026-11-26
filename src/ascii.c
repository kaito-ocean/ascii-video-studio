// ascii.c - ASCII conversion engine. See ascii.h.

#include "ascii.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

const AsciiPreset ascii_presets[] = {
    { "Classic",  "@%#*+=-:. " },
    { "Detailed", "$@B%8&WM#*oahkbdpqwmZO0QLCJUYXzcvunxrjft/\\|()1{}[]?-_+~<>i!lI;:,\"^`'. " },
    { "Blocks",   "\xE2\x96\x88\xE2\x96\x93\xE2\x96\x92\xE2\x96\x91 " },   // █▓▒░ and space
    { "Binary",   "01" },
    { "Minimal",  "#+. " },
};
const int ascii_preset_count = (int)(sizeof(ascii_presets) / sizeof(ascii_presets[0]));

const char *ascii_preset_name(int index)
{
    return index >= 0 && index < ascii_preset_count ? ascii_presets[index].name : "";
}

const char *ascii_preset_charset(int index)
{
    return index >= 0 && index < ascii_preset_count ? ascii_presets[index].charset : "";
}

// Characters used for edge directions (index = edge_dir - 1)
static const int EDGE_GLYPHS[4] = { '|', '/', '-', '\\' };
#define EDGE_GLYPH_THRESHOLD 0.35f

static float clampf(float v, float lo, float hi)
{
    return v < lo ? lo : (v > hi ? hi : v);
}

// ---------------------------------------------------------------- UTF-8

int ascii_utf8_encode(int cp, char out[4])
{
    if (cp < 0x80) {
        out[0] = (char)cp;
        return 1;
    }
    if (cp < 0x800) {
        out[0] = (char)(0xC0 | (cp >> 6));
        out[1] = (char)(0x80 | (cp & 0x3F));
        return 2;
    }
    if (cp < 0x10000) {
        out[0] = (char)(0xE0 | (cp >> 12));
        out[1] = (char)(0x80 | ((cp >> 6) & 0x3F));
        out[2] = (char)(0x80 | (cp & 0x3F));
        return 3;
    }
    out[0] = (char)(0xF0 | (cp >> 18));
    out[1] = (char)(0x80 | ((cp >> 12) & 0x3F));
    out[2] = (char)(0x80 | ((cp >> 6) & 0x3F));
    out[3] = (char)(0x80 | (cp & 0x3F));
    return 4;
}

int ascii_utf8_decode(const char *str, int *cp)
{
    const unsigned char *s = (const unsigned char *)str;
    int len;
    int value;
    if (s[0] < 0x80) {
        *cp = s[0];
        return 1;
    } else if ((s[0] & 0xE0) == 0xC0) {
        len = 2;
        value = s[0] & 0x1F;
    } else if ((s[0] & 0xF0) == 0xE0) {
        len = 3;
        value = s[0] & 0x0F;
    } else if ((s[0] & 0xF8) == 0xF0) {
        len = 4;
        value = s[0] & 0x07;
    } else {
        return 0;
    }
    for (int i = 1; i < len; i++) {
        if ((s[i] & 0xC0) != 0x80) return 0;   // also stops at '\0'
        value = (value << 6) | (s[i] & 0x3F);
    }
    *cp = value;
    return len;
}

// ---------------------------------------------------------------- settings

AsciiSettings ascii_default_settings(void)
{
    AsciiSettings s;
    memset(&s, 0, sizeof(s));
    s.cols = 100;
    s.rows = 50;
    s.contrast = 1.0f;
    s.gamma = 1.0f;
    ascii_set_charset(&s, ASCII_DEFAULT_CHARSET);
    return s;
}

bool ascii_set_charset(AsciiSettings *s, const char *charset)
{
    size_t bytes = strlen(charset);
    if (bytes == 0 || bytes >= ASCII_MAX_CHARSET_BYTES) {
        return false;
    }
    int glyphs[ASCII_MAX_CHARSET];
    int count = 0;
    const char *p = charset;
    while (*p != '\0') {
        int cp;
        int used = ascii_utf8_decode(p, &cp);
        if (used == 0 || count == ASCII_MAX_CHARSET) return false;
        if (cp < 32 || (cp >= 127 && cp < 160)) return false;   // control characters
        glyphs[count++] = cp;
        p += used;
    }
    memcpy(s->charset, charset, bytes + 1);
    memcpy(s->glyphs, glyphs, (size_t)count * sizeof(int));
    s->glyph_count = count;
    return true;
}

int ascii_rows_for_aspect(int img_w, int img_h, int cols, float char_aspect)
{
    if (img_w <= 0 || img_h <= 0 || cols <= 0) {
        return 1;
    }
    int rows = (int)lroundf((float)cols * (float)img_h / (float)img_w * char_aspect);
    if (rows < 1) rows = 1;
    if (rows > ASCII_MAX_GRID) rows = ASCII_MAX_GRID;
    return rows;
}

// ---------------------------------------------------------------- frame memory

void ascii_frame_init(AsciiFrame *f)
{
    memset(f, 0, sizeof(*f));
}

void ascii_frame_free(AsciiFrame *f)
{
    free(f->glyphs);
    free(f->colors);
    free(f->tone);
    free(f->work);
    free(f->edge_dir);
    ascii_frame_init(f);
}

bool ascii_frame_resize(AsciiFrame *f, int cols, int rows)
{
    if (cols < 1 || rows < 1 || cols > ASCII_MAX_GRID || rows > ASCII_MAX_GRID) {
        return false;
    }
    if (f->glyphs != NULL && f->cols == cols && f->rows == rows) {
        return true;  // same size: reuse the existing buffers
    }
    size_t n = (size_t)cols * (size_t)rows;
    // Free and allocate fresh: contents are recomputed every frame anyway.
    ascii_frame_free(f);
    f->glyphs = malloc(n * sizeof(int));
    f->colors = malloc(n * 3);
    f->tone = malloc(n * sizeof(float));
    f->work = malloc(n * sizeof(float));
    f->edge_dir = malloc(n);
    if (!f->glyphs || !f->colors || !f->tone || !f->work || !f->edge_dir) {
        ascii_frame_free(f);
        return false;
    }
    f->cols = cols;
    f->rows = rows;
    return true;
}

// ---------------------------------------------------------------- conversion steps

// Tone curve for every possible gray value, computed once per frame.
static void build_tone_curve(const AsciiSettings *s, float curve[256])
{
    float contrast = clampf(s->contrast, 0.0f, 10.0f);
    float gamma = clampf(s->gamma, 0.1f, 10.0f);
    for (int g = 0; g < 256; g++) {
        float v = (float)g / 255.0f;
        v = (v - 0.5f) * contrast + 0.5f + s->brightness;
        v = clampf(v, 0.0f, 1.0f);
        curve[g] = powf(v, 1.0f / gamma);
    }
}

// Averages the pixels under every cell. Writes tone (via curve) and colors.
static void average_cells(const AsciiImage *img, const float curve[256], bool color,
                          AsciiFrame *f)
{
    const int w = img->width;
    const int h = img->height;

    for (int r = 0; r < f->rows; r++) {
        // Pixel rows covered by this cell row: [y0, y1)
        int y0 = (int)((int64_t)r * h / f->rows);
        int y1 = (int)((int64_t)(r + 1) * h / f->rows);
        if (y1 <= y0) y1 = y0 + 1;   // grid finer than image: use one pixel
        if (y1 > h) y1 = h;

        for (int c = 0; c < f->cols; c++) {
            int x0 = (int)((int64_t)c * w / f->cols);
            int x1 = (int)((int64_t)(c + 1) * w / f->cols);
            if (x1 <= x0) x1 = x0 + 1;
            if (x1 > w) x1 = w;

            uint64_t sum = 0, sr = 0, sg = 0, sb = 0;
            for (int y = y0; y < y1; y++) {
                const uint8_t *row = img->gray + (size_t)y * (size_t)img->gray_stride;
                for (int x = x0; x < x1; x++) {
                    sum += row[x];
                }
                if (color) {
                    const uint8_t *px = img->rgb + (size_t)y * (size_t)img->rgb_stride + x0 * 3;
                    for (int x = x0; x < x1; x++, px += 3) {
                        sr += px[0];
                        sg += px[1];
                        sb += px[2];
                    }
                }
            }
            uint64_t count = (uint64_t)(y1 - y0) * (uint64_t)(x1 - x0);
            int i = r * f->cols + c;
            f->tone[i] = curve[(sum + count / 2) / count];
            if (color) {
                f->colors[i * 3 + 0] = (uint8_t)((sr + count / 2) / count);
                f->colors[i * 3 + 1] = (uint8_t)((sg + count / 2) / count);
                f->colors[i * 3 + 2] = (uint8_t)((sb + count / 2) / count);
            }
        }
    }
}

// Value at (c, r), with coordinates clamped to the grid edge.
static float cell_at(const float *grid, int cols, int rows, int c, int r)
{
    if (c < 0) c = 0;
    if (c >= cols) c = cols - 1;
    if (r < 0) r = 0;
    if (r >= rows) r = rows - 1;
    return grid[r * cols + c];
}

// Unsharp mask: tone += amount * (tone - blurred tone)
static void sharpen(AsciiFrame *f, float amount)
{
    for (int r = 0; r < f->rows; r++) {
        for (int c = 0; c < f->cols; c++) {
            float sum = 0.0f;
            for (int dy = -1; dy <= 1; dy++)
                for (int dx = -1; dx <= 1; dx++)
                    sum += cell_at(f->tone, f->cols, f->rows, c + dx, r + dy);
            f->work[r * f->cols + c] = sum / 9.0f;
        }
    }
    int n = f->cols * f->rows;
    for (int i = 0; i < n; i++) {
        f->tone[i] = clampf(f->tone[i] + amount * (f->tone[i] - f->work[i]), 0.0f, 1.0f);
    }
}

// Sobel edge detection on the cell grid. Blends the outline into tone and
// records a direction code (1..4) for strong edges in edge_dir.
static void detect_edges(AsciiFrame *f, float amount, bool want_dirs,
                         float cell_w, float cell_h)
{
    const int cols = f->cols, rows = f->rows;
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            float tl = cell_at(f->tone, cols, rows, c - 1, r - 1);
            float t  = cell_at(f->tone, cols, rows, c,     r - 1);
            float tr = cell_at(f->tone, cols, rows, c + 1, r - 1);
            float l  = cell_at(f->tone, cols, rows, c - 1, r);
            float rt = cell_at(f->tone, cols, rows, c + 1, r);
            float bl = cell_at(f->tone, cols, rows, c - 1, r + 1);
            float b  = cell_at(f->tone, cols, rows, c,     r + 1);
            float br = cell_at(f->tone, cols, rows, c + 1, r + 1);

            float gx = (tr + 2 * rt + br) - (tl + 2 * l + bl);
            float gy = (bl + 2 * b + br) - (tl + 2 * t + tr);
            float mag = clampf(sqrtf(gx * gx + gy * gy) / 2.0f, 0.0f, 1.0f);
            int i = r * cols + c;
            f->work[i] = mag;

            f->edge_dir[i] = 0;
            if (want_dirs && mag >= EDGE_GLYPH_THRESHOLD) {
                // Cells are not square: convert to pixel-space gradient first.
                float angle = atan2f(gy / cell_h, gx / cell_w) * 180.0f / 3.14159265f;
                if (angle < 0.0f) angle += 180.0f;
                // The edge runs perpendicular to the gradient.
                if (angle < 22.5f || angle >= 157.5f) f->edge_dir[i] = 1;      // |
                else if (angle < 67.5f)                f->edge_dir[i] = 2;      // /
                else if (angle < 112.5f)               f->edge_dir[i] = 3;      // -
                else                                   f->edge_dir[i] = 4;      // backslash
            }
        }
    }
    // Edges are drawn dark (dense characters) on a light background.
    int n = cols * rows;
    for (int i = 0; i < n; i++) {
        float outline = 1.0f - f->work[i];
        f->tone[i] = f->tone[i] + (outline - f->tone[i]) * amount;
    }
}

// Maps tone (0..1) to a glyph index for every cell, optionally with dithering.
static void quantize(AsciiFrame *f, const AsciiSettings *s)
{
    const int n = s->glyph_count;
    const int cols = f->cols, rows = f->rows;
    const float steps = (float)(n - 1);

    if (!s->dither || n < 2) {
        for (int i = 0; i < cols * rows; i++) {
            int idx = (int)(f->tone[i] * steps + 0.5f);
            f->glyphs[i] = s->glyphs[idx];
        }
        return;
    }

    // Floyd-Steinberg: push each cell's rounding error onto its unvisited
    // neighbours so that, on average, the tone stays correct.
    memcpy(f->work, f->tone, (size_t)cols * (size_t)rows * sizeof(float));
    for (int r = 0; r < rows; r++) {
        for (int c = 0; c < cols; c++) {
            int i = r * cols + c;
            float v = clampf(f->work[i], 0.0f, 1.0f);
            int idx = (int)(v * steps + 0.5f);
            float err = v - (float)idx / steps;
            f->glyphs[i] = s->glyphs[idx];

            if (c + 1 < cols) {
                f->work[i + 1] += err * 7.0f / 16.0f;
            }
            if (r + 1 < rows) {
                if (c > 0) {
                    f->work[i + cols - 1] += err * 3.0f / 16.0f;
                }
                f->work[i + cols] += err * 5.0f / 16.0f;
                if (c + 1 < cols) {
                    f->work[i + cols + 1] += err * 1.0f / 16.0f;
                }
            }
        }
    }
}

bool ascii_convert(const AsciiImage *img, const AsciiSettings *s, AsciiFrame *out)
{
    if (img == NULL || img->gray == NULL || img->width < 1 || img->height < 1 ||
        img->gray_stride < img->width || s->glyph_count < 1) {
        return false;
    }
    bool color = s->color && img->rgb != NULL && img->rgb_stride >= img->width * 3;
    if (!ascii_frame_resize(out, s->cols, s->rows)) {
        return false;
    }
    const int n = out->cols * out->rows;

    float curve[256];
    build_tone_curve(s, curve);
    average_cells(img, curve, color, out);
    out->has_color = color;

    if (s->sharpen > 0.0f) {
        sharpen(out, clampf(s->sharpen, 0.0f, 4.0f));
    }

    if (s->invert) {
        for (int i = 0; i < n; i++) out->tone[i] = 1.0f - out->tone[i];
    }

    // After invert, so outlines are always dense characters on a blank
    // background, whichever way the picture is inverted.
    bool edges = s->edges > 0.0f || s->edge_glyphs;
    if (edges) {
        float cell_w = (float)img->width / (float)out->cols;
        float cell_h = (float)img->height / (float)out->rows;
        detect_edges(out, clampf(s->edges, 0.0f, 1.0f), s->edge_glyphs, cell_w, cell_h);
    }

    if (s->posterize >= 2) {
        float steps = (float)(s->posterize - 1);
        for (int i = 0; i < n; i++) {
            out->tone[i] = floorf(out->tone[i] * steps + 0.5f) / steps;
        }
    }

    quantize(out, s);

    if (edges && s->edge_glyphs) {
        for (int i = 0; i < n; i++) {
            if (out->edge_dir[i] != 0) {
                out->glyphs[i] = EDGE_GLYPHS[out->edge_dir[i] - 1];
            }
        }
    }
    return true;
}

// ---------------------------------------------------------------- helpers

void ascii_rgba_to_gray(const uint8_t *rgba, int w, int h, uint8_t *gray)
{
    size_t n = (size_t)w * (size_t)h;
    for (size_t i = 0; i < n; i++) {
        const uint8_t *p = rgba + i * 4;
        // Rec.601 luma weights (0.299, 0.587, 0.114) scaled to sum to 256
        unsigned y = (77u * p[0] + 150u * p[1] + 29u * p[2] + 128u) >> 8;
        // Transparent pixels fade to black
        gray[i] = (uint8_t)((y * p[3] + 127u) / 255u);
    }
}

void ascii_frame_print_ansi(const AsciiFrame *f, FILE *out)
{
    if (!f->has_color) {
        ascii_frame_print(f, out);
        return;
    }
    char buf[4];
    for (int r = 0; r < f->rows; r++) {
        int last = -1;
        for (int c = 0; c < f->cols; c++) {
            int i = r * f->cols + c;
            const uint8_t *rgb = f->colors + i * 3;
            // 6x6x6 color cube of the 256-color palette starts at index 16
            int code = 16 + 36 * ((rgb[0] * 5 + 127) / 255) +
                            6 * ((rgb[1] * 5 + 127) / 255) +
                                ((rgb[2] * 5 + 127) / 255);
            if (code != last) {
                fprintf(out, "\x1b[38;5;%dm", code);
                last = code;
            }
            int len = ascii_utf8_encode(f->glyphs[i], buf);
            fwrite(buf, 1, (size_t)len, out);
        }
        fputs("\x1b[0m\n", out);
    }
}

void ascii_frame_print(const AsciiFrame *f, FILE *out)
{
    char buf[4];
    for (int r = 0; r < f->rows; r++) {
        const int *row = f->glyphs + (size_t)r * (size_t)f->cols;
        for (int c = 0; c < f->cols; c++) {
            int len = ascii_utf8_encode(row[c], buf);
            fwrite(buf, 1, (size_t)len, out);
        }
        fputc('\n', out);
    }
}
