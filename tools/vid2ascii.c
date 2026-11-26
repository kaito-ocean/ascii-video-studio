// vid2ascii.c - decode a video (or image) with video.c and show it as ASCII
// in the terminal. Either prints single frames or plays the video in real time.

#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "ascii.h"
#include "video.h"

static volatile sig_atomic_t stop_requested = 0;

static void on_sigint(int sig)
{
    (void)sig;
    stop_requested = 1;   // only set a flag: almost nothing else is safe in a signal handler
}

static void usage(const char *prog)
{
    fprintf(stderr,
        "Usage: %s <video-or-image> [options]\n"
        "  -w <cols>     columns (default 80)\n"
        "  -c <charset>  characters, dark to light\n"
        "  -i            invert (use on dark terminal backgrounds)\n"
        "  -s <seconds>  start time (default 0)\n"
        "  -n <frames>   number of frames to print (default 1)\n"
        "  -p            play in real time (Ctrl+C to stop)\n"
        "  -C            color (256-color terminal codes)\n"
        "  -d            dithering\n"
        "  -e <0..1>     edge detection amount (adds / \\ | - on edges)\n"
        "  --camera      use the default camera instead of a file\n",
        prog);
}

static double now_seconds(void)
{
    struct timespec ts;
    timespec_get(&ts, TIME_UTC);   // standard C11 clock
    return (double)ts.tv_sec + (double)ts.tv_nsec / 1e9;
}

static void sleep_seconds(double s)
{
    if (s <= 0.0) return;
    struct timespec ts;
    ts.tv_sec = (time_t)s;
    ts.tv_nsec = (long)((s - (double)ts.tv_sec) * 1e9);
    nanosleep(&ts, NULL);
}

static void print_info(const VideoInfo *info)
{
    int total = (int)info->duration;
    fprintf(stderr, "%s | %dx%d | %s | %.3f fps | %02d:%02d (%.2f s) | ~%lld frames | audio: %s\n",
            info->filename, info->width, info->height, info->codec, info->fps,
            total / 60, total % 60, info->duration, (long long)info->frame_count,
            info->has_audio ? "yes" : "no");
}

static int play(VideoReader *v, AsciiSettings *s, AsciiFrame *frame)
{
    const VideoInfo *info = video_info(v);
    VideoFrame vf;
    double clock_start = 0.0;
    double video_start = 0.0;
    int shown = 0;
    int dropped = 0;
    int ret;

    signal(SIGINT, on_sigint);
    printf("\x1b[?25l\x1b[2J");   // hide cursor, clear screen

    while (!stop_requested && (ret = video_next_frame(v, &vf)) == 1) {
        if (shown == 0 && dropped == 0) {
            clock_start = now_seconds();
            video_start = vf.time;
        }
        // When should this frame appear, relative to when playback started?
        double due = clock_start + (vf.time - video_start);
        double late = now_seconds() - due;

        // More than 2 frames behind: skip drawing to catch up.
        if (late > 2.0 / info->fps) {
            dropped++;
            continue;
        }
        sleep_seconds(-late);

        AsciiImage img = { vf.gray, vf.stride, vf.rgb, vf.rgb_stride, vf.width, vf.height };
        ascii_convert(&img, s, frame);
        printf("\x1b[H");             // cursor to top-left, redraw in place
        ascii_frame_print_ansi(frame, stdout);
        printf("\x1b[0m%6.2f / %.2f s  frame %lld  dropped %d \n",
               vf.time, info->duration, (long long)vf.index, dropped);
        fflush(stdout);
        shown++;
    }

    printf("\x1b[?25h");              // show cursor again
    fflush(stdout);
    fprintf(stderr, "Shown %d frames, dropped %d.\n", shown, dropped);
    return (!stop_requested && ret < 0) ? 1 : 0;
}

int main(int argc, char **argv)
{
    const char *path = NULL;
    AsciiSettings s = ascii_default_settings();
    s.cols = 80;
    double start = 0.0;
    int count = 1;
    bool realtime = false;
    bool camera = false;

    for (int i = 1; i < argc; i++) {
        const char *arg = argv[i];
        bool has_value = (i + 1 < argc);
        if (strcmp(arg, "-i") == 0) {
            s.invert = true;
        } else if (strcmp(arg, "-p") == 0) {
            realtime = true;
        } else if (strcmp(arg, "-C") == 0) {
            s.color = true;
        } else if (strcmp(arg, "-d") == 0) {
            s.dither = true;
        } else if (strcmp(arg, "--camera") == 0) {
            camera = true;
        } else if (strcmp(arg, "-e") == 0 && has_value) {
            s.edges = (float)atof(argv[++i]);
            s.edge_glyphs = s.edges > 0.0f;
        } else if (strcmp(arg, "-w") == 0 && has_value) {
            s.cols = atoi(argv[++i]);
        } else if (strcmp(arg, "-c") == 0 && has_value) {
            if (!ascii_set_charset(&s, argv[++i])) {
                fprintf(stderr, "Invalid character set.\n");
                return 1;
            }
        } else if (strcmp(arg, "-s") == 0 && has_value) {
            start = atof(argv[++i]);
        } else if (strcmp(arg, "-n") == 0 && has_value) {
            count = atoi(argv[++i]);
        } else if (path == NULL && arg[0] != '-') {
            path = arg;
        } else {
            usage(argv[0]);
            return 1;
        }
    }
    if ((path == NULL && !camera) || s.cols < 1 || s.cols > ASCII_MAX_GRID || count < 1) {
        usage(argv[0]);
        return 1;
    }

    video_set_quiet(false);
    char err[256];
    VideoReader *v = camera ? video_open_camera(0, err, sizeof(err))
                            : video_open(path, err, sizeof(err));
    if (v == NULL) {
        fprintf(stderr, "Cannot open %s: %s\n", camera ? "camera" : path, err);
        return 1;
    }
    const VideoInfo *info = video_info(v);
    video_set_color(v, s.color);
    print_info(info);
    s.rows = ascii_rows_for_aspect(info->width, info->height, s.cols, ASCII_CHAR_ASPECT);

    if (start > 0.0 && !video_seek(v, start)) {
        fprintf(stderr, "Seeking is not supported for this file.\n");
    }

    // Fully buffered stdout: a whole frame goes to the terminal at once (no flicker).
    setvbuf(stdout, NULL, _IOFBF, 1 << 20);

    AsciiFrame frame;
    ascii_frame_init(&frame);
    int status = 0;

    if (realtime) {
        status = play(v, &s, &frame);
    } else {
        VideoFrame vf;
        for (int n = 0; n < count; n++) {
            int ret = video_next_frame(v, &vf);
            if (ret == 0) break;
            if (ret < 0) {
                fprintf(stderr, "Decoding error.\n");
                status = 1;
                break;
            }
            AsciiImage img = { vf.gray, vf.stride, vf.rgb, vf.rgb_stride, vf.width, vf.height };
            ascii_convert(&img, &s, &frame);
            printf("--- frame %lld at %.3f s ---\n", (long long)vf.index, vf.time);
            ascii_frame_print_ansi(&frame, stdout);
        }
        fflush(stdout);
    }

    ascii_frame_free(&frame);
    video_close(v);
    return status;
}
