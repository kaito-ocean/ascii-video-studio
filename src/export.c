// export.c - MP4 / GIF / TXT / terminal export. See export.h.
//
// MP4 pipeline:
//   VideoReader -> ascii_convert -> render_frame_rgb -> sws (RGB -> YUV420P, scaled)
//   -> H.264 encoder -> MP4 muxer
//   original file -> audio packets (copied, or re-encoded to AAC) -> MP4 muxer
//
// GIF pipeline:
//   ... -> render (coverage or RGB) -> palette indices (PAL8) -> GIF encoder -> GIF muxer

#include "export.h"

#include <errno.h>
#include <pthread.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/audio_fifo.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
#include <libswscale/swscale.h>

#include "video.h"

// ---------------------------------------------------------------- helpers

static void set_msg(char *msg, size_t size, const char *text, int averr)
{
    if (msg == NULL || size == 0) return;
    if (averr < 0) {
        char e[AV_ERROR_MAX_STRING_SIZE];
        av_strerror(averr, e, sizeof(e));
        snprintf(msg, size, "%s (%s)", text, e);
    } else {
        snprintf(msg, size, "%s", text);
    }
}

static bool cancelled(ExportProgress *p)
{
    return p != NULL && atomic_load(&p->cancel);
}

static void progress_set_total(ExportProgress *p, int64_t total)
{
    if (p) atomic_store(&p->frames_total, total > 0 ? total : 1);
}

static void progress_step(ExportProgress *p)
{
    if (p) atomic_fetch_add(&p->frames_done, 1);
}

void export_mp4_size(int render_w, int render_h, int target_height, int *out_w, int *out_h)
{
    int w = render_w, h = render_h;
    if (target_height > 0 && render_h > 0) {
        h = target_height;
        w = (int)lround((double)render_w * target_height / render_h);
    }
    *out_w = (w / 2) * 2 < 2 ? 2 : (w / 2) * 2;   // H.264 (4:2:0) needs even sizes
    *out_h = (h / 2) * 2 < 2 ? 2 : (h / 2) * 2;
}

// Everything every exporter needs: a decoder, a glyph atlas and a frame.
typedef struct {
    VideoReader *video;
    const VideoInfo *info;
    GlyphAtlas *atlas;
    AsciiFrame frame;
    AsciiSettings settings;
    int render_w;
    int render_h;
} Source;

static bool source_open(Source *src, const ExportOptions *o, bool need_atlas,
                        char *msg, size_t msg_size)
{
    memset(src, 0, sizeof(*src));
    ascii_frame_init(&src->frame);
    char err[256];
    src->video = video_open(o->input_path, err, sizeof(err));
    if (src->video == NULL) {
        snprintf(msg, msg_size, "Cannot open input: %s", err);
        return false;
    }
    src->info = video_info(src->video);
    src->settings = o->ascii;
    video_set_color(src->video, o->ascii.color);

    if (need_atlas) {
        src->atlas = render_atlas_create(o->font_path, o->font_size, err, sizeof(err));
        if (src->atlas == NULL) {
            snprintf(msg, msg_size, "Cannot load font: %s", err);
            return false;
        }
        render_output_size(src->atlas, o->ascii.cols, o->ascii.rows,
                           &src->render_w, &src->render_h);
        if (src->render_w > RENDER_MAX_PIXELS || src->render_h > RENDER_MAX_PIXELS) {
            snprintf(msg, msg_size, "Output too large (%dx%d). Use fewer columns or a smaller font.",
                     src->render_w, src->render_h);
            return false;
        }
    }
    return true;
}

static void source_close(Source *src)
{
    render_atlas_destroy(src->atlas);
    ascii_frame_free(&src->frame);
    video_close(src->video);
}

// Decodes and converts the next frame. Returns 1 / 0 (end) / -1 (error).
static int source_next(Source *src, VideoFrame *vf)
{
    int ret = video_next_frame(src->video, vf);
    if (ret != 1) return ret;
    AsciiImage img = { vf->gray, vf->stride, vf->rgb, vf->rgb_stride, vf->width, vf->height };
    return ascii_convert(&img, &src->settings, &src->frame) ? 1 : -1;
}

// Sends one frame (or NULL to flush) to an encoder and writes all packets it produces.
static int encode_and_write(AVCodecContext *enc, AVFrame *frame, AVStream *st,
                            AVFormatContext *oc, AVPacket *pkt)
{
    int ret = avcodec_send_frame(enc, frame);
    if (ret < 0) return ret;
    for (;;) {
        ret = avcodec_receive_packet(enc, pkt);
        if (ret == AVERROR(EAGAIN) || ret == AVERROR_EOF) return 0;
        if (ret < 0) return ret;
        av_packet_rescale_ts(pkt, enc->time_base, st->time_base);
        pkt->stream_index = st->index;
        ret = av_interleaved_write_frame(oc, pkt);   // takes ownership of the packet data
        if (ret < 0) return ret;
    }
}

// ---------------------------------------------------------------- audio for MP4

typedef struct {
    AVFormatContext *in;
    int stream_index;
    AVStream *out_stream;
    bool copy;                  // true: packets copied as-is; false: re-encoded to AAC
    int64_t offset;             // video start time, in the audio stream's time base
    double last_time;
    bool eof;

    // Re-encoding only
    AVCodecContext *dec;
    AVCodecContext *enc;
    SwrContext *swr;
    AVAudioFifo *fifo;
    AVFrame *in_frame;
    AVFrame *out_frame;
    int64_t next_pts;
    AVPacket *pkt;
} Audio;

