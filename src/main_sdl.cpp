// Player: SDL3 window, OpenGL renderer (GL 3.3 on the desktop, GLES 3.0 on
// Android), keyboard, mouse and touch screen.
//
//   diesel <game folder> [--save <folder>] [--frames N] [--shot N file.png]...
//          [--click N x y]... [--rclick N x y]... [--wheel N up|down]... [--key N code]...
//          [--autoclick from to every x y]...
//          [--hidden] [--mute] [--wav file.wav] [--speed k] [--dump N]... [--close N]...
//          [--eval N code]... [--scene media/script/nut/x.nut]
//          [--tap N x y]... [--longpress N x y]... [--touch-native] [--log-audio]
//
// --save stands for <APPDATA>/Nitroplus/totono/1.00 (default: saves/1.00).
// --shot writes the 1024x576 frame N to a PNG file (repeatable); with
// --frames the program stops after N frames. --click and --key press the left
// button at (x, y) in game pixels, or a DirectInput key, at frame N for 4 frames
// (scripted tests); --autoclick clicks at (x, y) every `every` frames between
// frames `from` and `to`; --rclick is the right button, --wheel one notch. --hidden also mutes the sound; --wav records the mixed
// sound (16-bit stereo, 48 kHz) to a file, frame by frame, instead of playing it.
// --speed k makes each scripted frame last k/60 s of game time (faster tests);
// --dump N lists the live sprites at frame N; --close N asks to close the
// window at frame N (as the window's close button does); --eval N code runs
// Squirrel source at frame N (debugging: print(...) shows script state; @file
// reads the source from a file, handy on Android).
// --scene starts that scene file directly (the game's own drag-and-drop entry,
// g_DroppedFileName, then "Start" on the title, clicked until the scene has
// begun); every other frame number then counts from the scene's first frame.
// Touch screen (see touch_mouse.h): a tap is a left click, a long press, two
// fingers or the Back key a right click; --tap and --longpress play one finger
// at (x, y) for tests. --touch-native lets the scripts see the fingers through
// SQApp.getTouch* instead of turning taps into clicks (not checked yet: the
// scripts read the mouse and the touch screen side by side).
// System commands asked by the scripts are never run, only logged, except web
// pages in a real session (see natives_core.cpp, "system requests").
//
// On Android the arguments come from TotonoActivity (game folder, save folder,
// then the extras of the launching intent); relative paths (--shot, --wav)
// are in the app's external files folder.
#include <SDL3/SDL.h>
#include <SDL3/SDL_main.h>

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <memory>
#include <thread>
#ifdef __ANDROID__
#include <android/log.h>
#include <unistd.h>
#endif
#include <string>
#include <vector>

#include <png.h>

#include "audio.h"
#include "input.h"
#include "natives.h"
#include "npk.h"
#include "render_gl.h"
#include "script.h"
#include "touch_mouse.h"
#include "sprite.h"

