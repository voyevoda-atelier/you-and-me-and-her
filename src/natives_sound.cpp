// SQSound and the sound volumes of SQApp (per type and per group).
//
// Volumes are animated like everything else (Action1D, milliseconds); the
// mixer receives sound volume x type volume x group volumes every frame.
#include <algorithm>
#include <map>
#include <set>
#include <string>

#include "action.h"
#include "audio.h"
#include "bind.h"
#include "natives.h"
#include "script.h"

namespace diesel {

namespace {

constexpr int kTypeAll = 99;  // SOUND_TYPE_ALL

struct Mix {
    std::map<int, std::unique_ptr<Action1D>> types;
    std::map<std::string, std::unique_ptr<Action1D>> groups;
    Action1D& type(int t) {
        auto& a = types[t];
        if (!a) {
            a = std::make_unique<Action1D>();
            a->set(1, 1, 0, 0);
        }
        return *a;
    }
    Action1D& group(const std::string& g) {
        auto& a = groups[g];
        if (!a) {
            a = std::make_unique<Action1D>();
            a->set(1, 1, 0, 0);
        }
        return *a;
    }
};

Mix& mix() {
    static Mix m;
    return m;
}

std::map<std::string, std::weak_ptr<const Bytes>>& sound_cache() {
    static std::map<std::string, std::weak_ptr<const Bytes>> c;
    return c;
}

struct SoundObj {
    std::string name, file;
    std::shared_ptr<const Bytes> data;
    int type = 1;
    int loops = 1;
    int64_t loop_start = 0, loop_end = 0;
    int64_t seek_ms = 0;
    Action1D volume, pan, fader;  // fader: play/stop fades
    Action1D frequency;           // playback speed, 1 = original
    float fadein_time = 0, fadeout_time = 0;
    int fadein_tempo = 0, fadeout_tempo = 0;
    std::vector<std::string> groups;
    std::shared_ptr<Voice> voice;
    bool paused = false, stopping = false;

    explicit SoundObj(HSQUIRRELVM v) : name(args(v, 2)) {
        volume.set(1, 1, 0, 0);
        fader.set(1, 1, 0, 0);
        frequency.set(1, 1, 0, 0);
        all().insert(this);
    }
    ~SoundObj() {
        audio_stop(voice);
        all().erase(this);
    }
    static std::set<SoundObj*>& all() {
        static std::set<SoundObj*> a;
        return a;
    }

