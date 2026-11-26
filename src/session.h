// session.h - the preview engine used by the Swift app: one open source
// (file or camera), its current frame, the glyph atlas and the rendered image.
// Not thread-safe: call every function from the same thread (or serial queue).

#ifndef SESSION_H
#define SESSION_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ascii.h"
#include "render.h"
#include "video.h"

typedef struct Session Session;   // opaque

Session *session_create(void);
void session_destroy(Session *s);

// Opening replaces the current source and decodes its first frame.
bool session_open(Session *s, const char *path, char *err, size_t err_size);
bool session_open_camera(Session *s, char *err, size_t err_size);
void session_close(Session *s);

bool session_has_video(const Session *s);
const VideoInfo *session_info(const Session *s);      // NULL without a video
const char *session_filename(const Session *s);
const char *session_codec(const Session *s);
const char *session_path(const Session *s);

// Playback. next: 1 = new frame, 0 = end, -1 = error. seek decodes the frame
// shown at `seconds`.
int session_next(Session *s);
bool session_seek(Session *s, double seconds);
bool session_has_frame(const Session *s);
double session_time(const Session *s);
int64_t session_frame_index(const Session *s);

// Look. The font is reloaded only when spec or size change.
bool session_set_font(Session *s, const char *spec, int size, char *err, size_t err_size);
int session_cell_width(const Session *s);
int session_cell_height(const Session *s);

// Rows that keep the current frame's proportions for `cols` columns.
int session_rows_for_cols(const Session *s, int cols);

void session_set_look(Session *s, const AsciiSettings *settings, const RenderStyle *style);

// Converts and renders if anything changed since the last call. Returns true
// when a new image is available in *rgb (RGB24, stride = width * 3); the
// buffer stays valid until the next session call.
bool session_render(Session *s, const uint8_t **rgb, int *width, int *height);

// Character data of the last rendered frame (for "copy as text").
// Returns a malloc'd UTF-8 string the caller must free, or NULL.
char *session_frame_text(const Session *s);

#endif
