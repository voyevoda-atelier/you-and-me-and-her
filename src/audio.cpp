#include "audio.h"
#include "ffcompat.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
#include <libavutil/channel_layout.h>
#include <libavutil/opt.h>
#include <libswresample/swresample.h>
}

namespace diesel {

namespace {

// In-memory reader for FFmpeg.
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

struct Decoder {
    MemIO io;
    AVIOContext* avio = nullptr;
    AVFormatContext* fmt = nullptr;
    AVCodecContext* codec = nullptr;
    SwrContext* swr = nullptr;
    AVPacket* pkt = nullptr;
    AVFrame* frame = nullptr;
    int stream = -1;
    bool eof = false;

    ~Decoder() {
        av_frame_free(&frame);
        av_packet_free(&pkt);
        swr_free(&swr);
        avcodec_free_context(&codec);
        if (fmt) avformat_close_input(&fmt);
        if (avio) {
            ff_free_avio(&avio);
        }
    }

    bool open(std::shared_ptr<DataStream> data) {
        if (!data) return false;
        io.data = std::move(data);
        auto* buf = static_cast<uint8_t*>(av_malloc(32768));
        ff_register_once();
        avio = avio_alloc_context(buf, 32768, 0, &io, mem_read, nullptr, mem_seek);
        fmt = avformat_alloc_context();
        fmt->pb = avio;
        if (avformat_open_input(&fmt, nullptr, nullptr, nullptr) < 0) {
            fmt = nullptr;
            return false;
        }
        if (avformat_find_stream_info(fmt, nullptr) < 0) return false;
        stream = av_find_best_stream(fmt, AVMEDIA_TYPE_AUDIO, -1, -1, nullptr, 0);
        if (stream < 0) return false;
        const AVCodecParameters* par = fmt->streams[stream]->codecpar;
        const AVCodec* dec = avcodec_find_decoder(par->codec_id);
        if (!dec) return false;
        codec = avcodec_alloc_context3(dec);
        avcodec_parameters_to_context(codec, par);
        if (ff_open_codec(codec, dec) < 0) return false;
#if LIBAVUTIL_VERSION_MAJOR >= 57
        AVChannelLayout stereo = AV_CHANNEL_LAYOUT_STEREO;
        if (swr_alloc_set_opts2(&swr, &stereo, AV_SAMPLE_FMT_FLT, kAudioRate, &codec->ch_layout,
                                codec->sample_fmt, codec->sample_rate, 0, nullptr) < 0 ||
            swr_init(swr) < 0)
            return false;
#else
        int64_t in_layout = codec->channel_layout ? int64_t(codec->channel_layout)
                                                  : av_get_default_channel_layout(codec->channels);
        swr = swr_alloc_set_opts(nullptr, AV_CH_LAYOUT_STEREO, AV_SAMPLE_FMT_FLT, kAudioRate, in_layout,
                                 codec->sample_fmt, codec->sample_rate, 0, nullptr);
        if (!swr || swr_init(swr) < 0) return false;
#endif
        pkt = av_packet_alloc();
        frame = av_frame_alloc();
        return true;
    }

    int64_t length_ms() const {
        if (!fmt || stream < 0) return 0;
        const AVStream* st = fmt->streams[stream];
        if (st->duration > 0) return av_rescale_q(st->duration, st->time_base, AVRational{1, 1000});
        return fmt->duration > 0 ? fmt->duration / 1000 : 0;
    }

    // Appends decoded stereo frames to `out`; false at the end of the stream.
    bool decode_some(std::vector<float>& out) {
        while (!eof) {
            int r = avcodec_receive_frame(codec, frame);
            if (r == 0) {
                int max = swr_get_out_samples(swr, frame->nb_samples);
                size_t at = out.size();
                out.resize(at + size_t(max) * 2);
                uint8_t* dst = reinterpret_cast<uint8_t*>(out.data() + at);
                int n = swr_convert(swr, &dst, max, (const uint8_t**)frame->extended_data, frame->nb_samples);
                out.resize(at + size_t(std::max(n, 0)) * 2);
                av_frame_unref(frame);
                return true;
            }
            if (r != AVERROR(EAGAIN)) {
                eof = true;
                break;
            }
            r = av_read_frame(fmt, pkt);
            if (r < 0) {
                avcodec_send_packet(codec, nullptr);  // drain
                continue;
            }
            if (pkt->stream_index == stream) avcodec_send_packet(codec, pkt);
            av_packet_unref(pkt);
        }
        return false;
    }

