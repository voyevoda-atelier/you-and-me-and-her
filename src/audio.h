// Sound playback: decoding (FFmpeg) and mixing, 48 kHz stereo float.
//
// The platform layer pulls samples with audio_mix() from its audio thread.
// Script-side volumes (per sound, per sound type, per group) are animated on
// the main thread and read by the mixer.
#pragma once

#include <cstdint>
#include <memory>
#include <string>
#include <vector>

#include "npk.h"

namespace diesel {

constexpr int kAudioRate = 48000;

struct Voice;  // a playing sound (decoder + state), owned by the mixer

struct VoiceControl {
    float volume = 1;   // sound volume x type x groups, set each frame
    float pan = 0;      // -1 left .. 1 right
    float rate = 1;     // playback speed (setFrequency: 1 = original pitch)
    bool paused = false;
};

// Starts decoding `data` (an Ogg/whatever FFmpeg reads). `loops`: number of
// plays, 0 or less = forever (the scripts pass -1); loop_start/loop_end in
// output frames (kAudioRate per second; 0, 0 = whole sound).
std::shared_ptr<Voice> audio_play(std::shared_ptr<DataStream> data, int loops, int64_t loop_start,
                                  int64_t loop_end, int64_t start_ms, const std::string& name);
std::shared_ptr<Voice> audio_play(std::shared_ptr<const Bytes> data, int loops, int64_t loop_start,
                                  int64_t loop_end, int64_t start_ms, const std::string& name);
void audio_stop(const std::shared_ptr<Voice>& v);
// Changes the loop of a playing voice (same units as audio_play); the passes
// already played count.
void audio_set_loop(const std::shared_ptr<Voice>& v, int loops, int64_t loop_start, int64_t loop_end);
bool audio_playing(const std::shared_ptr<Voice>& v);
void audio_control(const std::shared_ptr<Voice>& v, const VoiceControl& c);
int64_t audio_position_ms(const std::shared_ptr<Voice>& v);
// Length in ms without playing (probes the stream).
int64_t audio_length_ms(const Bytes& data);

// Called by the platform's audio thread: fills `frames` stereo frames.
void audio_mix(float* out, int frames);
void audio_set_muted(bool m);
// Silent runs timed by frame count (hidden window): moves every voice forward by
// `frames` without decoding, so that sounds end on the game's clock.
void audio_advance(int frames);

}  // namespace diesel
