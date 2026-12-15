#include "video.h"
#include "ffcompat.h"

#include <algorithm>
#include <cstdio>
#include <cstring>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/imgutils.h>
#include <libswscale/swscale.h>
}

namespace diesel {

namespace {

struct MemIO {
    std::shared_ptr<DataStream> data;
    int64_t pos = 0;
};

int mem_read(void* opaque, uint8_t* buf, int size) {
    auto* m = static_cast<MemIO*>(opaque);
    int64_t n = m->data->read_at(m->pos, buf, size);
    if (n < 0) return AVERROR(EIO);
    if (n == 0) return AVERROR_EOF;
    m->pos += n;
    return int(n);
}

int64_t mem_seek(void* opaque, int64_t off, int whence) {
    auto* m = static_cast<MemIO*>(opaque);
    int64_t size = m->data->size();
    if (whence == AVSEEK_SIZE) return size;
    whence &= ~AVSEEK_FORCE;
    int64_t p = whence == SEEK_SET ? off : whence == SEEK_CUR ? m->pos + off : size + off;
    if (p < 0 || p > size) return -1;
    m->pos = p;
    return p;
}

}  // namespace

struct VideoDecoder::Impl {
    MemIO io;
    AVIOContext* avio = nullptr;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwsContext* sws = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;    // decoded, not shown yet when `pending`
    int stream = -1;
    AVRational tb{1, 1000};
    int64_t start_pts = 0;
    bool pending = false;
    int64_t pending_ms = 0;
    bool input_done = false;     // no more packets
    bool decoder_done = false;   // no more frames
    int w = 0, h = 0;
    bool audio = false;

    ~Impl() {
        sws_freeContext(sws);
        av_frame_free(&frame);
        av_packet_free(&pkt);
        avcodec_free_context(&codec);
        if (fmt) avformat_close_input(&fmt);
        if (avio) {
            ff_free_avio(&avio);
        }
    }

    // Reads the next decoded frame into `frame`; false at the end.
    bool next_frame() {
        while (!decoder_done) {
            int r = avcodec_receive_frame(codec, frame);
            if (r == 0) {
                int64_t pts = frame->best_effort_timestamp;
                if (pts == AV_NOPTS_VALUE) pts = frame->pts;
                if (pts == AV_NOPTS_VALUE) pts = start_pts;
                pending_ms = av_rescale_q(pts - start_pts, tb, AVRational{1, 1000});
                pending = true;
                return true;
            }
            if (r != AVERROR(EAGAIN)) {
                decoder_done = true;
                break;
            }
            if (input_done) {
                decoder_done = true;
                break;
            }
            r = av_read_frame(fmt, pkt);
            if (r < 0) {
                input_done = true;
                avcodec_send_packet(codec, nullptr);  // drain
                // The decoder then returns the frames it still holds, then EOF.
                decoder_done = false;
                continue;
            }
            if (pkt->stream_index == stream) avcodec_send_packet(codec, pkt);
            av_packet_unref(pkt);
        }
        return false;
    }