static void audio_close(Audio *a)
{
    avcodec_free_context(&a->dec);
    avcodec_free_context(&a->enc);
    swr_free(&a->swr);
    if (a->fifo) av_audio_fifo_free(a->fifo);
    av_frame_free(&a->in_frame);
    av_frame_free(&a->out_frame);
    av_packet_free(&a->pkt);
    avformat_close_input(&a->in);
    memset(a, 0, sizeof(*a));
}

// Prepares the audio track. Returns 1 = ready, 0 = no usable audio (export
// continues without it), -1 = fatal error after the output stream was created.
static int audio_open(Audio *a, const char *path, AVFormatContext *oc)
{
    memset(a, 0, sizeof(*a));
    if (avformat_open_input(&a->in, path, NULL, NULL) < 0) return 0;
    if (avformat_find_stream_info(a->in, NULL) < 0) goto no_audio;

    const AVCodec *dec_codec = NULL;
    a->stream_index = av_find_best_stream(a->in, AVMEDIA_TYPE_AUDIO, -1, -1, &dec_codec, 0);
    if (a->stream_index < 0) goto no_audio;
    AVStream *ist = a->in->streams[a->stream_index];

    // Keep audio in sync with video.c, whose time 0 is the video stream's start.
    int vi = av_find_best_stream(a->in, AVMEDIA_TYPE_VIDEO, -1, -1, NULL, 0);
    double video_start = 0.0;
    if (vi >= 0 && a->in->streams[vi]->start_time != AV_NOPTS_VALUE) {
        video_start = a->in->streams[vi]->start_time * av_q2d(a->in->streams[vi]->time_base);
    }
    a->offset = llround(video_start / av_q2d(ist->time_base));
    a->pkt = av_packet_alloc();
    if (a->pkt == NULL) goto no_audio;

    // Formats that MP4 players (QuickTime, browsers) all understand are copied
    // untouched: no quality loss and almost no work. Everything else -> AAC.
    enum AVCodecID id = ist->codecpar->codec_id;
    a->copy = id == AV_CODEC_ID_AAC || id == AV_CODEC_ID_MP3 || id == AV_CODEC_ID_ALAC ||
              id == AV_CODEC_ID_AC3 || id == AV_CODEC_ID_EAC3;
    if (!a->copy) {
        // Otherwise set up decode -> resample -> AAC encode.
        if (dec_codec == NULL) goto no_audio;
        a->dec = avcodec_alloc_context3(dec_codec);
        if (a->dec == NULL || avcodec_parameters_to_context(a->dec, ist->codecpar) < 0 ||
            avcodec_open2(a->dec, dec_codec, NULL) < 0) goto no_audio;

        const AVCodec *aac = avcodec_find_encoder(AV_CODEC_ID_AAC);
        if (aac == NULL) goto no_audio;
        a->enc = avcodec_alloc_context3(aac);
        if (a->enc == NULL) goto no_audio;
        a->enc->sample_fmt = AV_SAMPLE_FMT_FLTP;
        a->enc->sample_rate = a->dec->sample_rate > 0 && a->dec->sample_rate <= 96000
                                  ? a->dec->sample_rate : 48000;
        int channels = a->dec->ch_layout.nb_channels;
        av_channel_layout_default(&a->enc->ch_layout, channels > 0 && channels <= 2 ? channels : 2);
        a->enc->bit_rate = 192000;
        a->enc->time_base = (AVRational){ 1, a->enc->sample_rate };
        if (oc->oformat->flags & AVFMT_GLOBALHEADER) a->enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;
        if (avcodec_open2(a->enc, aac, NULL) < 0) goto no_audio;

        if (swr_alloc_set_opts2(&a->swr, &a->enc->ch_layout, a->enc->sample_fmt,
                                a->enc->sample_rate, &a->dec->ch_layout, a->dec->sample_fmt,
                                a->dec->sample_rate, 0, NULL) < 0 ||
            swr_init(a->swr) < 0) goto no_audio;
        a->fifo = av_audio_fifo_alloc(a->enc->sample_fmt, a->enc->ch_layout.nb_channels, 4096);
        a->in_frame = av_frame_alloc();
        a->out_frame = av_frame_alloc();
        if (a->fifo == NULL || a->in_frame == NULL || a->out_frame == NULL) goto no_audio;
    }

    // Everything is ready: only now add the track to the output file.
    a->out_stream = avformat_new_stream(oc, NULL);
    if (a->out_stream == NULL) goto no_audio;
    int ret;
    if (a->copy) {
        ret = avcodec_parameters_copy(a->out_stream->codecpar, ist->codecpar);
        a->out_stream->codecpar->codec_tag = 0;
        a->out_stream->time_base = ist->time_base;
    } else {
        ret = avcodec_parameters_from_context(a->out_stream->codecpar, a->enc);
        a->out_stream->time_base = a->enc->time_base;
    }
    if (ret < 0) {
        audio_close(a);
        return -1;
    }
    return 1;

no_audio:
    audio_close(a);
    return 0;
}

