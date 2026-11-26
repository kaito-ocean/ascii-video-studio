// video.c - FFmpeg-based decoder. See video.h.
//
// FFmpeg pipeline:
//   AVFormatContext (container: mp4/mov/mkv)  -- av_read_frame -->  AVPacket (compressed)
//   AVCodecContext  (decoder: h264/hevc/...)  -- send/receive  -->  AVFrame  (YUV pixels)
//   SwsContext      (pixel converter)         -- sws_scale    -->  AVFrame  (GRAY8 / RGB24)

#include "video.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <libavcodec/avcodec.h>
#include <libavdevice/avdevice.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>

struct VideoReader {
    AVFormatContext *fmt;
    AVCodecContext *dec;
    struct SwsContext *sws_gray;
    struct SwsContext *sws_rgb;
    AVPacket *pkt;
    AVFrame *frame;         // decoded frame (decoder's pixel format)
    AVFrame *gray;          // converted frames, reused for every frame
    AVFrame *rgb;
    bool want_rgb;

    int stream_index;
    AVRational time_base;   // units of the stream's timestamps
    int64_t start_pts;      // timestamp of the first frame (often 0)
    bool start_known;

    bool eof_sent;          // decoder was told there is no more input
    double seek_target;     // < 0 when not seeking
    int64_t next_index;     // frame number fallback when timestamps are missing

    VideoInfo info;
};