    void rewind() {
        av_seek_frame(fmt, stream, 0, AVSEEK_FLAG_BACKWARD);
        avcodec_flush_buffers(codec);
        swr_init(swr);
        eof = false;
    }
};

}  // namespace

struct Voice {
    std::string name;
    Decoder dec;
    std::vector<float> buf;  // decoded, not yet mixed (interleaved stereo)
    size_t buf_pos = 0;
    int64_t played = 0;      // frames since the start of the sound (for loops)
    int loops = 1, loop_count = 0;
    int64_t loop_start = 0, loop_end = 0;
    int64_t skip = 0;        // frames to drop (seek / loop start)
    double frac = 0;         // position between two frames when the rate is not 1
    VoiceControl ctl;
    float cur_volume = -1;   // smoothed
    bool done = false;
    int64_t length = -1;     // frames, for audio_advance (-1: not known yet)
};

namespace {

std::mutex g_mutex;
std::vector<std::shared_ptr<Voice>> g_voices;
std::atomic<bool> g_muted{false};

// Refills a voice's buffer; handles loops. Called with the mutex held.
bool refill(Voice& v) {
    if (v.buf_pos >= v.buf.size()) {
        v.buf.clear();
        v.buf_pos = 0;
    }
    int empty_rewinds = 0;
    while (v.buf.size() - v.buf_pos < 4096) {
        size_t before = v.buf.size();
        if (!v.dec.decode_some(v.buf)) {
            ++v.loop_count;
            if (v.loops > 0 && v.loop_count >= v.loops) return v.buf.size() > v.buf_pos;
            if (++empty_rewinds > 2) return v.buf.size() > v.buf_pos;  // nothing to decode
            v.dec.rewind();
            v.skip = v.loop_start;
            v.played = 0;
        } else if (v.buf.size() > before) {
            empty_rewinds = 0;
        }
        // Drop frames before the requested position.
        while (v.skip > 0 && v.buf.size() > v.buf_pos) {
            int64_t avail = int64_t(v.buf.size() - v.buf_pos) / 2;
            int64_t n = std::min(avail, v.skip);
            v.buf_pos += size_t(n) * 2;
            v.skip -= n;
            v.played += n;
        }
    }
    return true;
}

}  // namespace

std::shared_ptr<Voice> audio_play(std::shared_ptr<const Bytes> data, int loops, int64_t loop_start,
                                  int64_t loop_end, int64_t start_ms, const std::string& name) {
    return audio_play(data ? memory_stream(std::move(data)) : nullptr, loops, loop_start, loop_end, start_ms, name);
}

std::shared_ptr<Voice> audio_play(std::shared_ptr<DataStream> data, int loops, int64_t loop_start,
                                  int64_t loop_end, int64_t start_ms, const std::string& name) {
    auto v = std::make_shared<Voice>();
    v->name = name;
    if (!data || !v->dec.open(std::move(data))) {
        fprintf(stderr, "[audio] cannot decode %s\n", name.c_str());
        return nullptr;
    }
    static const bool log = getenv("DIESEL_LOG_AUDIO") != nullptr;
    if (log) fprintf(stdout, "[audio] play %s loops=%d loop=%lld..%lld from=%lldms\n", name.c_str(), loops,
                     (long long)loop_start, (long long)loop_end, (long long)start_ms);
    v->loops = loops;
    v->loop_start = std::max<int64_t>(0, loop_start);
    v->loop_end = loop_end;
    v->skip = start_ms > 0 ? start_ms * kAudioRate / 1000 : 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    g_voices.push_back(v);
    return v;
}

void audio_set_loop(const std::shared_ptr<Voice>& v, int loops, int64_t loop_start, int64_t loop_end) {
    if (!v) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    v->loops = loops;
    v->loop_start = std::max<int64_t>(0, loop_start);
    v->loop_end = loop_end;
    // One more pass at most: the current one ends the sound when loops is 1.
    if (v->loops > 0 && v->loop_count >= v->loops) v->loop_count = v->loops - 1;
}

void audio_stop(const std::shared_ptr<Voice>& v) {
    if (!v) return;
    static const bool log = getenv("DIESEL_LOG_AUDIO") != nullptr;
    if (log && !v->done) fprintf(stdout, "[audio] stop %s\n", v->name.c_str());
    std::lock_guard<std::mutex> lock(g_mutex);
    v->done = true;
    g_voices.erase(std::remove(g_voices.begin(), g_voices.end(), v), g_voices.end());
}

bool audio_playing(const std::shared_ptr<Voice>& v) {
    if (!v) return false;
    std::lock_guard<std::mutex> lock(g_mutex);
    return !v->done;
}

void audio_control(const std::shared_ptr<Voice>& v, const VoiceControl& c) {
    if (!v) return;
    std::lock_guard<std::mutex> lock(g_mutex);
    v->ctl = c;
}

int64_t audio_position_ms(const std::shared_ptr<Voice>& v) {
    if (!v) return 0;
    std::lock_guard<std::mutex> lock(g_mutex);
    return v->played * 1000 / kAudioRate;
}

int64_t audio_length_ms(const Bytes& data) {
    Decoder d;
    auto copy = std::make_shared<Bytes>(data);
    return d.open(memory_stream(copy)) ? d.length_ms() : 0;
}

void audio_set_muted(bool m) { g_muted = m; }

void audio_advance(int frames) {
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto it = g_voices.begin(); it != g_voices.end();) {
        Voice& v = **it;
        if (v.ctl.paused) {
            ++it;
            continue;
        }
        if (v.length < 0) v.length = v.dec.length_ms() * kAudioRate / 1000;
        int64_t end = v.loop_end > 0 ? std::min(v.loop_end, v.length) : v.length;
        int64_t step = int64_t(double(frames) * std::clamp(v.ctl.rate, 0.05f, 8.f));
        v.played += step + v.skip;
        v.skip = 0;
        bool alive = true;
        while (end > v.loop_start && v.played >= end) {  // end of the sound or of a loop
            ++v.loop_count;
            if (v.loops > 0 && v.loop_count >= v.loops) {
                alive = false;
                break;
            }
            v.played = v.loop_start + (v.played - end);
        }
        if (end <= 0) alive = false;  // length unknown: treat as already played
        if (!alive) {
            v.done = true;
            it = g_voices.erase(it);
        } else {
            ++it;
        }
    }
}