// Encodes full AAC frames from the FIFO (or the remainder, padded, when flushing).
static int audio_encode_fifo(Audio *a, AVFormatContext *oc, bool flush)
{
    const int fs = a->enc->frame_size > 0 ? a->enc->frame_size : 1024;
    while (av_audio_fifo_size(a->fifo) >= fs || (flush && av_audio_fifo_size(a->fifo) > 0)) {
        AVFrame *f = a->out_frame;
        av_frame_unref(f);
        f->nb_samples = fs;
        f->format = a->enc->sample_fmt;
        f->sample_rate = a->enc->sample_rate;
        if (av_channel_layout_copy(&f->ch_layout, &a->enc->ch_layout) < 0) return -1;
        if (av_frame_get_buffer(f, 0) < 0) return -1;
        av_samples_set_silence(f->extended_data, 0, fs, a->enc->ch_layout.nb_channels, f->format);
        av_audio_fifo_read(a->fifo, (void **)f->extended_data, fs);
        f->pts = a->next_pts;
        a->next_pts += fs;
        int ret = encode_and_write(a->enc, f, a->out_stream, oc, a->pkt);
        if (ret < 0) return ret;
    }
    if (flush) {
        return encode_and_write(a->enc, NULL, a->out_stream, oc, a->pkt);
    }
    return 0;
}

// Resamples a decoded frame (or flushes the resampler when in == NULL) into the FIFO.
static int audio_resample_into_fifo(Audio *a, AVFrame *in)
{
    int in_samples = in ? in->nb_samples : 0;
    int max_out = swr_get_out_samples(a->swr, in_samples);
    if (max_out <= 0) return 0;
    uint8_t **buf = NULL;
    if (av_samples_alloc_array_and_samples(&buf, NULL, a->enc->ch_layout.nb_channels, max_out,
                                           a->enc->sample_fmt, 0) < 0) return -1;
    int got = swr_convert(a->swr, buf, max_out,
                          in ? (const uint8_t **)in->extended_data : NULL, in_samples);
    if (got > 0) av_audio_fifo_write(a->fifo, (void **)buf, got);
    av_freep(&buf[0]);
    av_freep(&buf);
    return got < 0 ? got : 0;
}

// Writes audio up to `until` seconds (INFINITY = everything that is left).
static int audio_pump(Audio *a, AVFormatContext *oc, double until)
{
    AVStream *ist = a->in->streams[a->stream_index];
    while (!a->eof && a->last_time <= until) {
        int ret = av_read_frame(a->in, a->pkt);
        if (ret == AVERROR_EOF || ret < 0) {
            a->eof = true;
            if (!a->copy) {
                avcodec_send_packet(a->dec, NULL);
                while (avcodec_receive_frame(a->dec, a->in_frame) == 0) {
                    audio_resample_into_fifo(a, a->in_frame);
                    av_frame_unref(a->in_frame);
                }
                audio_resample_into_fifo(a, NULL);
                return audio_encode_fifo(a, oc, true);
            }
            return 0;
        }
        if (a->pkt->stream_index != a->stream_index || a->pkt->pts == AV_NOPTS_VALUE) {
            av_packet_unref(a->pkt);
            continue;
        }
        a->pkt->pts -= a->offset;
        if (a->pkt->dts != AV_NOPTS_VALUE) a->pkt->dts -= a->offset;
        a->last_time = a->pkt->pts * av_q2d(ist->time_base);

        if (a->copy) {
            // Drop packets that end before the video starts.
            if (a->pkt->pts + a->pkt->duration <= 0) {
                av_packet_unref(a->pkt);
                continue;
            }
            av_packet_rescale_ts(a->pkt, ist->time_base, a->out_stream->time_base);
            a->pkt->stream_index = a->out_stream->index;
            ret = av_interleaved_write_frame(oc, a->pkt);
            if (ret < 0) return ret;
            continue;
        }

        if (a->next_pts == 0 && a->last_time > 0) {
            a->next_pts = llround(a->last_time * a->enc->sample_rate);
        }
        ret = avcodec_send_packet(a->dec, a->pkt);
        av_packet_unref(a->pkt);
        if (ret < 0 && ret != AVERROR_INVALIDDATA) return ret;
        while (avcodec_receive_frame(a->dec, a->in_frame) == 0) {
            ret = audio_resample_into_fifo(a, a->in_frame);
            av_frame_unref(a->in_frame);
            if (ret < 0) return ret;
        }
        ret = audio_encode_fifo(a, oc, false);
        if (ret < 0) return ret;
    }
    return 0;
}

// ---------------------------------------------------------------- MP4

static const AVCodec *find_h264_encoder(ExportEncoder wanted)
{
    const char *first = wanted == ENCODER_X264 ? "libx264" : "h264_videotoolbox";
    const char *second = wanted == ENCODER_X264 ? "h264_videotoolbox" : "libx264";
    const AVCodec *c = avcodec_find_encoder_by_name(first);
    if (c == NULL) c = avcodec_find_encoder_by_name(second);
    if (c == NULL) c = avcodec_find_encoder(AV_CODEC_ID_H264);
    return c;
}

