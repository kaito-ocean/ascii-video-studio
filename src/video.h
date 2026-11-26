// video.h - video, still image and webcam decoding with FFmpeg.
// FFmpeg types stay hidden inside video.c; other modules only see this API.

#ifndef VIDEO_H
#define VIDEO_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct {
    char filename[256];     // name without folders, for display
    char codec[32];         // e.g. "h264"
    int width;
    int height;
    double fps;
    int fps_num;            // exact frame rate as a fraction (e.g. 30000/1001)
    int fps_den;
    double duration;        // seconds (0 if unknown or live)
    int64_t frame_count;    // exact if the file says so, otherwise estimated
    bool has_audio;
    bool is_live;           // webcam: no duration, no seeking
} VideoInfo;

// One decoded frame. The pixels belong to the reader and stay valid only
// until the next video_next_frame / video_seek / video_close call.
typedef struct {
    const uint8_t *gray;    // 8-bit grayscale
    int stride;             // bytes per gray row (can be larger than width)
    const uint8_t *rgb;     // RGB24, or NULL unless video_set_color(v, true)
    int rgb_stride;
    int width;
    int height;
    double time;            // presentation time in seconds
    int64_t index;          // frame number, 0-based
} VideoFrame;

// Opaque handle: the struct is defined in video.c only.
typedef struct VideoReader VideoReader;

// Returns NULL on failure and writes a readable message into err.
VideoReader *video_open(const char *path, char *err, size_t err_size);

// Opens a camera (0 = default) through macOS AVFoundation.
VideoReader *video_open_camera(int device, char *err, size_t err_size);

const VideoInfo *video_info(const VideoReader *v);

// Also produce RGB pixels (needed for color ASCII). Off by default.
void video_set_color(VideoReader *v, bool enabled);

// Decodes the next frame. Returns 1 = got a frame, 0 = end of video, -1 = error.
int video_next_frame(VideoReader *v, VideoFrame *out);

// Jumps so that the next video_next_frame returns the frame that is on screen
// at `seconds` (e.g. at 25 fps, 2.50 s -> the frame starting at 2.48 s).
// Returns false if the source cannot seek.
bool video_seek(VideoReader *v, double seconds);

// Safe to call with NULL.
void video_close(VideoReader *v);

// FFmpeg prints warnings to the terminal by default.
// quiet = true hides everything; false shows errors only.
void video_set_quiet(bool quiet);

#endif
