// make_icon.c - draws the 1024x1024 app icon with the app's own ASCII renderer:
// a "play" triangle made of colored characters on a rounded dark tile.
// Usage: make_icon <out.png> <font.ttf>

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <CoreGraphics/CoreGraphics.h>
#include <ImageIO/ImageIO.h>
#include "ascii.h"
#include "render.h"

#define SIZE 1024
#define TILE 824          // Apple's icon grid: 824 px rounded square in a 1024 canvas
#define RADIUS 186.0f
#define SRC 512           // resolution of the source picture

static float clamp01(float v)
{
    return v < 0.0f ? 0.0f : (v > 1.0f ? 1.0f : v);
}

// Signed distance to a rounded square centred in the canvas (negative inside).
static float tile_distance(float x, float y)
{
    float half = TILE / 2.0f - RADIUS;
    float dx = fabsf(x - SIZE / 2.0f) - half;
    float dy = fabsf(y - SIZE / 2.0f) - half;
    float ox = fmaxf(dx, 0.0f), oy = fmaxf(dy, 0.0f);
    return sqrtf(ox * ox + oy * oy) + fminf(fmaxf(dx, dy), 0.0f) - RADIUS;
}

// Signed distance to the play triangle in source coordinates (negative inside).
static float triangle_distance(float x, float y)
{
    const float ax = 180, ay = 112, bx = 180, by = 400, cx = 408, cy = 256;
    float d1 = ((bx - ax) * (y - ay) - (by - ay) * (x - ax)) / hypotf(bx - ax, by - ay);
    float d2 = ((cx - bx) * (y - by) - (cy - by) * (x - bx)) / hypotf(cx - bx, cy - by);
    float d3 = ((ax - cx) * (y - cy) - (ay - cy) * (x - cx)) / hypotf(ax - cx, ay - cy);
    // Each d is negative on the inner side of its edge (vertices are clockwise
    // on screen), so the largest of the three is the distance to the shape.
    return fmaxf(fmaxf(d1, d2), d3);
}

// Writes straight (non-premultiplied) RGBA pixels as a PNG with ImageIO.
static bool write_png(const char *path, uint8_t *rgba, int w, int h)
{
    CGColorSpaceRef cs = CGColorSpaceCreateWithName(kCGColorSpaceSRGB);
    CGDataProviderRef dp = CGDataProviderCreateWithData(NULL, rgba, (size_t)w * h * 4, NULL);
    CGImageRef img = CGImageCreate((size_t)w, (size_t)h, 8, 32, (size_t)w * 4, cs,
                                   kCGBitmapByteOrderDefault | kCGImageAlphaLast, dp, NULL,
                                   false, kCGRenderingIntentDefault);
    CFURLRef url = CFURLCreateFromFileSystemRepresentation(NULL, (const UInt8 *)path,
                                                           (CFIndex)strlen(path), false);
    CGImageDestinationRef dst = CGImageDestinationCreateWithURL(url, CFSTR("public.png"), 1, NULL);
    bool ok = false;
    if (dst && img) {
        CGImageDestinationAddImage(dst, img, NULL);
        ok = CGImageDestinationFinalize(dst);
    }
    if (dst) CFRelease(dst);
    CFRelease(url);
    CGImageRelease(img);
    CGDataProviderRelease(dp);
    CGColorSpaceRelease(cs);
    return ok;
}

