// export.h - writes the ASCII animation to MP4, GIF, TXT frames or a
// terminal-playable script. Runs on a background thread so the UI stays
// responsive; progress is shared through atomic variables.

#ifndef EXPORT_H
#define EXPORT_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#ifndef __swift__
#include <stdatomic.h>
#endif

#include "ascii.h"
#include "render.h"

typedef enum {
    EXPORT_MP4,
    EXPORT_GIF,
    EXPORT_TXT_FRAMES,      // one .txt file per frame, in a new folder
    EXPORT_TERMINAL,        // shell script that plays the animation in a terminal
} ExportFormat;

typedef enum {
    ENCODER_VIDEOTOOLBOX,   // Apple hardware H.264 encoder: fast
    ENCODER_X264,           // libx264: best quality per megabyte, slower
} ExportEncoder;

typedef struct {
    ExportFormat format;
    char input_path[1024];
    char output_path[1024];     // a file, or a folder for EXPORT_TXT_FRAMES

    AsciiSettings ascii;        // cols/rows must already be final
    RenderStyle style;
    char font_path[1024];       // font spec, see render_atlas_create
    int font_size;

    // MP4
    ExportEncoder encoder;
    float quality;              // 0..1 (1 = best)
    bool audio;                 // keep the original audio if possible
    int target_height;          // 0 = font-based size, else scale to this height

    // GIF
    int gif_max_fps;            // 0 = original frame rate
    int gif_max_width;          // 0 = no limit
} ExportOptions;

typedef enum {
    EXPORT_RESULT_OK,
    EXPORT_RESULT_ERROR,
    EXPORT_RESULT_CANCELLED,
} ExportResult;

// Defaults for every field; then set paths with export_options_set_paths.
void export_options_init(ExportOptions *o);
void export_options_set_paths(ExportOptions *o, const char *input, const char *output,
                              const char *font);

// Background export job (opaque; use the functions below).
typedef struct ExportJob ExportJob;

ExportJob *export_job_create(void);
void export_job_destroy(ExportJob *job);         // cancels and waits if still running

// Starts the export on a background thread with a copy of opts.
bool export_job_start(ExportJob *job, const ExportOptions *opts);
void export_job_cancel(ExportJob *job);
bool export_job_running(ExportJob *job);         // false once finished (joins the thread)
int64_t export_job_frames_done(const ExportJob *job);
int64_t export_job_frames_total(const ExportJob *job);
ExportResult export_job_result(const ExportJob *job);   // valid when not running
const char *export_job_message(const ExportJob *job);

// Estimated output size (pixels) for MP4 exports, rounded to even numbers.
void export_mp4_size(int render_w, int render_h, int target_height, int *out_w, int *out_h);

#ifndef __swift__
// Synchronous export for C callers (tests). Progress is shared through atomics.
typedef struct {
    atomic_llong frames_done;
    atomic_llong frames_total;
    atomic_bool cancel;
    atomic_bool finished;
} ExportProgress;

ExportResult export_run(const ExportOptions *opts, ExportProgress *progress,
                        char *message, size_t message_size);
#endif

#endif