static void set_error(char *err, size_t size, const char *what, int averr)
{
    if (err == NULL || size == 0) return;
    if (averr < 0) {
        char msg[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(averr, msg, sizeof(msg));
        snprintf(err, size, "%s (%s)", what, msg);
    } else {
        snprintf(err, size, "%s", what);
    }
}

static const char *base_name(const char *path)
{
    const char *slash = strrchr(path, '/');
    return slash ? slash + 1 : path;
}

// Allocates an output frame of the given format and size.
static bool alloc_frame_buffer(AVFrame *f, enum AVPixelFormat fmt, int w, int h)
{
    av_frame_unref(f);
    f->format = fmt;
    f->width = w;
    f->height = h;
    return av_frame_get_buffer(f, 0) >= 0;
}

// Shared second half of video_open / video_open_camera: the container is
// already open in v->fmt; find the video stream and set up the decoder.
static bool setup_decoder(VideoReader *v, const char *display_name, char *err, size_t err_size)
{
    int ret = avformat_find_stream_info(v->fmt, NULL);
    if (ret < 0) {
        set_error(err, err_size, "Cannot read stream information", ret);
        return false;
    }

    const AVCodec *codec = NULL;
    ret = av_find_best_stream(v->fmt, AVMEDIA_TYPE_VIDEO, -1, -1, &codec, 0);
    if (ret < 0) {
        set_error(err, err_size,
                  ret == AVERROR_DECODER_NOT_FOUND ? "Unsupported video codec"
                                                   : "No video stream in file", 0);
        return false;
    }
    v->stream_index = ret;
    AVStream *st = v->fmt->streams[v->stream_index];

    v->dec = avcodec_alloc_context3(codec);
    if (v->dec == NULL) {
        set_error(err, err_size, "Out of memory", 0);
        return false;
    }
    ret = avcodec_parameters_to_context(v->dec, st->codecpar);
    if (ret < 0) {
        set_error(err, err_size, "Cannot configure decoder", ret);
        return false;
    }
    v->dec->thread_count = 0;   // 0 = let FFmpeg pick the number of CPU threads
    ret = avcodec_open2(v->dec, codec, NULL);
    if (ret < 0) {
        set_error(err, err_size, "Cannot open decoder", ret);
        return false;
    }
    if (v->dec->width <= 0 || v->dec->height <= 0) {
        set_error(err, err_size, "Video has invalid dimensions", 0);
        return false;
    }

    v->pkt = av_packet_alloc();
    v->frame = av_frame_alloc();
    v->gray = av_frame_alloc();
    v->rgb = av_frame_alloc();
    if (v->pkt == NULL || v->frame == NULL || v->gray == NULL || v->rgb == NULL ||
        !alloc_frame_buffer(v->gray, AV_PIX_FMT_GRAY8, v->dec->width, v->dec->height)) {
        set_error(err, err_size, "Out of memory", 0);
        return false;
    }

    // Metadata
    v->time_base = st->time_base;
    v->start_known = st->start_time != AV_NOPTS_VALUE && !v->info.is_live;
    v->start_pts = v->start_known ? st->start_time : 0;

    VideoInfo *info = &v->info;
    snprintf(info->filename, sizeof(info->filename), "%s", display_name);
    snprintf(info->codec, sizeof(info->codec), "%s", codec->name);
    info->width = v->dec->width;
    info->height = v->dec->height;

    AVRational rate = av_guess_frame_rate(v->fmt, st, NULL);
    if (rate.num <= 0 || rate.den <= 0) {
        rate = (AVRational){ 25, 1 };
    }
    info->fps_num = rate.num;
    info->fps_den = rate.den;
    info->fps = av_q2d(rate);

    if (!info->is_live) {
        if (st->duration != AV_NOPTS_VALUE && st->duration > 0) {
            info->duration = (double)st->duration * av_q2d(st->time_base);
        } else if (v->fmt->duration != AV_NOPTS_VALUE && v->fmt->duration > 0) {
            info->duration = (double)v->fmt->duration / AV_TIME_BASE;
        }
    }

    if (st->nb_frames > 0) {
        info->frame_count = st->nb_frames;
    } else if (info->duration > 0) {
        info->frame_count = (int64_t)(info->duration * info->fps + 0.5);
    } else {
        info->frame_count = info->is_live ? 0 : 1;
    }

    info->has_audio = av_find_best_stream(v->fmt, AVMEDIA_TYPE_AUDIO, -1, -1, NULL, 0) >= 0;
    return true;
}

VideoReader *video_open(const char *path, char *err, size_t err_size)
{
    // calloc = malloc + zero-fill: every pointer starts as NULL, so
    // video_close can safely clean up a half-opened reader.
    VideoReader *v = calloc(1, sizeof(*v));
    if (v == NULL) {
        set_error(err, err_size, "Out of memory", 0);
        return NULL;
    }
    v->seek_target = -1.0;

    int ret = avformat_open_input(&v->fmt, path, NULL, NULL);
    if (ret < 0) {
        set_error(err, err_size, "Cannot open file", ret);
        video_close(v);
        return NULL;
    }
    if (!setup_decoder(v, base_name(path), err, err_size)) {
        video_close(v);
        return NULL;
    }
    return v;
}

VideoReader *video_open_camera(int device, char *err, size_t err_size)
{
    VideoReader *v = calloc(1, sizeof(*v));
    if (v == NULL) {
        set_error(err, err_size, "Out of memory", 0);
        return NULL;
    }
    v->seek_target = -1.0;
    v->info.is_live = true;

    avdevice_register_all();
    const AVInputFormat *avf = av_find_input_format("avfoundation");
    if (avf == NULL) {
        set_error(err, err_size, "Camera input is not available in this FFmpeg build", 0);
        free(v);
        return NULL;
    }

    char url[32];
    snprintf(url, sizeof(url), "%d:none", device);   // video device, no audio

    // Most Mac cameras accept 30 fps; fall back to the camera's defaults if not.
    AVDictionary *opts = NULL;
    av_dict_set(&opts, "framerate", "30", 0);
    av_dict_set(&opts, "pixel_format", "nv12", 0);
    int ret = avformat_open_input(&v->fmt, url, avf, &opts);
    av_dict_free(&opts);
    if (ret < 0) {
        ret = avformat_open_input(&v->fmt, url, avf, NULL);
    }
    if (ret < 0) {
        set_error(err, err_size,
                  "Cannot open camera (check System Settings > Privacy & Security > Camera)",
                  ret);
        video_close(v);
        return NULL;
    }
    char name[32];
    snprintf(name, sizeof(name), "Camera %d", device);
    if (!setup_decoder(v, name, err, err_size)) {
        video_close(v);
        return NULL;
    }
    return v;
}

const VideoInfo *video_info(const VideoReader *v)
{
    return &v->info;
}

void video_set_color(VideoReader *v, bool enabled)
{
    v->want_rgb = enabled;
}

// Converts the decoded frame with `sws` into `dst` (reallocated on size change).
static bool convert_frame(VideoReader *v, struct SwsContext **sws, AVFrame *dst,
                          enum AVPixelFormat fmt)
{
    if (dst->data[0] == NULL || dst->width != v->frame->width ||
        dst->height != v->frame->height) {
        if (!alloc_frame_buffer(dst, fmt, v->frame->width, v->frame->height)) return false;
    }
    // Returns the existing context if the parameters did not change.
    *sws = sws_getCachedContext(*sws,
                                v->frame->width, v->frame->height, v->frame->format,
                                dst->width, dst->height, fmt,
                                SWS_BILINEAR, NULL, NULL, NULL);
    if (*sws == NULL) return false;

    sws_scale(*sws, (const uint8_t *const *)v->frame->data, v->frame->linesize,
              0, v->frame->height, dst->data, dst->linesize);
    return true;
}

static double frame_time(VideoReader *v)
{
    int64_t pts = v->frame->best_effort_timestamp;
    if (pts == AV_NOPTS_VALUE) {
        return (double)v->next_index / v->info.fps;
    }
    if (!v->start_known) {          // live sources: first frame defines time 0
        v->start_pts = pts;
        v->start_known = true;
    }
    return (double)(pts - v->start_pts) * av_q2d(v->time_base);
}

int video_next_frame(VideoReader *v, VideoFrame *out)
{
    for (;;) {
        // 1. Try to get a finished frame from the decoder.
        int ret = avcodec_receive_frame(v->dec, v->frame);
        if (ret == 0) {
            double t = frame_time(v);

            // While seeking, throw away frames that finish before the target,
            // keeping the frame that is on screen at the target time.
            if (v->seek_target >= 0.0 && t + 1.0 / v->info.fps <= v->seek_target + 1e-6) {
                av_frame_unref(v->frame);
                continue;
            }
            v->seek_target = -1.0;

            bool ok = convert_frame(v, &v->sws_gray, v->gray, AV_PIX_FMT_GRAY8);
            if (ok && v->want_rgb) {
                ok = convert_frame(v, &v->sws_rgb, v->rgb, AV_PIX_FMT_RGB24);
            }
            av_frame_unref(v->frame);
            if (!ok) return -1;

            int64_t index = v->info.is_live ? v->next_index : (int64_t)(t * v->info.fps + 0.5);
            v->next_index = index + 1;

            out->gray = v->gray->data[0];
            out->stride = v->gray->linesize[0];
            out->rgb = v->want_rgb ? v->rgb->data[0] : NULL;
            out->rgb_stride = v->want_rgb ? v->rgb->linesize[0] : 0;
            out->width = v->gray->width;
            out->height = v->gray->height;
            out->time = t;
            out->index = index;
            return 1;
        }
        if (ret == AVERROR_EOF) {
            return 0;
        }
        if (ret != AVERROR(EAGAIN)) {
            return -1;
        }

        // 2. Decoder needs more input: read the next packet from the file.
        if (v->eof_sent) {
            return 0;
        }
        ret = av_read_frame(v->fmt, v->pkt);
        if (ret == AVERROR(EAGAIN)) {
            continue;                           // live source: no packet ready yet
        }
        if (ret == AVERROR_EOF) {
            avcodec_send_packet(v->dec, NULL);   // flush: get buffered frames out
            v->eof_sent = true;
            continue;
        }
        if (ret < 0) {
            return -1;
        }
        if (v->pkt->stream_index == v->stream_index) {
            ret = avcodec_send_packet(v->dec, v->pkt);
            // A damaged packet is skipped instead of stopping playback.
            if (ret < 0 && ret != AVERROR(EAGAIN) && ret != AVERROR_INVALIDDATA) {
                av_packet_unref(v->pkt);
                return -1;
            }
        }
        av_packet_unref(v->pkt);   // other streams (audio) are ignored here
    }
}

bool video_seek(VideoReader *v, double seconds)
{
    if (v->info.is_live) return false;
    if (seconds < 0.0) seconds = 0.0;

    int64_t target = v->start_pts + (int64_t)(seconds / av_q2d(v->time_base));
    // BACKWARD: land on the keyframe at or before the target. Frames between
    // that keyframe and the target are decoded and dropped in video_next_frame.
    int ret = av_seek_frame(v->fmt, v->stream_index, target, AVSEEK_FLAG_BACKWARD);
    if (ret < 0) {
        return false;
    }
    avcodec_flush_buffers(v->dec);   // forget frames from the old position
    v->eof_sent = false;
    v->seek_target = seconds;
    v->next_index = (int64_t)(seconds * v->info.fps + 0.5);
    return true;
}

void video_set_quiet(bool quiet)
{
    av_log_set_level(quiet ? AV_LOG_QUIET : AV_LOG_ERROR);
}

void video_close(VideoReader *v)
{
    if (v == NULL) return;
    // FFmpeg's free functions take a pointer-to-pointer and set it to NULL.
    sws_freeContext(v->sws_gray);
    sws_freeContext(v->sws_rgb);
    av_frame_free(&v->gray);
    av_frame_free(&v->rgb);
    av_frame_free(&v->frame);
    av_packet_free(&v->pkt);
    avcodec_free_context(&v->dec);
    avformat_close_input(&v->fmt);
    free(v);
}
