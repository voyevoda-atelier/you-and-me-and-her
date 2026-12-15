// Video decoding (FFmpeg): the game's movies are WMV files (WMV3 video, WMA
// audio). Only portable FFmpeg calls are used, so that the same code runs on
// Android. The picture is converted to RGBA for a texture; the sound track is
// played by the mixer (audio.h) from the same data.
#pragma once

#include <cstdint>
#include <memory>
#include <vector>

#include "npk.h"

namespace diesel {

class VideoDecoder {
public:
    VideoDecoder();
    ~VideoDecoder();
    VideoDecoder(const VideoDecoder&) = delete;
    VideoDecoder& operator=(const VideoDecoder&) = delete;

    bool open(std::shared_ptr<DataStream> data);  // the file, read as it plays
    int width() const;
    int height() const;
    int64_t duration_ms() const;
    bool has_audio() const;  // the file also holds a sound track

    // Decodes up to `ms` (time from the start of the movie) and, when the
    // picture changed, writes the last frame shown at that time to `rgba`
    // (width x height x 4). Returns true when `rgba` was updated.
    bool advance_to(int64_t ms, std::vector<uint8_t>& rgba);
    // True once every frame has been decoded and shown.
    bool ended() const;
    // Restarts at `ms` (0: the beginning).
    void seek(int64_t ms);

private:
    struct Impl;
    std::unique_ptr<Impl> d_;
};

}  // namespace diesel
