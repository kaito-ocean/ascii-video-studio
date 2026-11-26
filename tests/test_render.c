// test_render.c - tests for the CoreText glyph renderer.
// Also writes build/render_test.ppm for a visual check.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "render.h"
#include "video.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

#define FONT_FILE "assets/fonts/JetBrainsMono-Regular.ttf"

static void test_fonts(void)
{
    char err[128] = "";
    GlyphAtlas *a = render_atlas_create(FONT_FILE, 16, err, sizeof(err));
    CHECK(a != NULL);
    if (a) {
        CHECK(render_cell_height(a) >= 16 && render_cell_height(a) <= 24);
        CHECK(render_cell_width(a) >= 8 && render_cell_width(a) <= 11);
        CHECK(render_cell_aspect(a) > 0.3f && render_cell_aspect(a) < 0.8f);
        render_atlas_destroy(a);
    }

    a = render_atlas_create(RENDER_SYSTEM_MONO, 14, err, sizeof(err));
    CHECK(a != NULL);
    render_atlas_destroy(a);

    a = render_atlas_create("Menlo-Regular", 14, err, sizeof(err));
    CHECK(a != NULL);
    render_atlas_destroy(a);

    CHECK(render_atlas_create("No-Such-Font-XYZ", 14, err, sizeof(err)) == NULL);
    CHECK(strlen(err) > 0);
    CHECK(render_atlas_create("/nope/missing.ttf", 14, err, sizeof(err)) == NULL);
    CHECK(render_atlas_create("/etc/hosts", 14, err, sizeof(err)) == NULL);
    render_atlas_destroy(NULL);   // must be safe
}

static void test_render_pixels(void)
{
    GlyphAtlas *a = render_atlas_create(FONT_FILE, 20, NULL, 0);
    CHECK(a != NULL);
    if (a == NULL) return;
    int cw = render_cell_width(a), ch = render_cell_height(a);

    AsciiFrame f;
    ascii_frame_init(&f);
    CHECK(ascii_frame_resize(&f, 4, 1));
    f.glyphs[0] = 0x2588;   // full block (generated)
    f.glyphs[1] = ' ';
    f.glyphs[2] = 0x10FFFF; // unknown -> '?' fallback
    f.glyphs[3] = 0x28FF;   // braille: from a fallback font if JetBrains Mono lacks it
    f.has_color = false;

    int w, h;
    render_output_size(a, f.cols, f.rows, &w, &h);
    CHECK(w == 4 * cw && h == ch);
    uint8_t *rgb = malloc((size_t)w * (size_t)h * 3);
    RenderStyle style = { { 0, 255, 0 }, { 10, 20, 30 }, false };
    render_frame_rgb(a, &f, &style, rgb, w * 3);

    int mid = (h / 2) * w * 3;
    uint8_t *block = rgb + mid + (cw / 2) * 3;
    uint8_t *space = rgb + mid + (cw + cw / 2) * 3;
    CHECK(block[0] == 0 && block[1] == 255 && block[2] == 0);
    CHECK(space[0] == 10 && space[1] == 20 && space[2] == 30);

    // The '?' and braille cells must contain some text pixels.
    int q = 0, br = 0;
    for (int y = 0; y < h; y++)
        for (int x = 0; x < cw; x++) {
            q += rgb[(y * w + 2 * cw + x) * 3 + 1] > 100;
            br += rgb[(y * w + 3 * cw + x) * 3 + 1] > 100;
        }
    CHECK(q > 3);
    CHECK(br > 3);

    f.has_color = true;
    memset(f.colors, 0, 12);
    f.colors[0] = 200;
    style.use_cell_colors = true;
    render_frame_rgb(a, &f, &style, rgb, w * 3);
    CHECK(block[0] == 200 && block[1] == 0);

    uint8_t *cov = malloc((size_t)w * (size_t)h);
    render_frame_coverage(a, &f, cov, w);
    CHECK(cov[(h / 2) * w + cw / 2] == 255);
    CHECK(cov[(h / 2) * w + cw + cw / 2] == 0);

    free(cov);
    free(rgb);
    ascii_frame_free(&f);
    render_atlas_destroy(a);
}

// Renders a video frame to build/render_test.ppm (open with Preview).
static void write_sample(void)
{
    VideoReader *v = video_open("samples/mandelbrot.mov", NULL, 0);
    if (v == NULL) return;
    video_set_color(v, true);
    video_seek(v, 3.0);
    VideoFrame vf;
    GlyphAtlas *a = render_atlas_create(FONT_FILE, 14, NULL, 0);
    if (a == NULL || video_next_frame(v, &vf) != 1) {
        render_atlas_destroy(a);
        video_close(v);
        return;
    }
    AsciiSettings s = ascii_default_settings();
    s.cols = 120;
    s.rows = ascii_rows_for_aspect(vf.width, vf.height, s.cols, render_cell_aspect(a));
    s.invert = true;
    s.color = true;
    AsciiImage img = { vf.gray, vf.stride, vf.rgb, vf.rgb_stride, vf.width, vf.height };
    AsciiFrame f;
    ascii_frame_init(&f);
    ascii_convert(&img, &s, &f);

    int w, h;
    render_output_size(a, s.cols, s.rows, &w, &h);
    uint8_t *rgb = malloc((size_t)w * (size_t)h * 3);
    RenderStyle style = { { 230, 230, 230 }, { 12, 12, 16 }, true };
    render_frame_rgb(a, &f, &style, rgb, w * 3);
    FILE *out = fopen("build/render_test.ppm", "wb");
    if (out) {
        fprintf(out, "P6\n%d %d\n255\n", w, h);
        fwrite(rgb, 1, (size_t)w * (size_t)h * 3, out);
        fclose(out);
    }
    free(rgb);
    ascii_frame_free(&f);
    render_atlas_destroy(a);
    video_close(v);
}

int main(void)
{
    video_set_quiet(true);
    test_fonts();
    test_render_pixels();
    write_sample();

    if (failures == 0) {
        printf("All render tests passed.\n");
        return 0;
    }
    printf("%d check(s) failed.\n", failures);
    return 1;
}
