// Small bridges so that the same code builds against current FFmpeg (desktop)
// and the older FFmpeg 3.3 used by the first Android builds.
#pragma once

extern "C" {
#include <libavcodec/avcodec.h>
#include <libavformat/avformat.h>
}

namespace diesel {

// FFmpeg before 4.0 needs its formats and codecs registered once.
inline void ff_register_once() {
#if LIBAVFORMAT_VERSION_MAJOR < 58
    static bool done = (av_register_all(), true);
    (void)done;
#endif
}

inline int ff_open_codec(AVCodecContext* c, const AVCodec* dec) {
#if LIBAVCODEC_VERSION_MAJOR < 59
    return avcodec_open2(c, const_cast<AVCodec*>(dec), nullptr);
#else
    return avcodec_open2(c, dec, nullptr);
#endif
}

inline void ff_free_avio(AVIOContext** avio) {
    if (!*avio) return;
    av_freep(&(*avio)->buffer);
#if LIBAVFORMAT_VERSION_INT < AV_VERSION_INT(57, 80, 100)
    av_freep(avio);
#else
    avio_context_free(avio);
#endif
}

}  // namespace diesel