void audio_mix(float* out, int frames) {
    std::fill(out, out + size_t(frames) * 2, 0.f);
    std::lock_guard<std::mutex> lock(g_mutex);
    for (auto it = g_voices.begin(); it != g_voices.end();) {
        Voice& v = **it;
        if (v.ctl.paused) {
            ++it;
            continue;
        }
        float target = std::clamp(v.ctl.volume, 0.f, 1.f);
        if (v.cur_volume < 0) v.cur_volume = target;
        float step = (target - v.cur_volume) / float(frames);
        float pan = std::clamp(v.ctl.pan, -1.f, 1.f);
        const float rate = std::clamp(v.ctl.rate, 0.05f, 8.f);
        float gl = pan > 0 ? 1.f - pan : 1.f, gr = pan < 0 ? 1.f + pan : 1.f;
        int i = 0;
        bool alive = true;
        while (i < frames) {
            if (v.buf_pos >= v.buf.size() && !refill(v)) {
                alive = false;
                break;
            }
            if (v.buf_pos >= v.buf.size()) continue;
            int64_t avail = int64_t(v.buf.size() - v.buf_pos) / 2;
            int64_t n = rate == 1.f ? std::min<int64_t>(frames - i, avail) : avail;
            if (v.loop_end > 0 && v.played + n > v.loop_end) {
                n = std::max<int64_t>(0, v.loop_end - v.played);
                if (n == 0) {  // end of the loop segment
                    ++v.loop_count;
                    if (v.loops > 0 && v.loop_count >= v.loops) {
                        alive = false;
                        break;
                    }
                    v.dec.rewind();
                    v.buf.clear();
                    v.buf_pos = 0;
                    v.skip = v.loop_start;
                    v.played = 0;
                    continue;
                }
            }
            const float* src = v.buf.data() + v.buf_pos;
            if (rate != 1.f) {
                // Other speed: linear interpolation between consecutive frames.
                int64_t used = 0;
                while (i < frames && used + 1 < n) {
                    const float* a = src + used * 2;
                    float t = float(v.frac);
                    v.cur_volume += step;
                    out[i * 2] += (a[0] + (a[2] - a[0]) * t) * v.cur_volume * gl;
                    out[i * 2 + 1] += (a[1] + (a[3] - a[1]) * t) * v.cur_volume * gr;
                    ++i;
                    v.frac += rate;
                    int64_t adv = int64_t(v.frac);
                    v.frac -= double(adv);
                    used += adv;
                }
                if (used + 1 >= n && i < frames) used = n;  // last frame of the buffer
                used = std::min(used, n);
                v.buf_pos += size_t(used) * 2;
                v.played += used;
                continue;
            }
            for (int64_t k = 0; k < n; ++k, ++i) {
                v.cur_volume += step;
                out[i * 2] += src[k * 2] * v.cur_volume * gl;
                out[i * 2 + 1] += src[k * 2 + 1] * v.cur_volume * gr;
            }
            v.buf_pos += size_t(n) * 2;
            v.played += n;
        }
        v.cur_volume = target;
        if (!alive) {
            v.done = true;
            it = g_voices.erase(it);
        } else {
            ++it;
        }
    }
    if (g_muted) std::fill(out, out + size_t(frames) * 2, 0.f);
    for (int i = 0; i < frames * 2; ++i) out[i] = std::clamp(out[i], -1.f, 1.f);
}

}  // namespace diesel