// Opens the H.264 encoder. VideoToolbox's constant-quality mode is tried
// first; if the hardware refuses it, a bitrate target is used instead.
static int open_h264(AVCodecContext *enc, const AVCodec *codec, const ExportOptions *o,
                     double fps)
{
    float q = o->quality < 0.0f ? 0.0f : (o->quality > 1.0f ? 1.0f : o->quality);
    if (strcmp(codec->name, "libx264") == 0) {
        char crf[16];
        snprintf(crf, sizeof(crf), "%d", (int)lroundf(35.0f - q * 17.0f));   // 35 (small) .. 18 (best)
        av_opt_set(enc->priv_data, "crf", crf, 0);
        av_opt_set(enc->priv_data, "preset", "medium", 0);
        return avcodec_open2(enc, codec, NULL);
    }
    if (strcmp(codec->name, "h264_videotoolbox") == 0) {
        av_opt_set_int(enc->priv_data, "allow_sw", 1, 0);
        enc->flags |= AV_CODEC_FLAG_QSCALE;
        enc->global_quality = FF_QP2LAMBDA * (int)lroundf(40.0f + q * 50.0f);   // 40..90
        int ret = avcodec_open2(enc, codec, NULL);
        if (ret >= 0) return ret;
        enc->flags &= ~AV_CODEC_FLAG_QSCALE;
        enc->global_quality = 0;
    }
    // Bitrate fallback: text needs more bits than natural video.
    enc->bit_rate = (int64_t)((double)enc->width * enc->height * fps * (0.08 + 0.25 * q));
    return avcodec_open2(enc, codec, NULL);
}

static ExportResult export_mp4(const ExportOptions *o, ExportProgress *p, char *msg, size_t msg_size)
{
    ExportResult result = EXPORT_RESULT_ERROR;
    Source src;
    AVFormatContext *oc = NULL;
    AVCodecContext *enc = NULL;
    AVFrame *yuv = NULL;
    AVPacket *pkt = NULL;
    struct SwsContext *sws = NULL;
    uint8_t *rgb = NULL;
    Audio audio;
    memset(&audio, 0, sizeof(audio));
    bool have_audio = false;
    bool header_written = false;
    bool file_opened = false;
    int ret;

    if (!source_open(&src, o, true, msg, msg_size)) goto done;
    const VideoInfo *info = src.info;
    if (info->is_live) {
        set_msg(msg, msg_size, "Live camera input cannot be exported", 0);
        goto done;
    }

    int out_w, out_h;
    export_mp4_size(src.render_w, src.render_h, o->target_height, &out_w, &out_h);

    ret = avformat_alloc_output_context2(&oc, NULL, "mp4", o->output_path);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot create MP4 file", ret);
        goto done;
    }

    const AVCodec *codec = find_h264_encoder(o->encoder);
    if (codec == NULL) {
        set_msg(msg, msg_size, "No H.264 encoder available", 0);
        goto done;
    }
    AVStream *vst = avformat_new_stream(oc, NULL);
    enc = avcodec_alloc_context3(codec);
    pkt = av_packet_alloc();
    if (vst == NULL || enc == NULL || pkt == NULL) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    enc->width = out_w;
    enc->height = out_h;
    enc->pix_fmt = AV_PIX_FMT_YUV420P;
    enc->time_base = (AVRational){ info->fps_den, info->fps_num };
    enc->framerate = (AVRational){ info->fps_num, info->fps_den };
    enc->gop_size = (int)lround(info->fps * 2.0);
    enc->color_range = AVCOL_RANGE_MPEG;
    enc->colorspace = AVCOL_SPC_BT709;
    enc->color_primaries = AVCOL_PRI_BT709;
    enc->color_trc = AVCOL_TRC_BT709;
    if (oc->oformat->flags & AVFMT_GLOBALHEADER) enc->flags |= AV_CODEC_FLAG_GLOBAL_HEADER;

    ret = open_h264(enc, codec, o, info->fps);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot open H.264 encoder", ret);
        goto done;
    }
    avcodec_parameters_from_context(vst->codecpar, enc);
    vst->time_base = enc->time_base;
    vst->avg_frame_rate = enc->framerate;

    if (o->audio && info->has_audio) {
        int a = audio_open(&audio, o->input_path, oc);
        if (a < 0) {
            set_msg(msg, msg_size, "Cannot prepare audio track", 0);
            goto done;
        }
        have_audio = a == 1;
    }

    ret = avio_open(&oc->pb, o->output_path, AVIO_FLAG_WRITE);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot write output file", ret);
        goto done;
    }
    file_opened = true;
    AVDictionary *mux_opts = NULL;
    av_dict_set(&mux_opts, "movflags", "+faststart", 0);   // playable while downloading
    ret = avformat_write_header(oc, &mux_opts);
    av_dict_free(&mux_opts);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot write MP4 header", ret);
        goto done;
    }
    header_written = true;

    yuv = av_frame_alloc();
    rgb = malloc((size_t)src.render_w * (size_t)src.render_h * 3);
    if (yuv == NULL || rgb == NULL) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    yuv->format = AV_PIX_FMT_YUV420P;
    yuv->width = out_w;
    yuv->height = out_h;
    if (av_frame_get_buffer(yuv, 0) < 0) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    // Area averaging when shrinking keeps thin text strokes readable.
    int flags = (out_h < src.render_h) ? SWS_AREA : SWS_BICUBIC;
    sws = sws_getContext(src.render_w, src.render_h, AV_PIX_FMT_RGB24,
                         out_w, out_h, AV_PIX_FMT_YUV420P, flags, NULL, NULL, NULL);
    if (sws == NULL) {
        set_msg(msg, msg_size, "Cannot create pixel converter", 0);
        goto done;
    }
    // RGB (full range) -> BT.709 YUV (TV range), matching the stream's color tags.
    sws_setColorspaceDetails(sws, sws_getCoefficients(SWS_CS_DEFAULT), 1,
                             sws_getCoefficients(SWS_CS_ITU709), 0, 0, 1 << 16, 1 << 16);

    progress_set_total(p, info->frame_count);
    int64_t last_pts = -1;
    VideoFrame vf;
    while ((ret = source_next(&src, &vf)) == 1) {
        if (cancelled(p)) {
            result = EXPORT_RESULT_CANCELLED;
            goto done;
        }
        render_frame_rgb(src.atlas, &src.frame, &o->style, rgb, src.render_w * 3);

        if (av_frame_make_writable(yuv) < 0) {
            set_msg(msg, msg_size, "Out of memory", 0);
            goto done;
        }
        const uint8_t *src_planes[1] = { rgb };
        const int src_strides[1] = { src.render_w * 3 };
        sws_scale(sws, src_planes, src_strides, 0, src.render_h, yuv->data, yuv->linesize);

        // Timestamp in encoder units (1 unit = 1 frame), from the source time,
        // so variable-frame-rate sources keep their original timing.
        int64_t pts = llround(vf.time * info->fps_num / info->fps_den);
        if (pts <= last_pts) pts = last_pts + 1;
        last_pts = pts;
        yuv->pts = pts;
        yuv->duration = 1;

        ret = encode_and_write(enc, yuv, vst, oc, pkt);
        if (ret < 0) {
            set_msg(msg, msg_size, "Video encoding failed", ret);
            goto done;
        }
        if (have_audio && (ret = audio_pump(&audio, oc, vf.time + 0.5)) < 0) {
            set_msg(msg, msg_size, "Audio export failed", ret);
            goto done;
        }
        progress_step(p);
    }
    if (ret < 0) {
        set_msg(msg, msg_size, "Decoding failed part-way through the video", 0);
        goto done;
    }

    ret = encode_and_write(enc, NULL, vst, oc, pkt);
    if (ret >= 0 && have_audio) ret = audio_pump(&audio, oc, INFINITY);
    if (ret >= 0) ret = av_write_trailer(oc);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot finish MP4 file", ret);
        goto done;
    }
    header_written = false;

    char size_text[64];
    snprintf(size_text, sizeof(size_text), "%dx%d", out_w, out_h);
    snprintf(msg, msg_size, "Exported MP4 (%s, %s%s)", size_text, codec->name,
             have_audio ? (audio.copy ? ", original audio" : ", audio as AAC") : ", no audio");
    result = EXPORT_RESULT_OK;