namespace {

constexpr int kWidth = 1024, kHeight = 576;

// SDL scancode -> DirectInput code (KEY_CODE_* constants).
int to_dik(SDL_Scancode sc) {
    if (sc >= SDL_SCANCODE_1 && sc <= SDL_SCANCODE_9) return 2 + (sc - SDL_SCANCODE_1);
    if (sc >= SDL_SCANCODE_F1 && sc <= SDL_SCANCODE_F10) return 59 + (sc - SDL_SCANCODE_F1);
    static const std::map<SDL_Scancode, int> m = {
        {SDL_SCANCODE_ESCAPE, 1},     {SDL_SCANCODE_0, 11},          {SDL_SCANCODE_MINUS, 12},
        {SDL_SCANCODE_EQUALS, 13},    {SDL_SCANCODE_BACKSPACE, 14},  {SDL_SCANCODE_TAB, 15},
        {SDL_SCANCODE_Q, 16},         {SDL_SCANCODE_W, 17},          {SDL_SCANCODE_E, 18},
        {SDL_SCANCODE_R, 19},         {SDL_SCANCODE_T, 20},          {SDL_SCANCODE_Y, 21},
        {SDL_SCANCODE_U, 22},         {SDL_SCANCODE_I, 23},          {SDL_SCANCODE_O, 24},
        {SDL_SCANCODE_P, 25},         {SDL_SCANCODE_LEFTBRACKET, 26}, {SDL_SCANCODE_RIGHTBRACKET, 27},
        {SDL_SCANCODE_RETURN, 28},    {SDL_SCANCODE_LCTRL, 29},      {SDL_SCANCODE_A, 30},
        {SDL_SCANCODE_S, 31},         {SDL_SCANCODE_D, 32},          {SDL_SCANCODE_F, 33},
        {SDL_SCANCODE_G, 34},         {SDL_SCANCODE_H, 35},          {SDL_SCANCODE_J, 36},
        {SDL_SCANCODE_K, 37},         {SDL_SCANCODE_L, 38},          {SDL_SCANCODE_SEMICOLON, 39},
        {SDL_SCANCODE_APOSTROPHE, 40}, {SDL_SCANCODE_GRAVE, 41},     {SDL_SCANCODE_LSHIFT, 42},
        {SDL_SCANCODE_BACKSLASH, 43}, {SDL_SCANCODE_Z, 44},          {SDL_SCANCODE_X, 45},
        {SDL_SCANCODE_C, 46},         {SDL_SCANCODE_V, 47},          {SDL_SCANCODE_B, 48},
        {SDL_SCANCODE_N, 49},         {SDL_SCANCODE_M, 50},          {SDL_SCANCODE_COMMA, 51},
        {SDL_SCANCODE_PERIOD, 52},    {SDL_SCANCODE_SLASH, 53},      {SDL_SCANCODE_RSHIFT, 54},
        {SDL_SCANCODE_LALT, 56},      {SDL_SCANCODE_SPACE, 57},      {SDL_SCANCODE_CAPSLOCK, 58},
        {SDL_SCANCODE_F11, 87},       {SDL_SCANCODE_F12, 88},        {SDL_SCANCODE_KP_ENTER, 156},
        {SDL_SCANCODE_RCTRL, 157},    {SDL_SCANCODE_RALT, 184},      {SDL_SCANCODE_HOME, 199},
        {SDL_SCANCODE_UP, 200},       {SDL_SCANCODE_PAGEUP, 201},    {SDL_SCANCODE_LEFT, 203},
        {SDL_SCANCODE_RIGHT, 205},    {SDL_SCANCODE_END, 207},       {SDL_SCANCODE_DOWN, 208},
        {SDL_SCANCODE_PAGEDOWN, 209}, {SDL_SCANCODE_INSERT, 210},    {SDL_SCANCODE_DELETE, 211},
    };
    auto it = m.find(sc);
    return it == m.end() ? 0 : it->second;
}

bool write_png(const std::string& path, const std::vector<uint8_t>& rgba, int w, int h) {
    png_image img;
    memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    img.width = unsigned(w);
    img.height = unsigned(h);
    img.format = PNG_FORMAT_RGBA;
    return png_image_write_to_file(&img, path.c_str(), 0, rgba.data(), 0, nullptr) != 0;
}

// Window pixel -> game pixel, through the letterbox.
void to_game(SDL_Window* win, float wx, float wy, float& gx, float& gy) {
    int pw, ph, ww, wh;
    SDL_GetWindowSizeInPixels(win, &pw, &ph);
    SDL_GetWindowSize(win, &ww, &wh);
    float dens = ww > 0 ? float(pw) / float(ww) : 1.f;
    if (!diesel::display_config().fixed_aspect && pw > 0 && ph > 0) {  // stretched picture
        gx = wx * dens * kWidth / float(pw);
        gy = wy * dens * kHeight / float(ph);
        return;
    }
    float k = std::min(float(pw) / kWidth, float(ph) / kHeight);
    float ox = (pw - kWidth * k) / 2, oy = (ph - kHeight * k) / 2;
    gx = (wx * dens - ox) / k;
    gy = (wy * dens - oy) / k;
}

#ifdef __ANDROID__
// stdout and stderr -> logcat (tag "diesel"), one line at a time.
void log_to_logcat() {
    static int fds[2];
    if (pipe(fds) != 0) return;
    setvbuf(stdout, nullptr, _IOLBF, 0);
    setvbuf(stderr, nullptr, _IONBF, 0);
    dup2(fds[1], 1);
    dup2(fds[1], 2);
    std::thread([] {
        std::string line;
        char buf[512];
        ssize_t n;
        while ((n = read(fds[0], buf, sizeof buf)) > 0) {
            for (ssize_t i = 0; i < n; ++i) {
                if (buf[i] == '\n') {
                    __android_log_write(ANDROID_LOG_INFO, "diesel", line.c_str());
                    line.clear();
                } else {
                    line += buf[i];
                }
            }
        }
    }).detach();
}
#endif

}  // namespace

