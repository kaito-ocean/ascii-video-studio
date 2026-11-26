// test_ascii.c - unit tests for the ASCII engine using small synthetic images.

#include <stdio.h>
#include <string.h>

#include "ascii.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

static AsciiImage gray_image(const uint8_t *px, int w, int h, int stride)
{
    AsciiImage img = { px, stride, NULL, 0, w, h };
    return img;
}

static bool all_glyphs_are(const AsciiFrame *f, int cp)
{
    for (int i = 0; i < f->cols * f->rows; i++) {
        if (f->glyphs[i] != cp) return false;
    }
    return true;
}

static int level_of(const AsciiSettings *s, int cp)
{
    for (int i = 0; i < s->glyph_count; i++) {
        if (s->glyphs[i] == cp) return i;
    }
    return -1;
}

static void test_solid_colors(void)
{
    uint8_t black[16 * 16], white[16 * 16];
    memset(black, 0, sizeof(black));
    memset(white, 255, sizeof(white));
    AsciiImage bimg = gray_image(black, 16, 16, 16);
    AsciiImage wimg = gray_image(white, 16, 16, 16);

    AsciiSettings s = ascii_default_settings();
    s.cols = 8;
    s.rows = 4;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&bimg, &s, &f));
    CHECK(all_glyphs_are(&f, '@'));   // darkest -> first char
    CHECK(ascii_convert(&wimg, &s, &f));
    CHECK(all_glyphs_are(&f, ' '));   // lightest -> last char

    s.invert = true;
    CHECK(ascii_convert(&bimg, &s, &f));
    CHECK(all_glyphs_are(&f, ' '));

    s.invert = false;
    s.brightness = 1.0f;
    CHECK(ascii_convert(&bimg, &s, &f));
    CHECK(all_glyphs_are(&f, ' '));

    ascii_frame_free(&f);
}

static void test_gradient_hits_every_char(void)
{
    // 256x4 horizontal gradient: pixel x has value x
    uint8_t px[256 * 4];
    for (int y = 0; y < 4; y++)
        for (int x = 0; x < 256; x++)
            px[y * 256 + x] = (uint8_t)x;
    AsciiImage img = gray_image(px, 256, 4, 256);

    AsciiSettings s = ascii_default_settings();
    s.cols = s.glyph_count;
    s.rows = 1;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    for (int c = 0; c < s.cols; c++) {
        CHECK(f.glyphs[c] == s.glyphs[c]);
    }
    ascii_frame_free(&f);
}

static void test_stride_padding_is_ignored(void)
{
    // 4x4 black image stored with 8-byte rows; padding is white
    uint8_t px[8 * 4];
    memset(px, 255, sizeof(px));
    for (int y = 0; y < 4; y++)
        memset(px + y * 8, 0, 4);
    AsciiImage img = gray_image(px, 4, 4, 8);

    AsciiSettings s = ascii_default_settings();
    s.cols = 4;
    s.rows = 4;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    CHECK(all_glyphs_are(&f, '@'));
    ascii_frame_free(&f);
}

static void test_gamma_brightens_midtones(void)
{
    uint8_t px[4 * 4];
    memset(px, 128, sizeof(px));
    AsciiImage img = gray_image(px, 4, 4, 4);

    AsciiSettings s = ascii_default_settings();
    s.cols = 1;
    s.rows = 1;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    int normal = level_of(&s, f.glyphs[0]);
    s.gamma = 2.0f;
    CHECK(ascii_convert(&img, &s, &f));
    CHECK(level_of(&s, f.glyphs[0]) > normal);
    ascii_frame_free(&f);
}

static void test_grid_larger_than_image(void)
{
    uint8_t px[2 * 2] = { 0, 255, 255, 0 };
    AsciiImage img = gray_image(px, 2, 2, 2);

    AsciiSettings s = ascii_default_settings();
    s.cols = 8;
    s.rows = 8;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    CHECK(f.glyphs[0] == '@');
    CHECK(f.glyphs[7] == ' ');
    CHECK(f.glyphs[63] == '@');
    ascii_frame_free(&f);
}

static void test_settings_and_sizes(void)
{
    AsciiSettings s = ascii_default_settings();
    CHECK(ascii_set_charset(&s, "01"));
    CHECK(s.glyph_count == 2 && s.glyphs[0] == '0' && s.glyphs[1] == '1');
    CHECK(!ascii_set_charset(&s, ""));
    CHECK(!ascii_set_charset(&s, "ab\tc"));          // control character
    CHECK(!ascii_set_charset(&s, "\xE2\x96"));       // truncated UTF-8
    CHECK(strcmp(s.charset, "01") == 0);              // unchanged after rejection

    // UTF-8 block characters
    CHECK(ascii_set_charset(&s, "\xE2\x96\x88\xE2\x96\x93\xE2\x96\x92\xE2\x96\x91 "));
    CHECK(s.glyph_count == 5);
    CHECK(s.glyphs[0] == 0x2588 && s.glyphs[3] == 0x2591 && s.glyphs[4] == ' ');

    for (int i = 0; i < ascii_preset_count; i++) {
        CHECK(ascii_set_charset(&s, ascii_presets[i].charset));
    }

    char buf[4];
    int cp = 0;
    CHECK(ascii_utf8_encode(0x2593, buf) == 3);
    CHECK(ascii_utf8_decode(buf, &cp) == 3 && cp == 0x2593);

    CHECK(ascii_rows_for_aspect(1920, 1080, 100, 0.5f) == 28);
    CHECK(ascii_rows_for_aspect(1000, 1000, 80, 0.5f) == 40);

    AsciiFrame f;
    ascii_frame_init(&f);
    CHECK(ascii_frame_resize(&f, 10, 5));
    int *first = f.glyphs;
    CHECK(ascii_frame_resize(&f, 10, 5));
    CHECK(f.glyphs == first);                         // same size reuses buffers
    CHECK(!ascii_frame_resize(&f, 0, 5));
    CHECK(!ascii_frame_resize(&f, ASCII_MAX_GRID + 1, 5));
    ascii_frame_free(&f);
    CHECK(f.glyphs == NULL);
}

