// test_video.c - tests for the video module. Needs `make samples` first.
// samples/test_5s.mp4 is 320x240, 25 fps, 5 seconds (125 frames), with audio.

#include <math.h>
#include <stdio.h>
#include <string.h>

#include "video.h"

static int failures = 0;

#define CHECK(cond)                                                    \
    do {                                                               \
        if (!(cond)) {                                                 \
            fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); \
            failures++;                                                \
        }                                                              \
    } while (0)

#define TEST_VIDEO "samples/test_5s.mp4"

static void test_metadata(void)
{
    char err[256] = "";
    VideoReader *v = video_open(TEST_VIDEO, err, sizeof(err));
    CHECK(v != NULL);
    if (v == NULL) {
        fprintf(stderr, "  %s (did you run `make samples`?)\n", err);
        return;
    }
    const VideoInfo *info = video_info(v);
    CHECK(strcmp(info->filename, "test_5s.mp4") == 0);
    CHECK(strcmp(info->codec, "h264") == 0);
    CHECK(info->width == 320 && info->height == 240);
    CHECK(fabs(info->fps - 25.0) < 0.01);
    CHECK(info->fps_num == 25 && info->fps_den == 1);
    CHECK(!info->is_live);

    // Color output on request
    VideoFrame f;
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.rgb == NULL);
    video_set_color(v, true);
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.rgb != NULL && f.rgb_stride >= f.width * 3);
    CHECK(fabs(info->duration - 5.0) < 0.1);
    CHECK(info->frame_count == 125);
    CHECK(info->has_audio);
    video_close(v);
}

static void test_decode_all_frames(void)
{
    VideoReader *v = video_open(TEST_VIDEO, NULL, 0);
    CHECK(v != NULL);
    if (v == NULL) return;

    VideoFrame f;
    int count = 0;
    double last_time = -1.0;
    bool times_increase = true;
    int ret;
    while ((ret = video_next_frame(v, &f)) == 1) {
        if (f.time <= last_time) times_increase = false;
        last_time = f.time;
        if (count == 0) {
            CHECK(f.width == 320 && f.height == 240);
            CHECK(f.stride >= f.width);
            CHECK(f.gray != NULL);
            CHECK(f.index == 0);
        }
        count++;
    }
    CHECK(ret == 0);             // clean end of file, not an error
    CHECK(count == 125);
    CHECK(times_increase);
    CHECK(fabs(last_time - 4.96) < 0.01);   // last frame starts at 124/25 s
    CHECK(video_next_frame(v, &f) == 0);    // stays at end
    video_close(v);
}

static void test_seek(void)
{
    VideoReader *v = video_open(TEST_VIDEO, NULL, 0);
    CHECK(v != NULL);
    if (v == NULL) return;
    VideoFrame f;

    // 2.5 s is between keyframes (every 1 s): checks the decode-and-drop step.
    // Frames start at 2.48 and 2.52, so the frame on screen at 2.5 is 2.48.
    CHECK(video_seek(v, 2.5));
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(fabs(f.time - 2.48) < 0.001);
    CHECK(f.index == 62);

    CHECK(video_next_frame(v, &f) == 1);
    CHECK(fabs(f.time - 2.52) < 0.001);

    // Seeking exactly to a frame start returns that frame
    CHECK(video_seek(v, 3.04));
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.index == 76);

    // Backwards seek
    CHECK(video_seek(v, 0.0));
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.index == 0);

    // Seek after reaching the end must work again
    while (video_next_frame(v, &f) == 1) {}
    CHECK(video_seek(v, 4.0));
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.index == 100);

    video_close(v);
}

static void test_bad_files(void)
{
    char err[256] = "";
    CHECK(video_open("samples/does_not_exist.mp4", err, sizeof(err)) == NULL);
    CHECK(strlen(err) > 0);

    err[0] = '\0';
    CHECK(video_open("samples/garbage.mp4", err, sizeof(err)) == NULL);
    CHECK(strlen(err) > 0);

    // A truncated file may open (header is intact) but must not crash or hang
    VideoReader *v = video_open("samples/truncated.mp4", err, sizeof(err));
    if (v != NULL) {
        VideoFrame f;
        int guard = 0;
        while (video_next_frame(v, &f) == 1 && guard < 1000) guard++;
        CHECK(guard < 1000);
        video_close(v);
    }

    video_close(NULL);   // must be safe
}

static void test_still_image(void)
{
    char err[256] = "";
    VideoReader *v = video_open("samples/parrot.jpg", err, sizeof(err));
    CHECK(v != NULL);
    if (v == NULL) {
        fprintf(stderr, "  %s\n", err);
        return;
    }
    VideoFrame f;
    CHECK(video_next_frame(v, &f) == 1);
    CHECK(f.width > 0 && f.height > 0);
    CHECK(video_next_frame(v, &f) == 0);
    video_close(v);
}

int main(void)
{
    video_set_quiet(true);   // broken-file tests would otherwise spam FFmpeg warnings
    test_metadata();
    test_decode_all_frames();
    test_seek();
    test_bad_files();
    test_still_image();

    if (failures == 0) {
        printf("All video tests passed.\n");
        return 0;
    }
    printf("%d check(s) failed.\n", failures);
    return 1;
}