// 16-bit PCM WAV, stereo, kAudioRate.
static void write_wav(const std::string& path, const std::vector<int16_t>& pcm) {
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) return;
    auto u32 = [&](uint32_t x) { fwrite(&x, 4, 1, f); };
    auto u16 = [&](uint16_t x) { fwrite(&x, 2, 1, f); };
    uint32_t bytes = uint32_t(pcm.size() * 2);
    fwrite("RIFF", 1, 4, f); u32(36 + bytes); fwrite("WAVEfmt ", 1, 8, f);
    u32(16); u16(1); u16(2); u32(diesel::kAudioRate); u32(diesel::kAudioRate * 4); u16(4); u16(16);
    fwrite("data", 1, 4, f); u32(bytes);
    fwrite(pcm.data(), 2, pcm.size(), f);
    fclose(f);
    fprintf(stdout, "[wav] %.1f s -> %s\n", double(pcm.size()) / 2 / diesel::kAudioRate, path.c_str());
}

int main(int argc, char** argv) {
#ifdef __ANDROID__
    log_to_logcat();
    if (const char* ext = SDL_GetAndroidExternalStoragePath()) chdir(ext);
#endif
    if (argc < 2) {
        fprintf(stderr, "usage: %s <game folder> [--save dir] [--frames N] [--shot N file.png] [--hidden]\n",
                argv[0]);
        return 2;
    }
    setvbuf(stdout, nullptr, _IOLBF, 0);
    std::string dir = argv[1], save = "saves/1.00";
    long max_frames = -1;
    float speed = 1;
    std::vector<long> dumps;
    bool hidden = false, mute = false;
    std::string wav_path;
    std::map<long, std::string> shots;
    // kind 0 click, 1 key, 2 right click, 3 wheel, 4 close, 5 tap, 6 long press
    struct Scripted { long frame; int kind; float x, y; int code; };
    bool touch_native = false;
    std::vector<Scripted> scripted;
    std::multimap<long, std::string> evals;
    std::string scene;
    for (int i = 2; i < argc; ++i) {
        std::string a = argv[i];
        if (a == "--save" && i + 1 < argc) save = argv[++i];
        else if (a == "--frames" && i + 1 < argc) max_frames = atol(argv[++i]);
        else if (a == "--shot" && i + 2 < argc) {
            long f = atol(argv[++i]);
            shots[f] = argv[++i];
        } else if (a == "--click" && i + 3 < argc) {
            long f = atol(argv[i + 1]);
            scripted.push_back({f, 0, float(atof(argv[i + 2])), float(atof(argv[i + 3])), 0});
            i += 3;
        } else if (a == "--rclick" && i + 3 < argc) {
            long f = atol(argv[i + 1]);
            scripted.push_back({f, 2, float(atof(argv[i + 2])), float(atof(argv[i + 3])), 0});
            i += 3;
        } else if (a == "--wheel" && i + 2 < argc) {
            long f = atol(argv[i + 1]);
            scripted.push_back({f, 3, 0, 0, std::string(argv[i + 2]) == "up" ? 1 : -1});
            i += 2;
        } else if (a == "--autoclick" && i + 5 < argc) {
            long from = atol(argv[i + 1]), to = atol(argv[i + 2]), every = atol(argv[i + 3]);
            float x = float(atof(argv[i + 4])), y = float(atof(argv[i + 5]));
            for (long f = from; every > 0 && f <= to; f += every) scripted.push_back({f, 0, x, y, 0});
            i += 5;
        } else if ((a == "--tap" || a == "--longpress") && i + 3 < argc) {
            long f = atol(argv[i + 1]);
            scripted.push_back({f, a == "--tap" ? 5 : 6, float(atof(argv[i + 2])), float(atof(argv[i + 3])), 0});
            i += 3;
        } else if (a == "--touch-native") {
            touch_native = true;
        } else if (a == "--log-audio") {
            setenv("DIESEL_LOG_AUDIO", "1", 1);  // [audio] play/stop lines
        } else if (a == "--key" && i + 2 < argc) {
            long f = atol(argv[i + 1]);
            scripted.push_back({f, 1, 0, 0, atoi(argv[i + 2])});
            i += 2;
        } else if (a == "--eval" && i + 2 < argc) {
            long f = atol(argv[i + 1]);
            std::string code = argv[i + 2];
            if (!code.empty() && code[0] == '@') {  // @file: the code is in that file
                std::string text;
                if (FILE* fp = fopen(code.c_str() + 1, "rb")) {
                    char buf[4096];
                    size_t n;
                    while ((n = fread(buf, 1, sizeof buf, fp)) > 0) text.append(buf, n);
                    fclose(fp);
                } else {
                    fprintf(stderr, "--eval: cannot read %s\n", code.c_str() + 1);
                }
                code = text;
            }
            evals.emplace(f, code);
            i += 2;
        } else if (a == "--close" && i + 1 < argc) {
            scripted.push_back({atol(argv[++i]), 4, 0, 0, 0});
        } else if (a == "--hidden") hidden = true;
        else if (a == "--scene" && i + 1 < argc) scene = argv[++i];
        else if (a == "--mute") mute = true;
        else if (a == "--speed" && i + 1 < argc) speed = float(atof(argv[++i]));
        else if (a == "--dump" && i + 1 < argc) dumps.push_back(atol(argv[++i]));
        else if (a == "--wav" && i + 1 < argc) wav_path = argv[++i];
        else {
            fprintf(stderr, "unknown option %s\n", a.c_str());
            return 2;
        }
    }
    while (save.size() > 1 && save.back() == '/') save.pop_back();


    // Fingers are handled here (TouchMouse), not turned into mouse events by SDL;
    // Back is a key for the game, not the end of the activity; any orientation
    // (the picture is letterboxed).
    SDL_SetHint(SDL_HINT_TOUCH_MOUSE_EVENTS, "0");
    SDL_SetHint(SDL_HINT_ANDROID_TRAP_BACK_BUTTON, "1");
    SDL_SetHint(SDL_HINT_ORIENTATIONS, "LandscapeLeft LandscapeRight Portrait PortraitUpsideDown");
    if (!SDL_Init(SDL_INIT_VIDEO | SDL_INIT_AUDIO)) {
        fprintf(stderr, "SDL_Init: %s\n", SDL_GetError());
        return 1;
    }

    diesel::Vfs vfs;
    const char* archives[] = {"system.npk", "script.npk", "font.npk", "cg.npk",
                              "sound.npk",  "voice.npk",  "dx.npk",   "patch/_base.npk"};
    auto mount_all = [&](bool report) {
        // The key comes from the game's executable, next to the archives.
        std::string keylog;
        if (vfs.key_count() == 0 && vfs.find_keys(dir, &keylog) == 0) {
            if (report) fprintf(stderr, "[vfs] no archive key: no game .exe in %s\n", dir.c_str());
            return false;
        }
        if (report) fputs(keylog.c_str(), stdout);
        for (const char* a : archives) {
            std::string err;
            if (!vfs.mount(dir + "/" + a, &err) && report) fprintf(stderr, "[vfs] %s\n", err.c_str());
        }
        return vfs.archive_count() > 0;
    };
    if (!mount_all(true)) {
        fprintf(stderr, "no game archives in %s\n", dir.c_str());
#ifdef __ANDROID__
        // Not copied yet (the access to all files is granted before the engine
        // starts, see StartActivity): say so, then look again until they are there.
        const std::string msg = "The game's files were not found in " + dir +
                                ".\n\nCopy there, from your copy of the game: the .npk files, the patch folder "
                                "and the game's .exe (totono_Steam.exe or totono_en.exe: the engine reads the "
                                "archive key from it). The game starts as soon as they are there.";
        SDL_ShowSimpleMessageBox(SDL_MESSAGEBOX_INFORMATION, "YOU and ME and HER", msg.c_str(), nullptr);
        for (;;) {
            SDL_Event e;
            while (SDL_PollEvent(&e))
                if (e.type == SDL_EVENT_QUIT || e.type == SDL_EVENT_TERMINATING) return 1;
            if (FILE* f = fopen((dir + "/script.npk").c_str(), "rb")) {
                fclose(f);
                if (vfs.key_count() == 0) {  // the .exe may come after the archives
                    std::string keylog;
                    vfs.find_keys(dir, &keylog);
                    fputs(keylog.c_str(), stdout);
                }
                if (vfs.key_count() > 0 && mount_all(true)) break;
            }
            SDL_Delay(500);
        }
        fprintf(stdout, "[vfs] archives found in %s\n", dir.c_str());
#else
        return 1;
#endif
    }
#ifdef __ANDROID__
    const bool gles = true;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_ES);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 0);