static void test_rgba_to_gray(void)
{
    uint8_t rgba[4 * 4] = {
        255, 255, 255, 255,   // white
        0,   0,   0,   255,   // black
        0,   255, 0,   255,   // green (brightest primary)
        255, 255, 255, 0,     // transparent white
    };
    uint8_t gray[4];
    ascii_rgba_to_gray(rgba, 4, 1, gray);
    CHECK(gray[0] == 255);
    CHECK(gray[1] == 0);
    CHECK(gray[2] > 140 && gray[2] < 155);
    CHECK(gray[3] == 0);
}

static void test_color_mode(void)
{
    // 2x1 image: left half red, right half blue
    uint8_t gray[2] = { 76, 29 };
    uint8_t rgb[6] = { 255, 0, 0, 0, 0, 255 };
    AsciiImage img = { gray, 2, rgb, 6, 2, 1 };

    AsciiSettings s = ascii_default_settings();
    s.cols = 2;
    s.rows = 1;
    s.color = true;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    CHECK(f.has_color);
    CHECK(f.colors[0] == 255 && f.colors[1] == 0 && f.colors[2] == 0);
    CHECK(f.colors[3] == 0 && f.colors[4] == 0 && f.colors[5] == 255);

    img.rgb = NULL;                       // color requested but not supplied
    CHECK(ascii_convert(&img, &s, &f));
    CHECK(!f.has_color);
    ascii_frame_free(&f);
}

static void test_dithering_keeps_average(void)
{
    // Mid-gray with a 2-character set can only be shown by mixing both.
    uint8_t px[40 * 40];
    memset(px, 128, sizeof(px));
    AsciiImage img = gray_image(px, 40, 40, 40);

    AsciiSettings s = ascii_default_settings();
    ascii_set_charset(&s, "# ");
    s.cols = 40;
    s.rows = 40;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    CHECK(all_glyphs_are(&f, ' ') || all_glyphs_are(&f, '#'));   // no dithering: one char

    s.dither = true;
    CHECK(ascii_convert(&img, &s, &f));
    int light = 0;
    for (int i = 0; i < 40 * 40; i++) light += (f.glyphs[i] == ' ');
    CHECK(light > 700 && light < 900);    // about half of 1600
    ascii_frame_free(&f);
}

static void test_edges(void)
{
    // Left half black, right half white: one vertical edge in the middle.
    uint8_t px[32 * 32];
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++)
            px[y * 32 + x] = x < 16 ? 0 : 255;
    AsciiImage img = gray_image(px, 32, 32, 32);

    AsciiSettings s = ascii_default_settings();
    s.cols = 8;
    s.rows = 8;
    s.edges = 1.0f;
    s.edge_glyphs = true;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    CHECK(f.glyphs[3 * 8 + 3] == '|');    // cells next to the edge
    CHECK(f.glyphs[3 * 8 + 4] == '|');
    CHECK(f.glyphs[3 * 8 + 0] == ' ');    // flat areas become blank
    CHECK(f.glyphs[3 * 8 + 7] == ' ');

    // Horizontal edge -> '-'
    for (int y = 0; y < 32; y++)
        for (int x = 0; x < 32; x++)
            px[y * 32 + x] = y < 16 ? 0 : 255;
    CHECK(ascii_convert(&img, &s, &f));
    CHECK(f.glyphs[3 * 8 + 2] == '-');
    ascii_frame_free(&f);
}

static void test_posterize(void)
{
    uint8_t px[256];
    for (int x = 0; x < 256; x++) px[x] = (uint8_t)x;
    AsciiImage img = gray_image(px, 256, 1, 256);

    AsciiSettings s = ascii_default_settings();
    s.cols = 64;
    s.rows = 1;
    s.posterize = 2;
    AsciiFrame f;
    ascii_frame_init(&f);

    CHECK(ascii_convert(&img, &s, &f));
    for (int i = 0; i < 64; i++) {
        CHECK(f.glyphs[i] == '@' || f.glyphs[i] == ' ');
    }
    ascii_frame_free(&f);
}

int main(void)
{
    test_solid_colors();
    test_gradient_hits_every_char();
    test_stride_padding_is_ignored();
    test_gamma_brightens_midtones();
    test_grid_larger_than_image();
    test_settings_and_sizes();
    test_rgba_to_gray();
    test_color_mode();
    test_dithering_keeps_average();
    test_edges();
    test_posterize();

    if (failures == 0) {
        printf("All ASCII engine tests passed.\n");
        return 0;
    }
    printf("%d check(s) failed.\n", failures);
    return 1;
}