done:
    if (header_written) av_write_trailer(oc);
    if (have_audio) audio_close(&audio);
    sws_freeContext(sws);
    free(rgb);
    av_frame_free(&yuv);
    av_packet_free(&pkt);
    avcodec_free_context(&enc);
    if (oc) {
        if (file_opened) avio_closep(&oc->pb);
        avformat_free_context(oc);
    }
    source_close(&src);
    if (result != EXPORT_RESULT_OK && file_opened) remove(o->output_path);
    return result;
}

// ---------------------------------------------------------------- GIF

// Fixed palette for color GIFs: 6 red x 7 green x 6 blue levels (252 entries)
// plus the exact background color at index 252.
static void color_palette(uint32_t pal[256], const uint8_t bg[3])
{
    memset(pal, 0, 256 * sizeof(uint32_t));
    for (int r = 0; r < 6; r++)
        for (int g = 0; g < 7; g++)
            for (int b = 0; b < 6; b++) {
                uint32_t R = (uint32_t)(r * 255 / 5), G = (uint32_t)(g * 255 / 6), B = (uint32_t)(b * 255 / 5);
                pal[r * 42 + g * 6 + b] = 0xFF000000u | (R << 16) | (G << 8) | B;
            }
    pal[252] = 0xFF000000u | ((uint32_t)bg[0] << 16) | ((uint32_t)bg[1] << 8) | bg[2];
}