    void convert(std::vector<uint8_t>& rgba) {
        sws = sws_getCachedContext(sws, frame->width, frame->height, AVPixelFormat(frame->format), w, h,
                                   AV_PIX_FMT_RGBA, SWS_BILINEAR, nullptr, nullptr, nullptr);
        rgba.resize(size_t(w) * size_t(h) * 4);
        uint8_t* dst[4] = {rgba.data(), nullptr, nullptr, nullptr};
        int stride[4] = {w * 4, 0, 0, 0};
        if (sws) sws_scale(sws, frame->data, frame->linesize, 0, frame->height, dst, stride);
    }
};

VideoDecoder::VideoDecoder() : d_(std::make_unique<Impl>()) {}
VideoDecoder::~VideoDecoder() = default;

bool VideoDecoder::open(std::shared_ptr<DataStream> data) {
    Impl& d = *d_;
    if (!data) return false;
    d.io.data = std::move(data);
    auto* buf = static_cast<uint8_t*>(av_malloc(65536));
    ff_register_once();
    d.avio = avio_alloc_context(buf, 65536, 0, &d.io, mem_read, nullptr, mem_seek);
    d.fmt = avformat_alloc_context();
    d.fmt->pb = d.avio;
    if (avformat_open_input(&d.fmt, nullptr, nullptr, nullptr) < 0) {
        d.fmt = nullptr;
        return false;
    }
    if (avformat_find_stream_info(d.fmt, nullptr) < 0) return false;
    d.stream = av_find_best_stream(d.fmt, AVMEDIA_TYPE_VIDEO, -1, -1, nullptr, 0);
    if (d.stream < 0) return false;
    d.audio = av_find_best_stream(d.fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0) >= 0;
    // Only the picture is decoded here: the other streams are skipped.
    for (unsigned i = 0; i < d.fmt->nb_streams; ++i)
        if (int(i) != d.stream) d.fmt->streams[i]->discard = AVDISCARD_ALL;
    AVStream* st = d.fmt->streams[d.stream];
    d.tb = st->time_base;
    d.start_pts = st->start_time != AV_NOPTS_VALUE ? st->start_time : 0;
    const AVCodec* dec = avcodec_find_decoder(st->codecpar->codec_id);
    if (!dec) return false;
    d.codec = avcodec_alloc_context3(dec);
    avcodec_parameters_to_context(d.codec, st->codecpar);
    // One thread: with frame threading the WMV3 decoder hands back pictures
    // stamped with the time of later packets (about one frame per thread late).
    d.codec->thread_count = 1;
    if (ff_open_codec(d.codec, dec) < 0) return false;
    d.w = d.codec->width;
    d.h = d.codec->height;
    d.pkt = av_packet_alloc();
    d.frame = av_frame_alloc();
    return d.w > 0 && d.h > 0;
}

int VideoDecoder::width() const { return d_->w; }
int VideoDecoder::height() const { return d_->h; }
bool VideoDecoder::has_audio() const { return d_->audio; }

int64_t VideoDecoder::duration_ms() const {
    const Impl& d = *d_;
    if (!d.fmt || d.stream < 0) return 0;
    const AVStream* st = d.fmt->streams[d.stream];
    if (st->duration > 0) return av_rescale_q(st->duration, st->time_base, AVRational{1, 1000});
    return d.fmt->duration > 0 ? d.fmt->duration / 1000 : 0;
}

bool VideoDecoder::advance_to(int64_t ms, std::vector<uint8_t>& rgba) {
    Impl& d = *d_;
    if (!d.codec) return false;
    bool shown = false;
    for (;;) {
        if (!d.pending && !d.next_frame()) break;
        if (d.pending_ms > ms) break;
        // This frame is due; the latest due one wins (frames are skipped
        // when the game runs slower than the movie).
        d.pending = false;
        // Peek: convert only when the following frame is not due as well.
        AVFrame* keep = av_frame_clone(d.frame);
        av_frame_unref(d.frame);
        bool more = d.next_frame();
        if (!more || d.pending_ms > ms) {
            std::swap(keep, d.frame);  // d.frame = due frame, keep = next one
            d.convert(rgba);
            shown = true;
            std::swap(keep, d.frame);
            av_frame_free(&keep);
            if (!more) break;
            break;
        }
        av_frame_free(&keep);
    }
    return shown;
}

bool VideoDecoder::ended() const { return d_->decoder_done && !d_->pending; }

void VideoDecoder::seek(int64_t ms) {
    Impl& d = *d_;
    if (!d.codec) return;
    int64_t ts = d.start_pts + av_rescale_q(ms, AVRational{1, 1000}, d.tb);
    av_seek_frame(d.fmt, d.stream, ts, AVSEEK_FLAG_BACKWARD);
    avcodec_flush_buffers(d.codec);
    d.pending = false;
    d.input_done = false;
    d.decoder_done = false;
}

}  // namespace diesel