#else
    const bool gles = false;
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_PROFILE_MASK, SDL_GL_CONTEXT_PROFILE_CORE);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MAJOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_MINOR_VERSION, 3);
    SDL_GL_SetAttribute(SDL_GL_CONTEXT_FLAGS, SDL_GL_CONTEXT_FORWARD_COMPATIBLE_FLAG);
#endif
    SDL_WindowFlags flags = SDL_WINDOW_OPENGL | SDL_WINDOW_RESIZABLE | SDL_WINDOW_HIGH_PIXEL_DENSITY;
#ifdef __ANDROID__
    flags |= SDL_WINDOW_FULLSCREEN;
#endif
    if (hidden) flags |= SDL_WINDOW_HIDDEN;
    SDL_Window* win = SDL_CreateWindow("YOU and ME and HER", kWidth, kHeight, flags);
    if (!win) {
        fprintf(stderr, "SDL_CreateWindow: %s\n", SDL_GetError());
        return 1;
    }
    SDL_GLContext ctx = SDL_GL_CreateContext(win);
    if (!ctx) {
        fprintf(stderr, "SDL_GL_CreateContext: %s\n", SDL_GetError());
        return 1;
    }
    // A hidden window never gets a display refresh: with vsync on, the Cocoa swap waits forever
    // (seen when the Mac's display sleeps). Test runs are timed by frame count, so no vsync there.
    SDL_GL_SetSwapInterval(hidden ? 0 : 1);

    // Sound: the mixer is pulled from SDL's audio thread. Test runs are silent.
    diesel::audio_set_muted(wav_path.empty() && (mute || hidden));
    SDL_AudioSpec aspec{SDL_AUDIO_F32, 2, diesel::kAudioRate};
    // A hidden window runs on the game's clock (frame count), faster than real time:
    // no output, the voices are moved forward frame by frame (audio_advance).
    const bool silent_clock = hidden && wav_path.empty();
    SDL_AudioStream* audio = !wav_path.empty() || silent_clock ? nullptr : SDL_OpenAudioDeviceStream(
        SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, &aspec,
        [](void*, SDL_AudioStream* st, int additional, int) {
            static std::vector<float> buf;
            int frames = additional / int(sizeof(float) * 2);
            if (frames <= 0) return;
            buf.resize(size_t(frames) * 2);
            diesel::audio_mix(buf.data(), frames);
            SDL_PutAudioStreamData(st, buf.data(), int(buf.size() * sizeof(float)));
        },
        nullptr);
    if (audio) SDL_ResumeAudioStreamDevice(audio);
    else if (wav_path.empty() && !silent_clock) fprintf(stderr, "[audio] no output: %s\n", SDL_GetError());
    std::vector<int16_t> wav;  // --wav: mixed in step with the frames

    diesel::Renderer gfx;
    if (!gfx.init(kWidth, kHeight, gles)) return 1;

    diesel::ScriptOptions opt;
    opt.save_root = save;
    // SystemCall opens web pages only in a real session: never in test runs.
    const bool real_session = !hidden && max_frames < 0 && scripted.empty() && evals.empty();
    if (real_session) opt.open_url = [](const std::string& url) { return SDL_OpenURL(url.c_str()); };