static ExportResult export_gif(const ExportOptions *o, ExportProgress *p, char *msg, size_t msg_size)
{
    ExportResult result = EXPORT_RESULT_ERROR;
    Source src;
    AVFormatContext *oc = NULL;
    AVCodecContext *enc = NULL;
    AVFrame *frame = NULL;
    AVPacket *pkt = NULL;
    struct SwsContext *sws = NULL;
    uint8_t *render_buf = NULL;
    uint8_t *scaled = NULL;
    bool file_opened = false;
    bool header_written = false;
    int ret;

    if (!source_open(&src, o, true, msg, msg_size)) goto done;
    const VideoInfo *info = src.info;
    if (info->is_live) {
        set_msg(msg, msg_size, "Live camera input cannot be exported", 0);
        goto done;
    }
    const bool color = o->ascii.color && o->style.use_cell_colors;

    int out_w = src.render_w, out_h = src.render_h;
    if (o->gif_max_width > 0 && out_w > o->gif_max_width) {
        out_h = (int)lround((double)out_h * o->gif_max_width / out_w);
        out_w = o->gif_max_width;
        if (out_h < 1) out_h = 1;
    }
    const bool scale = out_w != src.render_w || out_h != src.render_h;

    ret = avformat_alloc_output_context2(&oc, NULL, "gif", o->output_path);
    const AVCodec *codec = avcodec_find_encoder(AV_CODEC_ID_GIF);
    if (ret < 0 || codec == NULL) {
        set_msg(msg, msg_size, "GIF export is not available", ret);
        goto done;
    }
    AVStream *st = avformat_new_stream(oc, NULL);
    enc = avcodec_alloc_context3(codec);
    pkt = av_packet_alloc();
    frame = av_frame_alloc();
    if (st == NULL || enc == NULL || pkt == NULL || frame == NULL) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    enc->width = out_w;
    enc->height = out_h;
    enc->pix_fmt = AV_PIX_FMT_PAL8;
    enc->time_base = (AVRational){ 1, 100 };      // GIF delays are in 1/100 s
    ret = avcodec_open2(enc, codec, NULL);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot open GIF encoder", ret);
        goto done;
    }
    avcodec_parameters_from_context(st->codecpar, enc);
    st->time_base = enc->time_base;

    ret = avio_open(&oc->pb, o->output_path, AVIO_FLAG_WRITE);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot write output file", ret);
        goto done;
    }
    file_opened = true;
    ret = avformat_write_header(oc, NULL);     // loops forever by default
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot write GIF header", ret);
        goto done;
    }
    header_written = true;

    frame->format = AV_PIX_FMT_PAL8;
    frame->width = out_w;
    frame->height = out_h;
    if (av_frame_get_buffer(frame, 0) < 0) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    uint32_t palette[256];
    if (color) {
        color_palette(palette, o->style.bg);
    } else {
        // Monochrome: entry i is i/255 of the way from background to text color,
        // so text coverage values can be used as palette indices directly.
        for (int i = 0; i < 256; i++) {
            uint32_t r = (uint32_t)((o->style.bg[0] * (255 - i) + o->style.fg[0] * i + 127) / 255);
            uint32_t g = (uint32_t)((o->style.bg[1] * (255 - i) + o->style.fg[1] * i + 127) / 255);
            uint32_t b = (uint32_t)((o->style.bg[2] * (255 - i) + o->style.fg[2] * i + 127) / 255);
            palette[i] = 0xFF000000u | (r << 16) | (g << 8) | b;
        }
    }

    const int bpp = color ? 3 : 1;
    render_buf = malloc((size_t)src.render_w * (size_t)src.render_h * bpp);
    if (scale) scaled = malloc((size_t)out_w * (size_t)out_h * bpp);
    if (render_buf == NULL || (scale && scaled == NULL)) {
        set_msg(msg, msg_size, "Out of memory", 0);
        goto done;
    }
    if (scale) {
        enum AVPixelFormat fmt = color ? AV_PIX_FMT_RGB24 : AV_PIX_FMT_GRAY8;
        sws = sws_getContext(src.render_w, src.render_h, fmt, out_w, out_h, fmt,
                             SWS_AREA, NULL, NULL, NULL);
        if (sws == NULL) {
            set_msg(msg, msg_size, "Cannot create pixel converter", 0);
            goto done;
        }
    }

    double fps = info->fps;
    double step = (o->gif_max_fps > 0 && o->gif_max_fps < fps) ? 1.0 / o->gif_max_fps : 0.0;
    double next_keep = 0.0;
    int frame_delay = (int)lround(100.0 / (step > 0 ? o->gif_max_fps : fps));
    if (frame_delay < 1) frame_delay = 1;
    int64_t last_pts = -1;

    progress_set_total(p, info->frame_count);
    VideoFrame vf;
    while ((ret = video_next_frame(src.video, &vf)) == 1) {
        if (cancelled(p)) {
            result = EXPORT_RESULT_CANCELLED;
            goto done;
        }
        progress_step(p);

        // Frame rate limit: keep only frames that reach the next time slot.
        if (step > 0) {
            if (vf.time + 1e-6 < next_keep) continue;
            while (next_keep <= vf.time + 1e-6) next_keep += step;
        }
        int64_t pts = llround(vf.time * 100.0);
        if (pts <= last_pts) continue;      // two frames in the same 1/100 s

        AsciiImage img = { vf.gray, vf.stride, vf.rgb, vf.rgb_stride, vf.width, vf.height };
        if (!ascii_convert(&img, &src.settings, &src.frame)) {
            set_msg(msg, msg_size, "Conversion failed", 0);
            goto done;
        }
        if (color) {
            render_frame_rgb(src.atlas, &src.frame, &o->style, render_buf, src.render_w * 3);
        } else {
            render_frame_coverage(src.atlas, &src.frame, render_buf, src.render_w);
        }

        if (av_frame_make_writable(frame) < 0) {
            set_msg(msg, msg_size, "Out of memory", 0);
            goto done;
        }
        const uint8_t *pixels = render_buf;
        int pstride = src.render_w * bpp;
        if (scale) {
            const uint8_t *in_planes[1] = { render_buf };
            const int in_strides[1] = { src.render_w * bpp };
            uint8_t *out_planes[1] = { scaled };
            const int out_strides[1] = { out_w * bpp };
            sws_scale(sws, in_planes, in_strides, 0, src.render_h, out_planes, out_strides);
            pixels = scaled;
            pstride = out_w * bpp;
        }

        for (int y = 0; y < out_h; y++) {
            const uint8_t *in = pixels + (size_t)y * (size_t)pstride;
            uint8_t *out = frame->data[0] + (size_t)y * (size_t)frame->linesize[0];
            if (!color) {
                memcpy(out, in, (size_t)out_w);
                continue;
            }
            for (int x = 0; x < out_w; x++, in += 3) {
                if (in[0] == o->style.bg[0] && in[1] == o->style.bg[1] && in[2] == o->style.bg[2]) {
                    out[x] = 252;
                } else {
                    out[x] = (uint8_t)(((in[0] * 5 + 127) / 255) * 42 + ((in[1] * 6 + 127) / 255) * 6 +
                                       ((in[2] * 5 + 127) / 255));
                }
            }
        }
        memcpy(frame->data[1], palette, sizeof(palette));

        frame->pts = pts;
        frame->duration = frame_delay;
        last_pts = pts;
        ret = encode_and_write(enc, frame, st, oc, pkt);
        if (ret < 0) {
            set_msg(msg, msg_size, "GIF encoding failed", ret);
            goto done;
        }
    }
    if (ret < 0) {
        set_msg(msg, msg_size, "Decoding failed part-way through the video", 0);
        goto done;
    }
    ret = encode_and_write(enc, NULL, st, oc, pkt);
    if (ret >= 0) ret = av_write_trailer(oc);
    if (ret < 0) {
        set_msg(msg, msg_size, "Cannot finish GIF file", ret);
        goto done;
    }
    header_written = false;
    snprintf(msg, msg_size, "Exported GIF (%dx%d)", out_w, out_h);
    result = EXPORT_RESULT_OK;