int main(int argc, char **argv)
{
    if (argc != 3) {
        fprintf(stderr, "Usage: %s <out.png> <font.ttf>\n", argv[0]);
        return 1;
    }
    // 1. Source picture: bright triangle with a soft glow, colored by a gradient.
    uint8_t *gray = malloc(SRC * SRC);
    uint8_t *rgb = malloc(SRC * SRC * 3);
    for (int y = 0; y < SRC; y++) {
        for (int x = 0; x < SRC; x++) {
            float d = triangle_distance((float)x, (float)y);
            float inside = clamp01(0.5f - d / 6.0f);
            float glow = clamp01(1.0f - d / 70.0f) * 0.35f;
            float v = fmaxf(inside * (0.75f + 0.25f * (float)x / SRC), glow);
            gray[y * SRC + x] = (uint8_t)(v * 255.0f);
            float t = ((float)x + (float)y) / (2.0f * SRC);          // diagonal gradient
            rgb[(y * SRC + x) * 3 + 0] = (uint8_t)(70 + t * 40);
            rgb[(y * SRC + x) * 3 + 1] = (uint8_t)(240 - t * 60);
            rgb[(y * SRC + x) * 3 + 2] = (uint8_t)(150 + t * 105);
        }
    }

    // 2. Convert and render with the app's engine.
    char err[256];
    GlyphAtlas *atlas = render_atlas_create(argv[2], 46, err, sizeof(err));
    if (atlas == NULL) {
        fprintf(stderr, "Font: %s\n", err);
        return 1;
    }
    AsciiSettings s = ascii_default_settings();
    ascii_set_charset(&s, "@#%*+=-:. ");
    s.invert = true;
    s.color = true;
    s.cols = 740 / render_cell_width(atlas);
    s.rows = 740 / render_cell_height(atlas);
    AsciiImage img = { gray, SRC, rgb, SRC * 3, SRC, SRC };
    AsciiFrame frame;
    ascii_frame_init(&frame);
    ascii_convert(&img, &s, &frame);

    int rw, rh;
    render_output_size(atlas, s.cols, s.rows, &rw, &rh);
    uint8_t *art = malloc((size_t)rw * rh * 3);
    const uint8_t bg[3] = { 16, 18, 24 };
    RenderStyle style = { { 255, 255, 255 }, { bg[0], bg[1], bg[2] }, true };
    render_frame_rgb(atlas, &frame, &style, art, rw * 3);

    // 3. Compose: transparent canvas, rounded tile with a subtle vertical gradient,
    //    ASCII art centred on it, thin light border.
    uint8_t *out = calloc(SIZE * SIZE, 4);
    int ox = (SIZE - rw) / 2, oy = (SIZE - rh) / 2;
    for (int y = 0; y < SIZE; y++) {
        for (int x = 0; x < SIZE; x++) {
            float d = tile_distance(x + 0.5f, y + 0.5f);
            float alpha = clamp01(0.5f - d);               // anti-aliased tile edge
            if (alpha <= 0.0f) continue;
            float shade = 1.0f - 0.25f * (float)y / SIZE;
            float r = bg[0] * shade + 6, g = bg[1] * shade + 6, b = bg[2] * shade + 10;
            int ax = x - ox, ay = y - oy;
            if (ax >= 0 && ay >= 0 && ax < rw && ay < rh) {
                const uint8_t *p = art + ((size_t)ay * rw + ax) * 3;
                if (p[0] != bg[0] || p[1] != bg[1] || p[2] != bg[2]) {
                    r = p[0];
                    g = p[1];
                    b = p[2];
                }
            }
            float border = clamp01(1.0f - fabsf(d + 2.0f) / 1.5f) * 0.18f;
            r += (255 - r) * border;
            g += (255 - g) * border;
            b += (255 - b) * border;
            uint8_t *o = out + ((size_t)y * SIZE + x) * 4;
            o[0] = (uint8_t)r;
            o[1] = (uint8_t)g;
            o[2] = (uint8_t)b;
            o[3] = (uint8_t)(alpha * 255.0f);
        }
    }
    bool ok = write_png(argv[1], out, SIZE, SIZE);

    free(out);
    free(art);
    free(gray);
    free(rgb);
    ascii_frame_free(&frame);
    render_atlas_destroy(atlas);
    if (!ok) {
        fprintf(stderr, "Cannot write %s\n", argv[1]);
        return 1;
    }
    printf("Icon written to %s\n", argv[1]);
    return 0;
}