#ifndef __ANDROID__
    // Config menu, display settings: applied to the window in a real session
    // (and once at start, from diesel-system.ini); test runs only keep them.
    auto apply_display = [win] {
        const diesel::DisplayConfig& c = diesel::display_config();
        if (!c.full) SDL_SetWindowFullscreen(win, false);
        if (!c.full) SDL_SetWindowSize(win, c.w, c.h);
        if (c.full) SDL_SetWindowFullscreen(win, true);
    };
    if (real_session) opt.apply_display = apply_display;
#endif
    auto host = std::make_unique<diesel::ScriptHost>(vfs, opt);
    if (!host->start_main()) {
        fprintf(stderr, "main.nut did not start\n");
        return 1;
    }
    if (opt.apply_display) opt.apply_display();  // settings kept from the last session

    diesel::Input& in = diesel::input();
    in.report_touch = touch_native;
    diesel::TouchMouse touch(in);
    touch.left_clicks = !touch_native;
    // A finger's position in game pixels (SDL gives it in 0..1 of the window).
    auto finger = [&](const SDL_TouchFingerEvent& f, float& gx, float& gy) {
        int ww, wh;
        SDL_GetWindowSize(win, &ww, &wh);
        to_game(win, f.x * float(ww), f.y * float(wh), gx, gy);
    };
    Uint64 last = SDL_GetTicksNS();
    long frame = 0;
    // --scene: frame of the scene's start (-1 until then); scripted frames count from it.
    long scene_start = scene.empty() ? 0 : -1;
    const std::string scene_q = "\"" + scene + "\"";
    // The boot script keeps the dropped path in GameName, then the bare file name.
    const std::string scene_base_q = "\"" + scene.substr(scene.find_last_of('/') + 1) + "\"";
    bool running = true;
    int shown_cursor = 1;
    while (running) {
        SDL_Event e;
        while (SDL_PollEvent(&e)) {
            switch (e.type) {
            case SDL_EVENT_QUIT:
#ifdef __ANDROID__
                running = false;  // the system ends the activity: nothing to ask
#else
                if (!host->request_close()) running = false;  // the game asks first
#endif
                break;
            case SDL_EVENT_TERMINATING:
                running = false;
                break;
            case SDL_EVENT_KEY_DOWN:
            case SDL_EVENT_KEY_UP:
                if (e.key.scancode == SDL_SCANCODE_AC_BACK) {  // Android Back: the menu
                    if (e.type == SDL_EVENT_KEY_DOWN && !e.key.repeat) touch.right_click();
                    break;
                }
                if (!e.key.repeat) in.key_event(to_dik(e.key.scancode), e.type == SDL_EVENT_KEY_DOWN);
                break;
            case SDL_EVENT_FINGER_DOWN:
            case SDL_EVENT_FINGER_MOTION:
            case SDL_EVENT_FINGER_UP:
            case SDL_EVENT_FINGER_CANCELED: {
                if (SDL_GetTouchDeviceType(e.tfinger.touchID) != SDL_TOUCH_DEVICE_DIRECT) break;  // trackpads
                float gx, gy;
                finger(e.tfinger, gx, gy);
                long long id = (long long)e.tfinger.fingerID;
                if (e.type == SDL_EVENT_FINGER_DOWN) {
                    in.touch_event(id, gx, gy, 0);
                    touch.down(id, gx, gy);
                } else if (e.type == SDL_EVENT_FINGER_MOTION) {
                    in.touch_event(id, gx, gy, 1);
                    touch.move(id, gx, gy);
                } else {
                    in.touch_event(id, gx, gy, 2);
                    if (e.type == SDL_EVENT_FINGER_CANCELED) touch.cancel(id);
                    else touch.up(id, gx, gy);
                }
                break;
            }
            case SDL_EVENT_MOUSE_MOTION: {
                float gx, gy, ox, oy;
                to_game(win, e.motion.x, e.motion.y, gx, gy);
                to_game(win, e.motion.x - e.motion.xrel, e.motion.y - e.motion.yrel, ox, oy);
                in.mouse_motion(gx, gy, gx - ox, gy - oy);
                break;
            }
            case SDL_EVENT_MOUSE_BUTTON_DOWN:
            case SDL_EVENT_MOUSE_BUTTON_UP:
                if (e.button.which == SDL_TOUCH_MOUSEID) break;  // fingers are handled above
                if (e.button.button == SDL_BUTTON_LEFT || e.button.button == SDL_BUTTON_RIGHT)
                    in.mouse_button(e.button.button == SDL_BUTTON_LEFT,
                                    e.type == SDL_EVENT_MOUSE_BUTTON_DOWN);
                break;
            case SDL_EVENT_MOUSE_WHEEL:
                in.mouse_wheel(e.wheel.y);
                break;
            default:
                break;
            }
        }
        if (scene_start < 0) {
            // Kept set until the scene starts (the framework clears it while loading).
            host->eval("if (\"g_DroppedFileName\" in ::getroottable()) ::g_DroppedFileName = " + scene_q + ";");
            if (host->eval_bool("(\"GameName\" in ::getroottable()) && (::GameName == " + scene_q +
                              " || ::GameName == " + scene_base_q + ")")) {
                scene_start = frame;
                fprintf(stdout, "[scene] %s started at frame %ld\n", scene.c_str(), frame);
            } else if (frame % 60 == 30) {
                in.mouse_motion(115, 423, 0, 0);  // "Start" on the title
                in.mouse_button(true, true);
            } else if (frame % 60 == 34) {
                in.mouse_button(true, false);
            } else if (frame > 6000) {
                fprintf(stderr, "[scene] %s did not start\n", scene.c_str());
                running = false;
            }
        }
        const long t = scene_start < 0 ? -1000000 : frame - scene_start;  // scripted frame
        for (const Scripted& sc : scripted) {
            if ((sc.kind == 0 || sc.kind == 2) && t == sc.frame - 30)
                in.mouse_motion(sc.x, sc.y, 0, 0);  // hover first
            if (sc.kind == 3) {
                if (t == sc.frame) in.mouse_wheel(float(sc.code));
                continue;
            }
            if (sc.kind == 4) {
                if (t == sc.frame && !host->request_close()) running = false;
                continue;
            }
            if (sc.kind == 5 || sc.kind == 6) {  // one finger, as the touch screen sends it
                const long lift = sc.frame + (sc.kind == 5 ? 6 : 60);
                if (t == sc.frame) {
                    in.touch_event(-2, sc.x, sc.y, 0);
                    touch.down(-2, sc.x, sc.y);
                } else if (t == lift) {
                    in.touch_event(-2, sc.x, sc.y, 2);
                    touch.up(-2, sc.x, sc.y);
                }
                continue;
            }
            if (t != sc.frame && t != sc.frame + 4) continue;
            bool down = t == sc.frame;
            if (sc.kind == 0 || sc.kind == 2) {
                if (down) in.mouse_motion(sc.x, sc.y, 0, 0);
                in.mouse_button(sc.kind == 0, down);
            } else {
                in.key_event(sc.code, down);
            }
        }
        Uint64 now = SDL_GetTicksNS();
        float ms = float(double(now - last) / 1e6);
        last = now;
        if (max_frames >= 0 || hidden) ms = speed * 1000.f / 60.f;  // reproducible captures
        if (ms > 100.f * speed) ms = 100.f * speed;
        host->set_frame_ms(ms);
        touch.update(ms);
        in.begin_frame(ms);
        diesel::update_hover(in.mouse_x, in.mouse_y);

        if (!host->step() || host->exit_requested()) running = false;
        if (running && host->reboot_requested()) {
            // RebootRequest, as the original does it (see ScriptHost::request_reboot):
            // window hidden for 3 s, every engine object and the VM destroyed, main.nut
            // booted again in the same process. Test runs (hidden window) skip the wait.
            fprintf(stdout, "[reboot] the game restarts itself (frame %ld)\n", frame);
            if (!hidden) {
#ifdef __ANDROID__
                {  // a full-screen activity stays: black screen instead
                    int pw, ph;
                    SDL_GetWindowSizeInPixels(win, &pw, &ph);
                    gfx.blank(pw, ph);
                    SDL_GL_SwapWindow(win);
                }
#else
                SDL_HideWindow(win);
#endif
                const Uint64 until = SDL_GetTicks() + 3000;
                while (running && SDL_GetTicks() < until) {
                    SDL_Event ev;
                    while (SDL_PollEvent(&ev))
                        if (ev.type == SDL_EVENT_QUIT || ev.type == SDL_EVENT_TERMINATING) running = false;
                    SDL_Delay(15);
                }
            }
            host.reset();  // closes the VM: the native objects are released with it
            diesel::reset_engine_state();
            if (running) {
                host = std::make_unique<diesel::ScriptHost>(vfs, opt);
                if (!host->start_main()) {
                    fprintf(stderr, "main.nut did not start again after the restart\n");
                    running = false;
                }
            }
#ifndef __ANDROID__
            if (!hidden) SDL_ShowWindow(win);
#endif
            shown_cursor = -1;
            last = SDL_GetTicksNS();
            if (!running) break;
        }
        for (auto [it, end] = evals.equal_range(t); it != end; ++it) host->eval(it->second);
        if (in.cursor != shown_cursor) {  // SQApp.setCursor
            shown_cursor = in.cursor;
            static SDL_Cursor* arrow = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_DEFAULT);
            static SDL_Cursor* hand = SDL_CreateSystemCursor(SDL_SYSTEM_CURSOR_POINTER);
            SDL_SetCursor(shown_cursor == 7 ? hand : arrow);
        }
        if (silent_clock) {
            static double owed_silent = 0;
            owed_silent += double(ms) * diesel::kAudioRate / 1000.0;
            int n = int(owed_silent);
            owed_silent -= n;
            diesel::audio_advance(n);
        }
        if (!wav_path.empty()) {
            static std::vector<float> mixbuf;
            static double owed = 0;
            owed += double(ms) * diesel::kAudioRate / 1000.0;
            int n = int(owed);
            owed -= n;
            mixbuf.resize(size_t(n) * 2);
            diesel::audio_mix(mixbuf.data(), n);
            for (float f : mixbuf) wav.push_back(int16_t(f * 32767.f));
        }
        gfx.draw_scene();
        for (long d : dumps)
            if (d == t) diesel::dump_sprites(stdout);

        auto shot = shots.find(t);
        if (shot != shots.end()) {
            std::vector<uint8_t> rgba;
            gfx.read_frame(rgba);
            if (write_png(shot->second, rgba, kWidth, kHeight))
                fprintf(stdout, "[shot] frame %ld -> %s\n", t, shot->second.c_str());
        }
        int pw, ph;
        SDL_GetWindowSizeInPixels(win, &pw, &ph);
        SDL_GetWindowSize(win, &diesel::display_config().window_w, &diesel::display_config().window_h);
        gfx.present(pw, ph, !diesel::display_config().fixed_aspect);
        SDL_GL_SwapWindow(win);
        ++frame;
        if (max_frames >= 0 && t + 1 >= max_frames) running = false;
    }
    fprintf(stdout, "[run] %ld frames\n", frame);
    if (host) host->report_stubs();
    if (audio) SDL_DestroyAudioStream(audio);
    if (!wav_path.empty()) write_wav(wav_path, wav);
    gfx.shutdown();
    SDL_GL_DestroyContext(ctx);
    SDL_DestroyWindow(win);
    SDL_Quit();
    return 0;
}
