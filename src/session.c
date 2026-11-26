// session.c - preview engine. See session.h.

#include "session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

struct Session {
    VideoReader *video;
    VideoInfo info;
    char path[1024];
    VideoFrame frame;            // pixels owned by the reader
    bool has_frame;

    GlyphAtlas *atlas;
    char font_spec[1024];
    int font_size;

    AsciiSettings settings;
    RenderStyle style;
    bool have_look;
    AsciiFrame ascii;
    uint8_t *rgb;
    int rgb_w, rgb_h;

    bool need_convert;
    bool need_render;
};

static bool settings_equal(const AsciiSettings *a, const AsciiSettings *b)
{
    return a->cols == b->cols && a->rows == b->rows &&
           strcmp(a->charset, b->charset) == 0 &&
           a->brightness == b->brightness && a->contrast == b->contrast &&
           a->gamma == b->gamma && a->invert == b->invert && a->color == b->color &&
           a->dither == b->dither && a->edges == b->edges &&
           a->edge_glyphs == b->edge_glyphs && a->sharpen == b->sharpen &&
           a->posterize == b->posterize;
}

Session *session_create(void)
{
    Session *s = calloc(1, sizeof(*s));
    if (s == NULL) return NULL;
    ascii_frame_init(&s->ascii);
    s->settings = ascii_default_settings();
    video_set_quiet(true);
    return s;
}

void session_destroy(Session *s)
{
    if (s == NULL) return;
    session_close(s);
    render_atlas_destroy(s->atlas);
    ascii_frame_free(&s->ascii);
    free(s->rgb);
    free(s);
}

void session_close(Session *s)
{
    video_close(s->video);
    s->video = NULL;
    s->has_frame = false;
    s->path[0] = '\0';
    memset(&s->info, 0, sizeof(s->info));
}

static int decode_next(Session *s)
{
    VideoFrame vf;
    int ret = video_next_frame(s->video, &vf);
    if (ret == 1) {
        s->frame = vf;
        s->has_frame = true;
        s->need_convert = true;
    }
    return ret;
}

static bool adopt(Session *s, VideoReader *v, const char *path, char *err, size_t err_size)
{
    session_close(s);
    s->video = v;
    s->info = *video_info(v);
    snprintf(s->path, sizeof(s->path), "%s", path);
    video_set_color(v, s->settings.color);
    if (decode_next(s) != 1) {
        if (err) snprintf(err, err_size, "The file contains no readable frames");
        session_close(s);
        return false;
    }
    return true;
}

bool session_open(Session *s, const char *path, char *err, size_t err_size)
{
    VideoReader *v = video_open(path, err, err_size);
    return v != NULL && adopt(s, v, path, err, err_size);
}

bool session_open_camera(Session *s, char *err, size_t err_size)
{
    VideoReader *v = video_open_camera(0, err, err_size);
    return v != NULL && adopt(s, v, "", err, err_size);
}

bool session_has_video(const Session *s)
{
    return s->video != NULL;
}

const VideoInfo *session_info(const Session *s)
{
    return s->video ? &s->info : NULL;
}

const char *session_filename(const Session *s)
{
    return s->info.filename;
}

const char *session_codec(const Session *s)
{
    return s->info.codec;
}

const char *session_path(const Session *s)
{
    return s->path;
}

int session_next(Session *s)
{
    return s->video ? decode_next(s) : -1;
}

bool session_seek(Session *s, double seconds)
{
    if (s->video == NULL || s->info.is_live) return false;
    double last = s->info.duration - 0.5 / s->info.fps;
    if (seconds > last) seconds = last;
    if (seconds < 0.0) seconds = 0.0;
    if (!video_seek(s->video, seconds)) return false;
    return decode_next(s) == 1;
}

bool session_has_frame(const Session *s)
{
    return s->has_frame;
}

double session_time(const Session *s)
{
    return s->has_frame ? s->frame.time : 0.0;
}

int64_t session_frame_index(const Session *s)
{
    return s->has_frame ? s->frame.index : 0;
}

bool session_set_font(Session *s, const char *spec, int size, char *err, size_t err_size)
{
    if (s->atlas && s->font_size == size && strcmp(s->font_spec, spec) == 0) return true;
    GlyphAtlas *a = render_atlas_create(spec, size, err, err_size);
    if (a == NULL) return false;
    render_atlas_destroy(s->atlas);
    s->atlas = a;
    snprintf(s->font_spec, sizeof(s->font_spec), "%s", spec);
    s->font_size = size;
    s->need_render = true;
    return true;
}

int session_cell_width(const Session *s)
{
    return s->atlas ? render_cell_width(s->atlas) : 0;
}

int session_cell_height(const Session *s)
{
    return s->atlas ? render_cell_height(s->atlas) : 0;
}

int session_rows_for_cols(const Session *s, int cols)
{
    if (!s->has_frame || s->atlas == NULL) return s->settings.rows;
    return ascii_rows_for_aspect(s->frame.width, s->frame.height, cols, render_cell_aspect(s->atlas));
}

void session_set_look(Session *s, const AsciiSettings *settings, const RenderStyle *style)
{
    bool color_on = settings->color && !s->settings.color;
    if (!s->have_look || !settings_equal(settings, &s->settings)) s->need_convert = true;
    if (!s->have_look || memcmp(style, &s->style, sizeof(*style)) != 0) s->need_render = true;
    s->settings = *settings;
    s->style = *style;
    s->have_look = true;

    if (s->video) {
        video_set_color(s->video, settings->color);
        // Color needs RGB pixels: decode the current frame again.
        if (color_on && s->has_frame && s->frame.rgb == NULL && !s->info.is_live) {
            session_seek(s, s->frame.time);
        }
    }
}

bool session_render(Session *s, const uint8_t **rgb, int *width, int *height)
{
    if (!s->has_frame || s->atlas == NULL || !s->have_look) return false;

    if (s->need_convert) {
        AsciiImage img = { s->frame.gray, s->frame.stride, s->frame.rgb, s->frame.rgb_stride,
                           s->frame.width, s->frame.height };
        if (!ascii_convert(&img, &s->settings, &s->ascii)) return false;
        s->need_convert = false;
        s->need_render = true;
    }
    if (!s->need_render) return false;

    int w, h;
    render_output_size(s->atlas, s->ascii.cols, s->ascii.rows, &w, &h);
    if (w > RENDER_MAX_PIXELS || h > RENDER_MAX_PIXELS) return false;
    if (w != s->rgb_w || h != s->rgb_h || s->rgb == NULL) {
        uint8_t *mem = realloc(s->rgb, (size_t)w * (size_t)h * 3);
        if (mem == NULL) return false;
        s->rgb = mem;
        s->rgb_w = w;
        s->rgb_h = h;
    }
    render_frame_rgb(s->atlas, &s->ascii, &s->style, s->rgb, w * 3);
    s->need_render = false;
    *rgb = s->rgb;
    *width = w;
    *height = h;
    return true;
}

char *session_frame_text(const Session *s)
{
    if (s->ascii.glyphs == NULL) return NULL;
    char *buf = NULL;
    size_t len = 0;
    FILE *mem = open_memstream(&buf, &len);
    if (mem == NULL) return NULL;
    ascii_frame_print(&s->ascii, mem);
    fclose(mem);
    return buf;
}