done:
    if (header_written) av_write_trailer(oc);
    sws_freeContext(sws);
    free(render_buf);
    free(scaled);
    av_frame_free(&frame);
    av_packet_free(&pkt);
    avcodec_free_context(&enc);
    if (oc) {
        if (file_opened) avio_closep(&oc->pb);
        avformat_free_context(oc);
    }
    source_close(&src);
    if (result != EXPORT_RESULT_OK && file_opened) remove(o->output_path);
    return result;
}

// ---------------------------------------------------------------- text exports

static ExportResult export_txt_frames(const ExportOptions *o, ExportProgress *p,
                                      char *msg, size_t msg_size)
{
    Source src;
    ExportResult result = EXPORT_RESULT_ERROR;
    if (!source_open(&src, o, false, msg, msg_size)) goto done;
    if (src.info->is_live) {
        set_msg(msg, msg_size, "Live camera input cannot be exported", 0);
        goto done;
    }
    if (mkdir(o->output_path, 0755) != 0 && errno != EEXIST) {
        snprintf(msg, msg_size, "Cannot create folder: %s", strerror(errno));
        goto done;
    }

    progress_set_total(p, src.info->frame_count);
    VideoFrame vf;
    int ret;
    int64_t count = 0;
    while ((ret = source_next(&src, &vf)) == 1) {
        if (cancelled(p)) {
            result = EXPORT_RESULT_CANCELLED;
            goto done;
        }
        char path[1200];
        snprintf(path, sizeof(path), "%s/frame_%06lld.txt", o->output_path, (long long)count + 1);
        FILE *f = fopen(path, "w");
        if (f == NULL) {
            snprintf(msg, msg_size, "Cannot write %s: %s", path, strerror(errno));
            goto done;
        }
        ascii_frame_print(&src.frame, f);
        bool ok = fclose(f) == 0;
        if (!ok) {
            snprintf(msg, msg_size, "Cannot write %s", path);
            goto done;
        }
        count++;
        progress_step(p);
    }
    if (ret < 0) {
        set_msg(msg, msg_size, "Decoding failed part-way through the video", 0);
        goto done;
    }
    snprintf(msg, msg_size, "Exported %lld text frames", (long long)count);
    result = EXPORT_RESULT_OK;
done:
    source_close(&src);
    return result;
}

#define FRAME_END "__ASCII_FRAME_END__"

static ExportResult export_terminal(const ExportOptions *o, ExportProgress *p,
                                    char *msg, size_t msg_size)
{
    Source src;
    ExportResult result = EXPORT_RESULT_ERROR;
    FILE *f = NULL;
    if (!source_open(&src, o, false, msg, msg_size)) goto done;
    if (src.info->is_live) {
        set_msg(msg, msg_size, "Live camera input cannot be exported", 0);
        goto done;
    }
    f = fopen(o->output_path, "w");
    if (f == NULL) {
        snprintf(msg, msg_size, "Cannot write file: %s", strerror(errno));
        goto done;
    }
    fprintf(f,
        "#!/bin/sh\n"
        "# ASCII animation made with ASCII Video Studio (%s).\n"
        "# Play it in a terminal window of at least %d x %d characters:\n"
        "#   sh \"%s\"\n"
        "printf '\\033[?25l\\033[2J'\n"
        "trap 'printf \"\\033[0m\\033[?25h\\n\"; exit' INT TERM\n"
        "f() { printf '\\033[H'; cat; sleep \"$1\"; }\n",
        src.info->filename, o->ascii.cols, o->ascii.rows + 1, o->output_path);

    progress_set_total(p, src.info->frame_count);
    // A frame is written once the next one's time is known, so each frame's
    // delay matches the source timing exactly.
    VideoFrame vf;
    int ret;
    bool have_prev = false;
    double prev_time = 0.0;
    char *prev_text = NULL;
    size_t prev_len = 0;
    int64_t count = 0;

    while ((ret = source_next(&src, &vf)) == 1 || have_prev) {
        if (cancelled(p)) {
            result = EXPORT_RESULT_CANCELLED;
            free(prev_text);
            goto done;
        }
        bool more = ret == 1;
        if (have_prev) {
            double delay = more ? vf.time - prev_time : 1.0 / src.info->fps;
            if (delay < 0.0) delay = 0.0;
            fprintf(f, "f %.4f <<'" FRAME_END "'\n", delay);
            fwrite(prev_text, 1, prev_len, f);
            fprintf(f, FRAME_END "\n");
            free(prev_text);
            prev_text = NULL;
            have_prev = false;
            count++;
            progress_step(p);
        }
        if (!more) break;

        // Render this frame's text into memory (open_memstream grows a buffer as needed).
        FILE *mem = open_memstream(&prev_text, &prev_len);
        if (mem == NULL) {
            set_msg(msg, msg_size, "Out of memory", 0);
            goto done;
        }
        ascii_frame_print_ansi(&src.frame, mem);
        fclose(mem);
        prev_time = vf.time;
        have_prev = true;
    }
    if (ret < 0) {
        set_msg(msg, msg_size, "Decoding failed part-way through the video", 0);
        goto done;
    }
    fprintf(f, "printf '\\033[0m\\033[?25h\\n'\n");
    if (fclose(f) != 0) {
        f = NULL;
        set_msg(msg, msg_size, "Cannot finish writing the file", 0);
        goto done;
    }
    f = NULL;
    chmod(o->output_path, 0755);
    snprintf(msg, msg_size, "Exported terminal animation (%lld frames)", (long long)count);
    result = EXPORT_RESULT_OK;
done:
    if (f) fclose(f);
    if (result != EXPORT_RESULT_OK) remove(o->output_path);
    source_close(&src);
    return result;
}

