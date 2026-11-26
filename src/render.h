// render.h - draws AsciiFrames into pixel buffers using a monospace font.
//
// Every character is rasterized once (with CoreText) into a cell-sized
// coverage mask. Rendering a frame is then just blending masks into a buffer.
// CPU only and thread-safe per atlas, so preview and export share this code.

#ifndef RENDER_H
#define RENDER_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ascii.h"

#define RENDER_MIN_FONT 6
#define RENDER_MAX_FONT 64
#define RENDER_MAX_PIXELS 8192      // max output width/height
#define RENDER_SYSTEM_MONO "system-mono"

typedef struct GlyphAtlas GlyphAtlas;   // opaque

typedef struct {
    uint8_t fg[3];              // text color
    uint8_t bg[3];              // background color
    bool use_cell_colors;       // color ASCII: text takes each cell's color
} RenderStyle;

// font: a .ttf/.otf/.ttc file path (contains '/' or has that extension), a PostScript font name
// (e.g. "Menlo-Regular"), or RENDER_SYSTEM_MONO. size is in pixels (em size).
// Returns NULL and fills err on failure.
GlyphAtlas *render_atlas_create(const char *font, int size, char *err, size_t err_size);
void render_atlas_destroy(GlyphAtlas *a);

int render_cell_width(const GlyphAtlas *a);
int render_cell_height(const GlyphAtlas *a);
float render_cell_aspect(const GlyphAtlas *a);     // width / height

// Output size in pixels for a grid of cols x rows.
void render_output_size(const GlyphAtlas *a, int cols, int rows, int *width, int *height);

// Draws frame into an RGB24 buffer of render_output_size (stride = bytes per row).
void render_frame_rgb(const GlyphAtlas *a, const AsciiFrame *frame, const RenderStyle *style,
                      uint8_t *dst, int stride);

// Draws only text coverage (0 = background, 255 = text) into an 8-bit buffer.
void render_frame_coverage(const GlyphAtlas *a, const AsciiFrame *frame,
                           uint8_t *dst, int stride);

#endif
