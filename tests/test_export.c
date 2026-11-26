// test_export.c - exports samples in every format and checks the results by
// decoding them again. Needs `make samples`. Output goes to build/export_test/.

#include <dirent.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>

#include "export.h"
#include "video.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

#define OUT_DIR "build/export_test"

static ExportOptions base_options(const char *input, const char *output, ExportFormat fmt)
{
    ExportOptions o;
    export_options_init(&o);
    o.format = fmt;
    export_options_set_paths(&o, input, output, "assets/fonts/JetBrainsMono-Regular.ttf");
    o.ascii.cols = 80;
    o.ascii.rows = 30;
    o.ascii.invert = true;
    o.style = (RenderStyle){ { 220, 255, 220 }, { 10, 10, 14 }, false };
    o.font_size = 12;
    o.encoder = ENCODER_VIDEOTOOLBOX;
    o.quality = 0.7f;
    o.audio = true;
    return o;
}

static bool file_exists(const char *path)
{
    struct stat st;
    return stat(path, &st) == 0;
}

static void check_video(const char *path, double fps, double duration, int64_t frames,
                        bool audio, int width, int height)
{
    char err[256] = "";
    VideoReader *v = video_open(path, err, sizeof(err));
    CHECK(v != NULL);
    if (v == NULL) {
        fprintf(stderr, "  %s: %s\n", path, err);
        return;
    }
    const VideoInfo *i = video_info(v);
    if (fps > 0) CHECK(fabs(i->fps - fps) < 0.01);
    CHECK(fabs(i->duration - duration) < 0.1);
    if (audio) CHECK(i->has_audio);
    if (width > 0) CHECK(i->width == width && i->height == height);

    int64_t count = 0;
    VideoFrame f;
    while (video_next_frame(v, &f) == 1) count++;
    if (frames > 0) CHECK(count == frames);
    if (frames > 0 && count != frames) fprintf(stderr, "  %s: %lld frames\n", path, (long long)count);
    video_close(v);
}

static int cell_w = 0, cell_h = 0;   // glyph cell size at the test font size

static void test_mp4(void)
{
    char msg[512];
    ExportProgress p;
    memset(&p, 0, sizeof(p));

    // VideoToolbox, audio copied (AAC source)
    ExportOptions o = base_options("samples/test_5s.mp4", OUT_DIR "/vt.mp4", EXPORT_MP4);
    CHECK(export_run(&o, &p, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    printf("  vt.mp4: %s\n", msg);
    CHECK(atomic_load(&p.frames_done) == 125);
    check_video(o.output_path, 25.0, 5.0, 125, true, 80 * cell_w, 30 * cell_h);

    // x264, scaled to 720p, color mode
    o = base_options("samples/test_5s.mp4", OUT_DIR "/x264_720.mp4", EXPORT_MP4);
    o.encoder = ENCODER_X264;
    o.target_height = 720;
    o.ascii.color = true;
    o.style.use_cell_colors = true;
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    printf("  x264_720.mp4: %s\n", msg);
    int w720 = ((int)lround(80.0 * cell_w * 720 / (30.0 * cell_h)) / 2) * 2;
    check_video(o.output_path, 25.0, 5.0, 125, true, w720, 720);

    // NTSC frame rate + PCM audio that must be re-encoded to AAC
    o = base_options("samples/test_pcm.mkv", OUT_DIR "/ntsc_pcm.mp4", EXPORT_MP4);
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    printf("  ntsc_pcm.mp4: %s\n", msg);
    CHECK(strstr(msg, "AAC") != NULL);
    check_video(o.output_path, 29.97, 3.0, 89, true, 0, 0);   // source has 89 frames

    // No audio requested
    o = base_options("samples/mandelbrot.mov", OUT_DIR "/silent.mp4", EXPORT_MP4);
    o.audio = false;
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    check_video(o.output_path, 30.0, 6.0, 180, false, 0, 0);
}

static void test_gif(void)
{
    char msg[512];
    ExportOptions o = base_options("samples/test_5s.mp4", OUT_DIR "/mono.gif", EXPORT_GIF);
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    printf("  mono.gif: %s\n", msg);
    check_video(o.output_path, 0, 5.0, 125, false, 80 * cell_w, 30 * cell_h);

    // Color, limited to 10 fps and 320 px wide: duration must stay 5 s
    o = base_options("samples/mandelbrot.mov", OUT_DIR "/color.gif", EXPORT_GIF);
    o.ascii.color = true;
    o.style.use_cell_colors = true;
    o.gif_max_fps = 10;
    o.gif_max_width = 320;
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    printf("  color.gif: %s\n", msg);
    int gif_h = (int)lround(30.0 * cell_h * 320 / (80.0 * cell_w));
    check_video(o.output_path, 0, 6.0, 60, false, 320, gif_h);
}

static void test_text_exports(void)
{
    char msg[512];
    ExportOptions o = base_options("samples/test_5s.mp4", OUT_DIR "/frames", EXPORT_TXT_FRAMES);
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    int files = 0;
    DIR *d = opendir(OUT_DIR "/frames");
    CHECK(d != NULL);
    if (d) {
        struct dirent *e;
        while ((e = readdir(d)) != NULL) files += strstr(e->d_name, ".txt") != NULL;
        closedir(d);
    }
    CHECK(files == 125);

    o = base_options("samples/test_5s.mp4", OUT_DIR "/anim.sh", EXPORT_TERMINAL);
    o.ascii.color = true;
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_OK);
    FILE *f = fopen(o.output_path, "r");
    CHECK(f != NULL);
    if (f) {
        char line[4096];
        int frames = 0;
        double total_delay = 0.0;
        while (fgets(line, sizeof(line), f)) {
            double delay;
            if (sscanf(line, "f %lf <<", &delay) == 1) {
                frames++;
                total_delay += delay;
            }
        }
        fclose(f);
        CHECK(frames == 125);
        CHECK(fabs(total_delay - 5.0) < 0.01);
    }
}

static void test_cancel_and_errors(void)
{
    char msg[512];
    ExportProgress p;
    memset(&p, 0, sizeof(p));
    atomic_store(&p.cancel, true);
    ExportOptions o = base_options("samples/test_5s.mp4", OUT_DIR "/cancelled.mp4", EXPORT_MP4);
    CHECK(export_run(&o, &p, msg, sizeof(msg)) == EXPORT_RESULT_CANCELLED);
    CHECK(!file_exists(o.output_path));          // partial file removed

    o = base_options("samples/garbage.mp4", OUT_DIR "/bad.mp4", EXPORT_MP4);
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_ERROR);
    CHECK(strlen(msg) > 0);

    o = base_options("samples/test_5s.mp4", OUT_DIR "/badfont.mp4", EXPORT_MP4);
    snprintf(o.font_path, sizeof(o.font_path), "nope.ttf");
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_ERROR);

    o = base_options("samples/test_5s.mp4", "/no_such_folder/x.mp4", EXPORT_MP4);
    CHECK(export_run(&o, NULL, msg, sizeof(msg)) == EXPORT_RESULT_ERROR);
}