// ---------------------------------------------------------------- entry points

ExportResult export_run(const ExportOptions *opts, ExportProgress *progress,
                        char *message, size_t message_size)
{
    char scratch[512];
    if (message == NULL || message_size == 0) {
        message = scratch;
        message_size = sizeof(scratch);
    }
    message[0] = '\0';
    if (progress) {
        atomic_store(&progress->frames_done, 0);
        atomic_store(&progress->frames_total, 1);
    }

    ExportResult r;
    switch (opts->format) {
        case EXPORT_MP4:        r = export_mp4(opts, progress, message, message_size); break;
        case EXPORT_GIF:        r = export_gif(opts, progress, message, message_size); break;
        case EXPORT_TXT_FRAMES: r = export_txt_frames(opts, progress, message, message_size); break;
        case EXPORT_TERMINAL:   r = export_terminal(opts, progress, message, message_size); break;
        default:
            set_msg(message, message_size, "Unknown export format", 0);
            r = EXPORT_RESULT_ERROR;
    }
    if (r == EXPORT_RESULT_CANCELLED) set_msg(message, message_size, "Export cancelled", 0);
    return r;
}

void export_options_init(ExportOptions *o)
{
    memset(o, 0, sizeof(*o));
    o->format = EXPORT_MP4;
    o->ascii = ascii_default_settings();
    o->style = (RenderStyle){ { 230, 232, 236 }, { 12, 13, 17 }, false };
    snprintf(o->font_path, sizeof(o->font_path), "%s", RENDER_SYSTEM_MONO);
    o->font_size = 14;
    o->encoder = ENCODER_VIDEOTOOLBOX;
    o->quality = 0.75f;
    o->audio = true;
}

void export_options_set_paths(ExportOptions *o, const char *input, const char *output,
                              const char *font)
{
    if (input) snprintf(o->input_path, sizeof(o->input_path), "%s", input);
    if (output) snprintf(o->output_path, sizeof(o->output_path), "%s", output);
    if (font) snprintf(o->font_path, sizeof(o->font_path), "%s", font);
}

struct ExportJob {
    ExportOptions opts;
    ExportProgress progress;
    ExportResult result;        // valid once progress.finished is true
    char message[512];          // same
    pthread_t thread;
    bool running;               // thread started and not yet joined
};

static void *export_thread(void *arg)
{
    ExportJob *job = arg;
    job->result = export_run(&job->opts, &job->progress, job->message, sizeof(job->message));
    // Written last: once `finished` is seen, result and message are complete.
    atomic_store(&job->progress.finished, true);
    return NULL;
}

ExportJob *export_job_create(void)
{
    return calloc(1, sizeof(ExportJob));
}

bool export_job_start(ExportJob *job, const ExportOptions *opts)
{
    if (job->running) return false;
    job->opts = *opts;
    job->result = EXPORT_RESULT_ERROR;
    job->message[0] = '\0';
    atomic_store(&job->progress.frames_done, 0);
    atomic_store(&job->progress.frames_total, 1);
    atomic_store(&job->progress.cancel, false);
    atomic_store(&job->progress.finished, false);
    if (pthread_create(&job->thread, NULL, export_thread, job) != 0) {
        snprintf(job->message, sizeof(job->message), "Cannot start export thread");
        return false;
    }
    job->running = true;
    return true;
}

void export_job_cancel(ExportJob *job)
{
    atomic_store(&job->progress.cancel, true);
}

bool export_job_running(ExportJob *job)
{
    if (!job->running) return false;
    if (!atomic_load(&job->progress.finished)) return true;
    pthread_join(job->thread, NULL);
    job->running = false;
    return false;
}

int64_t export_job_frames_done(const ExportJob *job)
{
    return atomic_load(&job->progress.frames_done);
}

int64_t export_job_frames_total(const ExportJob *job)
{
    return atomic_load(&job->progress.frames_total);
}

ExportResult export_job_result(const ExportJob *job)
{
    return job->result;
}

const char *export_job_message(const ExportJob *job)
{
    return job->message;
}

void export_job_destroy(ExportJob *job)
{
    if (job == NULL) return;
    if (job->running) {
        export_job_cancel(job);
        pthread_join(job->thread, NULL);
    }
    free(job);
}