    float effective_volume() {
        float v = volume.now * fader.now * mix().type(type).now * mix().type(kTypeAll).now;
        for (const std::string& g : groups) v *= mix().group(g).now;
        return v;
    }
};

SoundObj& SO(HSQUIRRELVM v) { return *self<SoundObj>(v); }

SQInteger snd_create(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    audio_stop(s.voice);
    s.voice.reset();
    std::string file = args(v, 2);
    Vfs& vfs = host_of(v)->vfs();
    if (!vfs.exists(file) && vfs.exists(file + ".ogg")) file += ".ogg";
    std::string key = normalize_path(file);
    auto cached = sound_cache()[key].lock();
    if (!cached) {
        auto b = std::make_shared<Bytes>();
        if (!vfs.read(file, *b)) {
            fprintf(stderr, "[sound] missing %s\n", file.c_str());
            return ret(v, -1);
        }
        cached = b;
        sound_cache()[key] = cached;
    }
    s.file = file;
    s.data = cached;
    return ret(v, 0);
}

SQInteger snd_setType(HSQUIRRELVM v) { SO(v).type = argi(v, 2); return 0; }

// setLoop(count, start, end): number of passes, negative = forever; start/end
// of the looped part in milliseconds (0, 0 = whole sound). The milliseconds are
// deduced from the values the scripts pass: the music's loop ends always fall
// inside the track (ttb10: 12000..60000 for 66.4 s; tts_op_loop: 116018..173967
// for 285.6 s); as samples they would loop a second or two. CNutSound.setLoop(1)
// asks for a loop and passes -1; voices call SetLoop(name, 0) after starting,
// which must not make them loop when a save restarts them, so 0 counts as a
// single pass. A sound already playing takes the change at once: the end roll
// calls SetLoop(music, false) so that the song ends after its current pass, then
// reads getRemainTime.
SQInteger snd_setLoop(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    int n = argi(v, 2, 1);
    s.loops = n < 0 ? -1 : std::max(n, 1);
    s.loop_start = int64_t(argi(v, 3, 0)) * kAudioRate / 1000;
    s.loop_end = int64_t(argi(v, 4, 0)) * kAudioRate / 1000;
    audio_set_loop(s.voice, s.loops, s.loop_start, s.loop_end);
    return 0;
}

SQInteger snd_play(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    audio_stop(s.voice);
    s.voice = audio_play(s.data, s.loops, s.loop_start, s.loop_end, s.seek_ms, s.file);
    s.seek_ms = 0;
    s.paused = false;
    s.stopping = false;
    if (s.fadein_time > 0) s.fader.set(0, 1, s.fadein_time, s.fadein_tempo);
    else s.fader.set(1, 1, 0, 0);
    VoiceControl c;
    c.volume = s.effective_volume();
    c.pan = s.pan.now;
    c.rate = s.frequency.now;
    audio_control(s.voice, c);
    return 0;
}

SQInteger snd_stop(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    if (s.voice && s.fadeout_time > 0 && !s.paused) {
        s.fader.set(s.fader.now, 0, s.fadeout_time, s.fadeout_tempo);
        s.stopping = true;
    } else {
        audio_stop(s.voice);
        s.voice.reset();
    }
    return 0;
}

SQInteger snd_pause(HSQUIRRELVM v) { SO(v).paused = true; return 0; }
SQInteger snd_onResume(HSQUIRRELVM v) { SO(v).paused = false; return 0; }
SQInteger snd_isPlaying(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    // A paused sound still counts as playing: the save code stores both flags
    // and, on load, plays the sound then pauses it again.
    // A sound faded out to volume 0 counts as stopped: scenes fade a looping
    // music out (SetVolumeEX(name, time, 0), which also clears Route.bgm) and then
    // wait for it with WaitPlay; without this the wait never ends. Assumed from the
    // scripts (scene d4202), not checked in the original executable. The voice
    // keeps running, silent, in case the volume comes back.
    bool faded_out = !s.volume.active && s.volume.time > 0 && s.volume.dst <= 0;
    return retb(v, !faded_out && audio_playing(s.voice));
}
SQInteger snd_isPaused(HSQUIRRELVM v) { return retb(v, SO(v).paused); }

SQInteger snd_setVolume(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    s.volume.set(s.volume.now, argf(v, 2), argf(v, 3), argi(v, 4));
    return 0;
}
SQInteger snd_getVolume(HSQUIRRELVM v) { return ret(v, SO(v).volume.now); }

SQInteger snd_setPan(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    s.pan.set(s.pan.now, argf(v, 2), argf(v, 3), argi(v, 4));
    return 0;
}
SQInteger snd_getPan(HSQUIRRELVM v) { return ret(v, SO(v).pan.now); }

// setFrequency(dst, time, tempo): playback speed (the scripts pass thousandths
// divided by 1000, so 1 is the original pitch).
SQInteger snd_setFrequency(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    float dst = argf(v, 2, 1);
    s.frequency.set(argc(v) >= 2 ? s.frequency.now : dst, dst, argf(v, 3), argi(v, 4));
    return 0;
}
SQInteger snd_getFrequency(HSQUIRRELVM v) { return ret(v, SO(v).frequency.now); }

// Elapsed time of the volume / pan / frequency actions (saved and restored).
SQInteger snd_getVolumeTimer(HSQUIRRELVM v) { return ret(v, SO(v).volume.timer); }
SQInteger snd_setVolumeTimer(HSQUIRRELVM v) { SO(v).volume.set_timer(argf(v, 2)); return 0; }
SQInteger snd_getPanTimer(HSQUIRRELVM v) { return ret(v, SO(v).pan.timer); }
SQInteger snd_setPanTimer(HSQUIRRELVM v) { SO(v).pan.set_timer(argf(v, 2)); return 0; }
SQInteger snd_getFrequencyTimer(HSQUIRRELVM v) { return ret(v, SO(v).frequency.timer); }
SQInteger snd_setFrequencyTimer(HSQUIRRELVM v) { SO(v).frequency.set_timer(argf(v, 2)); return 0; }

SQInteger snd_getTotalTime(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    return ret(v, s.data ? int(audio_length_ms(*s.data)) : 0);
}
// Length of the sound (one pass): the save code stores the position as
// getDurationTime() - getRemainTime(), the end roll adds it to loop again.
SQInteger snd_getDurationTime(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    return ret(v, s.data ? int(audio_length_ms(*s.data)) : 0);
}
SQInteger snd_getRemainTime(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    if (!s.data || !audio_playing(s.voice)) return ret(v, 0);
    return ret(v, int(std::max<int64_t>(0, audio_length_ms(*s.data) - audio_position_ms(s.voice))));
}
SQInteger snd_seek(HSQUIRRELVM v) { SO(v).seek_ms = argi(v, 2); return 0; }

SQInteger snd_addSoundGroup(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    std::string g = args(v, 2);
    for (const std::string& x : s.groups)
        if (x == g) return 0;
    s.groups.push_back(g);
    return 0;
}

SQInteger snd_setVolumeControlFadeTime(HSQUIRRELVM v) {
    SoundObj& s = SO(v);
    s.fadein_time = argf(v, 2);
    s.fadein_tempo = argi(v, 3);
    s.fadeout_time = argf(v, 4);
    s.fadeout_tempo = argi(v, 5);
    return 0;
}

SQInteger snd_nothing(HSQUIRRELVM) { return 0; }

// SQApp.setSoundTypeVolume(type, power, time, tempo)
SQInteger app_setSoundTypeVolume(HSQUIRRELVM v) {
    Action1D& a = mix().type(argi(v, 2));
    a.set(a.now, argf(v, 3), argf(v, 4), argi(v, 5));
    return 0;
}

// SQApp.setSoundGroupVolume(name, power, time, tempo)
SQInteger app_setSoundGroupVolume(HSQUIRRELVM v) {
    Action1D& a = mix().group(args(v, 2));
    a.set(a.now, argf(v, 3), argf(v, 4), argi(v, 5));
    return 0;
}

SQInteger app_defineSoundGroup(HSQUIRRELVM v) {
    mix().group(args(v, 2));
    return retb(v, true);
}

}  // namespace

float sound_mix_volume(int type, const std::vector<std::string>& groups) {
    float v = mix().type(type).now * mix().type(kTypeAll).now;
    for (const std::string& g : groups) v *= mix().group(g).now;
    return v;
}

void update_sounds() {
    for (SoundObj* s : SoundObj::all()) {
        if (!s->voice) continue;
        if (s->stopping && !s->fader.active) {
            audio_stop(s->voice);
            s->voice.reset();
            s->stopping = false;
            continue;
        }
        VoiceControl c;
        c.volume = s->effective_volume();
        c.pan = s->pan.now;
        c.rate = s->frequency.now;
        c.paused = s->paused;
        audio_control(s->voice, c);
    }
}

std::vector<Method> app_sound_methods() {
    return {
        {"setSoundTypeVolume", app_setSoundTypeVolume},
        {"setSoundGroupVolume", app_setSoundGroupVolume},
        {"defineSoundGroup", app_defineSoundGroup},
    };
}

void register_sound_natives(ScriptHost&, HSQUIRRELVM v) {
    define_class<SoundObj>(v, "SQSound", {
        {"create", snd_create},
        {"load", snd_create},
        {"setType", snd_setType},
        {"setLoop", snd_setLoop},
        {"play", snd_play},
        {"stop", snd_stop},
        {"pause", snd_pause},
        {"onResume", snd_onResume},
        {"isPlaying", snd_isPlaying},
        {"isPaused", snd_isPaused},
        {"setVolume", snd_setVolume},
        {"getVolume", snd_getVolume},
        {"setPan", snd_setPan},
        {"getPan", snd_getPan},
        {"setFrequency", snd_setFrequency},
        {"getFrequency", snd_getFrequency},
        {"getVolumeTimer", snd_getVolumeTimer},
        {"setVolumeTimer", snd_setVolumeTimer},
        {"getPanTimer", snd_getPanTimer},
        {"setPanTimer", snd_setPanTimer},
        {"getFrequencyTimer", snd_getFrequencyTimer},
        {"setFrequencyTimer", snd_setFrequencyTimer},
        {"getTotalTime", snd_getTotalTime},
        {"getDurationTime", snd_getDurationTime},
        {"getRemainTime", snd_getRemainTime},
        {"seek", snd_seek},
        {"addSoundGroup", snd_addSoundGroup},
        {"setVolumeControlFadeTime", snd_setVolumeControlFadeTime},
        {"setTimeScale", snd_nothing},
    });
}

// Restart of the game (RebootRequest): sounds still alive once the VM is closed
// are stopped, the volumes of the types and groups go back to 1. Returns how
// many sound objects were still alive (0 expected).
size_t reset_sound_state() {
    size_t n = SoundObj::all().size();
    for (SoundObj* s : SoundObj::all()) audio_stop(s->voice);
    mix() = Mix{};
    return n;
}

}  // namespace diesel