static void sleep_ms(long ms)
{
    struct timespec ts = { 0, ms * 1000000 };
    nanosleep(&ts, NULL);
}

static void test_background_thread(void)
{
    ExportJob *job = export_job_create();
    CHECK(job != NULL);
    ExportOptions o = base_options("samples/mandelbrot.mov", OUT_DIR "/thread.mp4", EXPORT_MP4);
    CHECK(export_job_start(job, &o));
    int polls = 0;
    while (export_job_running(job)) {
        polls++;
        sleep_ms(10);
    }
    CHECK(export_job_result(job) == EXPORT_RESULT_OK);
    CHECK(polls > 0);                          // start returned before the work was done
    CHECK(export_job_frames_done(job) == 180);

    // Cancel mid-way
    o = base_options("samples/mandelbrot.mov", OUT_DIR "/thread_cancel.mp4", EXPORT_MP4);
    CHECK(export_job_start(job, &o));
    while (export_job_frames_done(job) < 20 && export_job_running(job)) sleep_ms(1);
    export_job_cancel(job);
    while (export_job_running(job)) sleep_ms(1);
    CHECK(export_job_result(job) == EXPORT_RESULT_CANCELLED);
    CHECK(!file_exists(o.output_path));

    // Destroying a running job cancels and waits
    o = base_options("samples/mandelbrot.mov", OUT_DIR "/thread_destroy.mp4", EXPORT_MP4);
    CHECK(export_job_start(job, &o));
    export_job_destroy(job);
    CHECK(!file_exists(o.output_path));
}

int main(void)
{
    video_set_quiet(true);
    mkdir("build", 0755);
    mkdir(OUT_DIR, 0755);

    GlyphAtlas *a = render_atlas_create("assets/fonts/JetBrainsMono-Regular.ttf", 12, NULL, 0);
    if (a == NULL) {
        printf("Cannot load test font.\n");
        return 1;
    }
    cell_w = render_cell_width(a);
    cell_h = render_cell_height(a);
    render_atlas_destroy(a);

    test_mp4();
    test_gif();
    test_text_exports();
    test_cancel_and_errors();
    test_background_thread();

    if (failures == 0) {
        printf("All export tests passed.\n");
        return 0;
    }
    printf("%d check(s) failed.\n", failures);
    return 1;
}
