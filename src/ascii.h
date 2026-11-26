// ascii.h - ASCII conversion engine.
// Pure C: no raylib, no FFmpeg. Takes pixels, returns a grid of characters.
//
// Pipeline per frame:
//   average each cell -> tone curve (brightness/contrast/gamma) -> sharpen
//   -> invert -> edge detection -> posterize -> quantize (optional dithering)
//   -> character per cell (+ optional average color per cell)

#ifndef ASCII_H
#define ASCII_H

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>

#define ASCII_MAX_CHARSET 96              // max characters in a character set
#define ASCII_MAX_CHARSET_BYTES 384       // same, as UTF-8 text (up to 4 bytes each)
#define ASCII_MAX_GRID    1000            // max columns or rows
#define ASCII_DEFAULT_CHARSET "@%#*+=-:. "
#define ASCII_CHAR_ASPECT 0.5f            // typical terminal glyph width / height

// Pixels to convert. gray is required; rgb (3 bytes per pixel) is optional and
// only used in color mode. Strides are bytes per row.
typedef struct {
    const uint8_t *gray;
    int gray_stride;
    const uint8_t *rgb;
    int rgb_stride;
    int width;
    int height;
} AsciiImage;

typedef struct {
    int cols;
    int rows;
    char charset[ASCII_MAX_CHARSET_BYTES];  // UTF-8, ordered dark -> light
    int glyphs[ASCII_MAX_CHARSET];          // charset decoded to codepoints
    int glyph_count;

    float brightness;   // -1..1, added to the tone (0 = unchanged)
    float contrast;     //  0..3, scales around mid-gray (1 = unchanged)
    float gamma;        // 0.1..5, >1 brightens mid-tones (1 = unchanged)
    bool invert;

    bool color;         // also compute the average color of every cell
    bool dither;        // Floyd-Steinberg error diffusion between cells
    float edges;        // 0..1: blend between normal image (0) and edge outline (1)
    bool edge_glyphs;   // draw strong edges with / \ | - characters
    float sharpen;      // 0..2 (0 = off)
    int posterize;      // 0 = off, otherwise number of tone steps (2..16)
} AsciiSettings;

// One converted frame. glyphs: cols*rows Unicode codepoints, row by row.
// colors: 3 bytes (RGB) per cell, valid only when has_color is true.
typedef struct {
    int cols;
    int rows;
    int *glyphs;
    uint8_t *colors;
    bool has_color;
    float *tone;        // internal work buffers (one value per cell)
    float *work;
    uint8_t *edge_dir;
} AsciiFrame;

typedef struct {
    const char *name;
    const char *charset;
} AsciiPreset;

extern const AsciiPreset ascii_presets[];
extern const int ascii_preset_count;

// Same presets, by index (for callers that cannot use the array, e.g. Swift).
const char *ascii_preset_name(int index);
const char *ascii_preset_charset(int index);

AsciiSettings ascii_default_settings(void);

// Copies a UTF-8 charset into settings. Rejects empty, too long, invalid UTF-8
// or control characters, leaving settings unchanged.
bool ascii_set_charset(AsciiSettings *s, const char *charset);

// Rows needed so the ASCII picture keeps the image's proportions.
// char_aspect = glyph cell width / height.
int ascii_rows_for_aspect(int img_w, int img_h, int cols, float char_aspect);

void ascii_frame_init(AsciiFrame *f);
bool ascii_frame_resize(AsciiFrame *f, int cols, int rows);
void ascii_frame_free(AsciiFrame *f);

// Converts img into out using settings s. out is resized if needed.
bool ascii_convert(const AsciiImage *img, const AsciiSettings *s, AsciiFrame *out);

// Converts tightly packed RGBA pixels to grayscale (gray must hold w*h bytes).
void ascii_rgba_to_gray(const uint8_t *rgba, int w, int h, uint8_t *gray);

// UTF-8 helpers. encode writes up to 4 bytes and returns the count.
int ascii_utf8_encode(int codepoint, char out[4]);
// Decodes one codepoint from s; returns bytes used, 0 on invalid input.
int ascii_utf8_decode(const char *s, int *codepoint);

// Writes the frame as UTF-8 text, one line per row.
void ascii_frame_print(const AsciiFrame *f, FILE *out);

// Same, with 256-color ANSI escape codes per cell when the frame has color
// (works in macOS Terminal and most other terminals).
void ascii_frame_print_ansi(const AsciiFrame *f, FILE *out);

#endif
