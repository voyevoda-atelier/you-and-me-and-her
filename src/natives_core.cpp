// Core natives: SQApp (clock, window, fonts, config), SQFile (save files),
// SQAction1D (animated values), SQProcess, and the functions bound over the
// placeholders of framework/command/bindfunction.nut.
//
// Members not written here fall back to the generic property behaviour of
// bind.cpp, so the list grows as the game asks for more.
#include <sys/stat.h>

#include <cerrno>
#include <algorithm>
#include <cstring>
#include <ctime>
#include <random>
#include <string>
#include <vector>

#include <zstd.h>

#include "action.h"
#include "bind.h"
#include "font.h"
#include "input.h"
#include "natives.h"
#include "script.h"
#include "sprite.h"

namespace diesel {

namespace {

ScriptHost& H(HSQUIRRELVM v) { return *host_of(v); }

// ---- setting.ini (system.npk) ---------------------------------------------

struct Settings {
    std::string window_name = "YOU and ME and HER: A Love Story";
    std::string version = "1.00";
};

Settings& settings() {
    static Settings s;
    return s;
}

void read_settings(Vfs& vfs) {
    Bytes b;
    if (!vfs.read("setting.ini", b) && !vfs.read("system/setting.ini", b)) return;
    std::string text(b.begin(), b.end()), section;
    size_t p = 0;
    while (p < text.size()) {
        size_t e = text.find('\n', p);
        if (e == std::string::npos) e = text.size();
        std::string line = text.substr(p, e - p);
        p = e + 1;
        while (!line.empty() && (line.back() == '\r' || line.back() == ' ')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;
        if (line[0] == '[') {
            section = line.substr(1, line.find(']') - 1);
            continue;
        }
        size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        std::string k = line.substr(0, eq), val = line.substr(eq + 1);
        size_t hash = val.find('#');
        if (hash != std::string::npos && val[0] != '"') val = val.substr(0, hash);
        if (val.size() >= 2 && val[0] == '"') val = val.substr(1, val.find('"', 1) - 1);
        if (section == "Init" && k == "WINDOW_NAME") settings().window_name = val;
        if (section == "App" && k == "VERSION") settings().version = val;
    }
}

// ---- SQApp ------------------------------------------------------------------

struct App {
    std::string name;
    explicit App(HSQUIRRELVM v) : name(args(v, 2)) {}
};

SQInteger app_getMilliTime(HSQUIRRELVM v) { return ret(v, int(H(v).now_ms())); }
SQInteger app_getSystemTime(HSQUIRRELVM v) { return ret(v, int(time(nullptr))); }
SQInteger app_getFrameSpeed(HSQUIRRELVM v) { return ret(v, H(v).frame_ms() / (1000.f / 60.f)); }
SQInteger app_getFrameRate(HSQUIRRELVM v) { return ret(v, 60); }
SQInteger app_getPlatformName(HSQUIRRELVM v) { return ret(v, std::string("Windows")); }
SQInteger app_getProductName(HSQUIRRELVM v) { return ret(v, settings().window_name); }
// ---- Config menu: display settings ----------------------------------------
// Full screen, window size (the six sizes of the menu) and aspect correction.
// The game's own options (text, sound, skip...) are kept by the scripts in
// system.dat; these three belong to the engine, which keeps them in
// diesel-system.ini next to the saves. On Android the game always fills the
// screen: full screen reads as on, the window size as the screen's (none of
// the six sizes), and changing them does nothing.
#ifdef __ANDROID__
constexpr bool kSystemWindow = true;
#else
constexpr bool kSystemWindow = false;
#endif

std::string system_config_path(HSQUIRRELVM v) { return H(v).options().save_root + "/diesel-system.ini"; }

void load_system_config(const std::string& path) {
    DisplayConfig& c = display_config();
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return;
    char line[128];
    while (fgets(line, sizeof line, f)) {
        int a = 0, b = 0;
        if (sscanf(line, "full=%d", &a) == 1) c.full = a != 0;
        else if (sscanf(line, "size=%dx%d", &a, &b) == 2 && a >= 320 && b >= 180 && a <= 8192 && b <= 8192) c.w = a, c.h = b;
        else if (sscanf(line, "fixed_aspect=%d", &a) == 1) c.fixed_aspect = a != 0;
    }
    fclose(f);
}

SQInteger app_isFullScreen(HSQUIRRELVM v) { return retb(v, kSystemWindow || display_config().full); }
SQInteger app_setConfig_FullScreen(HSQUIRRELVM v) {
    SQBool b = SQFalse;
    if (sq_gettype(v, 2) == OT_BOOL) sq_getbool(v, 2, &b);
    else b = argi(v, 2) != 0;
    display_config().full = b;
    return 0;
}
SQInteger app_getConfig_ScreenSize(HSQUIRRELVM v) {
    const DisplayConfig& c = display_config();
    if (kSystemWindow) return ret_vec2(v, float(c.window_w), float(c.window_h));
    return ret_vec2(v, float(c.w), float(c.h));
}
SQInteger app_setConfig_ScreenSize(HSQUIRRELVM v) {
    int w = argi(v, 2), h = argi(v, 3);
    if (w >= 320 && h >= 180 && w <= 8192 && h <= 8192) display_config().w = w, display_config().h = h;
    return 0;
}
SQInteger app_getConfig_FixedAspect(HSQUIRRELVM v) { return ret(v, display_config().fixed_aspect); }
SQInteger app_setConfig_FixedAspect(HSQUIRRELVM v) {
    SQBool b = SQFalse;
    if (sq_gettype(v, 2) == OT_BOOL) sq_getbool(v, 2, &b);
    else b = argi(v, 2) != 0;
    display_config().fixed_aspect = b ? 1 : 0;
    return 0;
}
SQInteger app_applySystemConfig(HSQUIRRELVM v) {
    const DisplayConfig& c = display_config();
    fprintf(stdout, "[config] display: %s, %dx%d, %s\n", c.full ? "full screen" : "window", c.w, c.h,
            c.fixed_aspect ? "16:9 kept" : "fills the screen");
    if (const auto& f = H(v).options().apply_display) f();
    return 0;
}
SQInteger app_saveSystemConfig(HSQUIRRELVM v) {
    const DisplayConfig& c = display_config();
    std::string path = system_config_path(v);
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) {
        fprintf(stdout, "[config] cannot write %s\n", path.c_str());
        return 0;
    }
    fprintf(f, "full=%d\nsize=%dx%d\nfixed_aspect=%d\n", c.full ? 1 : 0, c.w, c.h, c.fixed_aspect);
    fclose(f);
    fprintf(stdout, "[config] saved %s\n", path.c_str());
    return 0;
}
SQInteger app_loadSystemConfig(HSQUIRRELVM v) {
    load_system_config(system_config_path(v));
    return 0;
}
SQInteger app_true(HSQUIRRELVM v) { return retb(v, true); }
SQInteger app_nothing(HSQUIRRELVM) { return 0; }

SQInteger app_setWindowTitle(HSQUIRRELVM v) {
    fprintf(stdout, "[app] window title: %s\n", args(v, 2).c_str());
    return ret_ok(v, true);
}

SQInteger app_getCursorPosition(HSQUIRRELVM v) { return ret_vec2(v, input().mouse_x, input().mouse_y); }
SQInteger app_getMouseMove(HSQUIRRELVM v) { return ret_vec2(v, input().move_x, input().move_y); }
SQInteger app_getMouseButtonStateL(HSQUIRRELVM v) { return ret(v, input().mouse_l.state); }
SQInteger app_getMouseButtonStateR(HSQUIRRELVM v) { return ret(v, input().mouse_r.state); }
SQInteger app_getMouseWheelState(HSQUIRRELVM v) { return ret(v, input().wheel); }
SQInteger app_clearMouseInput(HSQUIRRELVM) { input().clear_mouse(); return 0; }
SQInteger app_getKeyState(HSQUIRRELVM v) {
    int k = argi(v, 2);
    return ret(v, k > 0 && k < 256 ? input().keys[k].state : 0);
}
SQInteger app_isKeyDown(HSQUIRRELVM v) { return retb(v, input().key_repeat(argi(v, 2), argi(v, 3))); }
SQInteger app_zero(HSQUIRRELVM v) { return ret(v, 0); }
// Touch: index i among the fingers down (or just released); see Input::report_touch.
const Touch& touch_arg(HSQUIRRELVM v) {
    static const Touch none;
    const Touch* t = input().touch(argi(v, 2, 0));
    return t ? *t : none;
}
SQInteger app_getTouchContactNum(HSQUIRRELVM v) { return ret(v, input().touch_count()); }
SQInteger app_getTouchState(HSQUIRRELVM v) { return ret(v, touch_arg(v).state); }
SQInteger app_isTouchMoving(HSQUIRRELVM v) {
    const Touch& t = touch_arg(v);
    return retb(v, t.state != TouchFree && t.moved && (t.move_x != 0 || t.move_y != 0));
}
SQInteger app_getTouchMove(HSQUIRRELVM v) { return ret_vec2(v, touch_arg(v).move_x, touch_arg(v).move_y); }
SQInteger app_getTouchPosition(HSQUIRRELVM v) { return ret_vec2(v, touch_arg(v).x, touch_arg(v).y); }
SQInteger app_getTouchVelocity(HSQUIRRELVM v) { return ret_vec2(v, touch_arg(v).vel_x, touch_arg(v).vel_y); }
SQInteger app_getTouchTime(HSQUIRRELVM v) { return ret(v, int(touch_arg(v).time_ms)); }
SQInteger app_clearTouchInput(HSQUIRRELVM) { input().clear_touch(); return 0; }

SQInteger app_setCursor(HSQUIRRELVM v) { input().cursor = argi(v, 2, 1); return 0; }
SQInteger app_getCursor(HSQUIRRELVM v) { return ret(v, input().cursor); }
SQInteger app_setCloseCallback(HSQUIRRELVM v) { H(v).set_close_callback(v, 2); return 0; }

SQInteger app_exit(HSQUIRRELVM v) {
    fprintf(stdout, "[app] exit requested\n");
    H(v).request_exit();
    return 0;
}

bool make_dirs(const std::string& path) {
    std::string cur;
    for (size_t i = 0; i <= path.size(); ++i) {
        if (i == path.size() || path[i] == '/') {
            if (!cur.empty() && mkdir(cur.c_str(), 0755) != 0 && errno != EEXIST) return false;
        }
        if (i < path.size()) cur += path[i];
    }
    return true;
}

// The Windows engine names its save folder "<APPDATA>/Nitroplus/totono/1.00"; such
// paths come back from its saves (thumbnail of a save screen...).
std::string windows_save_path(HSQUIRRELVM v, const std::string& path) {
    static const std::string old_root = "<APPDATA>/Nitroplus/totono/1.00";
    if (path.rfind(old_root, 0) != 0 || (path.size() > old_root.size() && path[old_root.size()] != '/'))
        return path;
    return H(v).options().save_root + path.substr(old_root.size());
}

// Only paths below the save root are touched on disk.
bool in_save_root(HSQUIRRELVM v, const std::string& path) {
    const std::string& root = H(v).options().save_root;
    return !root.empty() && path.rfind(root, 0) == 0 && path.find("..") == std::string::npos;
}

SQInteger app_createDirectory(HSQUIRRELVM v) {
    std::string path = args(v, 2);
    if (!in_save_root(v, path)) {
        fprintf(stderr, "[app] createDirectory outside the save folder refused: %s\n", path.c_str());
        return ret_ok(v, false);
    }
    return ret_ok(v, make_dirs(path));  // an existing folder is a success
}

SQInteger app_getFileTime(HSQUIRRELVM v) {
    struct stat st;
    std::string path = args(v, 2);
    if (in_save_root(v, path) && stat(path.c_str(), &st) == 0) return ret(v, int(st.st_mtime));
    return ret(v, 0);
}

// loadSystemFont(name, family, size, weight, charset, vertical, noAA)
SQInteger app_loadSystemFont(HSQUIRRELVM v) {
    register_font(args(v, 2), args(v, 3), argi(v, 4), argi(v, 5));
    return retb(v, true);
}

// loadFont(family, path): a font file for a family name.
SQInteger app_loadFont(HSQUIRRELVM v) {
    register_font_file(args(v, 2), args(v, 3));
    return retb(v, true);
}

// ---- SQFile -------------------------------------------------------------------
//
// Save files (.npf) may be "MWCF" containers: "MWCF", u8 0, u32 total size, then
// blocks "BLCK", u8 0, u32 stored size, u32 plain size, zstd frame.

constexpr int kFileRead = 0;   // FILE_OPEN_MODE_READ (engine global)
constexpr int kFileWrite = 1;  // FILE_OPEN_MODE_WRITE

uint32_t rd32(const Bytes& b, size_t p) {
    return uint32_t(b[p]) | uint32_t(b[p + 1]) << 8 | uint32_t(b[p + 2]) << 16 |
           uint32_t(b[p + 3]) << 24;
}

void wr32(Bytes& b, uint32_t x) {
    for (int i = 0; i < 4; ++i) b.push_back(uint8_t(x >> (8 * i)));
}

bool mwcf_unpack(const Bytes& in, Bytes& out) {
    if (in.size() < 9 || memcmp(in.data(), "MWCF", 4) != 0) return false;
    size_t p = 9;
    out.clear();
    while (p + 13 <= in.size() && memcmp(&in[p], "BLCK", 4) == 0) {
        uint32_t stored = rd32(in, p + 5), plain = rd32(in, p + 9);
        p += 13;
        if (p + stored > in.size()) return false;
        size_t at = out.size();
        out.resize(at + plain);
        size_t n = ZSTD_decompress(out.data() + at, plain, &in[p], stored);
        if (ZSTD_isError(n) || n != plain) return false;
        p += stored;
    }
    return true;
}

Bytes mwcf_pack(const Bytes& plain) {
    Bytes z(ZSTD_compressBound(plain.size()));
    size_t n = ZSTD_compress(z.data(), z.size(), plain.data(), plain.size(), 3);
    z.resize(ZSTD_isError(n) ? 0 : n);
    Bytes out = {'M', 'W', 'C', 'F', 0};
    wr32(out, uint32_t(9 + 13 + z.size()));
    out.insert(out.end(), {'B', 'L', 'C', 'K', 0});
    wr32(out, uint32_t(z.size()));
    wr32(out, uint32_t(plain.size()));
    out.insert(out.end(), z.begin(), z.end());
    return out;
}

struct File {
    std::string name, path;
    Bytes data;
    size_t pos = 0;
    int mode = -1;
    bool compress = false;
    explicit File(HSQUIRRELVM v) : name(args(v, 2)) {}
    ~File() { flush(); }

    void flush() {
        if (mode == kFileWrite) {
            Bytes out = compress ? mwcf_pack(data) : data;
            FILE* f = fopen(path.c_str(), "wb");
            if (f) {
                fwrite(out.data(), 1, out.size(), f);
                fclose(f);
            } else {
                fprintf(stderr, "[file] cannot write %s\n", path.c_str());
            }
        }
        mode = -1;
        data.clear();
        pos = 0;
    }
};

SQInteger file_open(HSQUIRRELVM v) {
    File* f = self<File>(v);
    f->flush();
    f->path = windows_save_path(v, args(v, 2));
    int mode = argi(v, 3);
    f->compress = argi(v, 4) != 0;
    if (mode == kFileWrite) {
        if (!in_save_root(v, f->path)) {
            fprintf(stderr, "[file] write outside the save folder refused: %s\n", f->path.c_str());
            return ret_ok(v, false);
        }
        size_t slash = f->path.rfind('/');
        if (slash != std::string::npos) make_dirs(f->path.substr(0, slash));
        f->mode = kFileWrite;
        return ret_ok(v, true);
    }
    Bytes raw;
    if (in_save_root(v, f->path)) {
        FILE* fp = fopen(f->path.c_str(), "rb");
        if (!fp) return ret_ok(v, false);
        fseek(fp, 0, SEEK_END);
        raw.resize(size_t(ftell(fp)));
        fseek(fp, 0, SEEK_SET);
        size_t got = fread(raw.data(), 1, raw.size(), fp);
        fclose(fp);
        raw.resize(got);
    } else if (!H(v).vfs().read(f->path, raw)) {
        return ret_ok(v, false);
    }
    if (raw.size() >= 4 && memcmp(raw.data(), "MWCF", 4) == 0) {
        if (!mwcf_unpack(raw, f->data)) {
            fprintf(stderr, "[file] broken MWCF container: %s\n", f->path.c_str());
            return ret_ok(v, false);
        }
    } else {
        f->data = std::move(raw);
    }
    f->pos = 0;
    f->mode = kFileRead;
    return ret_ok(v, true);
}

SQInteger file_close(HSQUIRRELVM v) {
    self<File>(v)->flush();
    return 0;
}

SQInteger file_readString(HSQUIRRELVM v) {
    File* f = self<File>(v);
    bool line = argi(v, 2) != 0;
    std::string s;
    while (f->pos < f->data.size()) {
        char c = char(f->data[f->pos++]);
        if (c == 0 && !line) break;
        if (line && c == '\n') break;
        s += c;
    }
    if (line && !s.empty() && s.back() == '\r') s.pop_back();
    return ret(v, s);
}

SQInteger file_readInteger(HSQUIRRELVM v) {
    File* f = self<File>(v);
    if (f->pos + 4 > f->data.size()) return ret(v, 0);
    int x = int(rd32(f->data, f->pos));
    f->pos += 4;
    return ret(v, x);
}

SQInteger file_readFloat(HSQUIRRELVM v) {
    File* f = self<File>(v);
    if (f->pos + 4 > f->data.size()) return ret(v, 0.f);
    uint32_t bits = rd32(f->data, f->pos);
    f->pos += 4;
    float x;
    memcpy(&x, &bits, 4);
    return ret(v, x);
}

void file_put(File* f, const void* p, size_t n) {
    if (f->pos + n > f->data.size()) f->data.resize(f->pos + n);
    memcpy(f->data.data() + f->pos, p, n);
    f->pos += n;
}

SQInteger file_writeString(HSQUIRRELVM v) {
    File* f = self<File>(v);
    if (f->mode != kFileWrite) return ret_ok(v, false);
    std::string s = args(v, 2);
    file_put(f, s.data(), s.size());
    if (argi(v, 3, 1)) file_put(f, "", 1);
    return ret_ok(v, true);
}

SQInteger file_writeInteger(HSQUIRRELVM v) {
    File* f = self<File>(v);
    if (f->mode != kFileWrite) return ret_ok(v, false);
    int32_t x = argi(v, 2);
    file_put(f, &x, 4);
    return ret_ok(v, true);
}

SQInteger file_writeFloat(HSQUIRRELVM v) {
    File* f = self<File>(v);
    if (f->mode != kFileWrite) return ret_ok(v, false);
    float x = argf(v, 2);
    file_put(f, &x, 4);
    return ret_ok(v, true);
}

SQInteger file_getFileSize(HSQUIRRELVM v) { return ret(v, int(self<File>(v)->data.size())); }

SQInteger file_seekStart(HSQUIRRELVM v) {
    File* f = self<File>(v);
    f->pos = size_t(std::max(0, argi(v, 2)));
    return ret_ok(v, true);
}

SQInteger file_seekEnd(HSQUIRRELVM v) {
    File* f = self<File>(v);
    long p = long(f->data.size()) + argi(v, 2);
    f->pos = size_t(std::max(0L, p));
    return ret_ok(v, true);
}

SQInteger file_seek(HSQUIRRELVM v) {
    File* f = self<File>(v);
    long p = long(f->pos) + argi(v, 2);
    f->pos = size_t(std::max(0L, p));
    return ret_ok(v, true);
}

SQInteger file_getFilePosition(HSQUIRRELVM v) { return ret(v, int(self<File>(v)->pos)); }

// ---- SQAction1D ---------------------------------------------------------------

struct Action {
    std::string name;
    Action1D a;
    explicit Action(HSQUIRRELVM v) : name(args(v, 2)) {}
};

Action1D& A(HSQUIRRELVM v) { return self<Action>(v)->a; }

SQInteger act_setAction(HSQUIRRELVM v) {
    A(v).set(argf(v, 2), argf(v, 3), argf(v, 4), argi(v, 5));
    return 0;
}
SQInteger act_isActive(HSQUIRRELVM v) { return retb(v, A(v).active); }
SQInteger act_getNow(HSQUIRRELVM v) { return ret(v, A(v).now); }
SQInteger act_getNowNoPower(HSQUIRRELVM v) { return ret(v, A(v).now_np); }
SQInteger act_getSrc(HSQUIRRELVM v) { return ret(v, A(v).src); }
SQInteger act_getDst(HSQUIRRELVM v) { return ret(v, A(v).dst); }
SQInteger act_getTimer(HSQUIRRELVM v) { return ret(v, A(v).timer); }
SQInteger act_getActionTime(HSQUIRRELVM v) { return ret(v, A(v).time); }
SQInteger act_getPower(HSQUIRRELVM v) { return ret(v, A(v).power); }
SQInteger act_getTimeScale(HSQUIRRELVM v) { return ret(v, A(v).time_scale); }
SQInteger act_getRate(HSQUIRRELVM v) {
    Action1D& a = A(v);
    return ret(v, a.time > 0 ? a.timer / a.time : 1.f);
}
SQInteger act_setTimer(HSQUIRRELVM v) { A(v).set_timer(argf(v, 2)); return 0; }
SQInteger act_resetTimer(HSQUIRRELVM v) { A(v).set_timer(0); return 0; }
SQInteger act_setPower(HSQUIRRELVM v) { A(v).power = argf(v, 2); A(v).recompute(); return 0; }
SQInteger act_setTimeScale(HSQUIRRELVM v) { A(v).time_scale = argf(v, 2); return 0; }
SQInteger act_setTempo(HSQUIRRELVM v) { A(v).tempo = argi(v, 2); A(v).recompute(); return 0; }
SQInteger act_setSrc(HSQUIRRELVM v) { A(v).src = argf(v, 2); A(v).recompute(); return 0; }
SQInteger act_setDst(HSQUIRRELVM v) { A(v).dst = argf(v, 2); A(v).recompute(); return 0; }
SQInteger act_setActionTime(HSQUIRRELVM v) {
    A(v).time = std::max(0.f, argf(v, 2));
    A(v).recompute();
    return 0;
}
SQInteger act_setNow(HSQUIRRELVM v) {  // jump: the action stops at this value
    Action1D& a = A(v);
    a.set(argf(v, 2), argf(v, 2), 0, a.tempo);
    return 0;
}
SQInteger act_resetNow(HSQUIRRELVM v) {
    Action1D& a = A(v);
    a.set(a.src, a.src, 0, a.tempo);
    return 0;
}

// ---- SQProcess ----------------------------------------------------------------

struct Process {
    std::string name;
    explicit Process(HSQUIRRELVM v) : name(args(v, 2)) {}
};

// getFunctionName(func) -> [name] (CNutProcess reads element 0).
SQInteger proc_getFunctionName(HSQUIRRELVM v) {
    std::string name;
    SQObjectType t = sq_gettype(v, 2);
    if (t == OT_CLOSURE) {
        SQInteger top = sq_gettop(v);
        sq_push(v, 2);
        sq_pushstring(v, "getinfos", -1);
        if (SQ_SUCCEEDED(sq_get(v, -2))) {
            sq_push(v, 2);
            if (SQ_SUCCEEDED(sq_call(v, 1, SQTrue, SQFalse))) {
                sq_pushstring(v, "name", -1);
                const SQChar* s = nullptr;
                if (SQ_SUCCEEDED(sq_get(v, -2)) && SQ_SUCCEEDED(sq_getstring(v, -1, &s))) name = s;
            }
        }
        sq_settop(v, top);
    } else if (t == OT_STRING) {
        name = args(v, 2);
    }
    sq_newarray(v, 0);
    sq_pushstring(v, name.c_str(), -1);
    sq_arrayappend(v, -2);
    return 1;
}

// ---- bound functions (bindfunction.nut) ------------------------------------------

// CountTextLength(text) -> {text = visible characters, name = characters of
// the speaker}. Lines look like "\r\n//【name】\r\n\"spoken text\"\r\n" with
// inline tags such as <p>.
int utf8_count(const std::string& s) {
    int n = 0;
    for (unsigned char c : s)
        if ((c & 0xC0) != 0x80) ++n;
    return n;
}

SQInteger fn_CountTextLength(HSQUIRRELVM v) {
    std::string s = args(v, 2), body, name;
    size_t p = 0;
    while (p <= s.size()) {
        size_t e = s.find('\n', p);
        if (e == std::string::npos) e = s.size();
        std::string line = s.substr(p, e - p);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (line.rfind("//", 0) == 0) {
            name += line.substr(2);
        } else {
            for (size_t i = 0; i < line.size(); ++i) {
                if (line[i] == '<') {
                    size_t close = line.find('>', i);
                    if (close != std::string::npos) {
                        i = close;
                        continue;
                    }
                }
                body += line[i];
            }
        }
        p = e + 1;
    }
    for (const char* br : {"【", "】"}) {
        size_t at;
        while ((at = name.find(br)) != std::string::npos) name.erase(at, strlen(br));
    }
    sq_newtable(v);
    sq_pushstring(v, "text", -1);
    sq_pushinteger(v, utf8_count(body));
    sq_newslot(v, -3, SQFalse);
    sq_pushstring(v, "name", -1);
    sq_pushinteger(v, utf8_count(name));
    sq_newslot(v, -3, SQFalse);
    return 1;
}

std::mt19937& rng() {
    // DIESEL_SEED=<n>: the same random draws every run (tests).
    static std::mt19937 r{getenv("DIESEL_SEED") ? unsigned(atol(getenv("DIESEL_SEED"))) : std::random_device{}()};
    return r;
}

SQInteger fn_SetClearTrue(HSQUIRRELVM v) {
    fprintf(stdout, "[app] SetClearTrue(%d) (no effect)\n", argi(v, 2));
    return 0;
}

SQInteger fn_RandomI(HSQUIRRELVM v) {
    int a = argi(v, 2), b = argi(v, 3);
    if (b < a) std::swap(a, b);
    return ret(v, std::uniform_int_distribution<int>(a, b)(rng()));
}

SQInteger fn_RandomF(HSQUIRRELVM v) {
    float a = argf(v, 2), b = argf(v, 3);
    if (b < a) std::swap(a, b);
    return ret(v, std::uniform_real_distribution<float>(a, b)(rng()));
}

SQInteger fn_GetSavePathRoot(HSQUIRRELVM v) { return ret(v, H(v).options().save_root); }

// ---- system requests -------------------------------------------------------------
// RebootRequest: restart of the game, when its scripts ask for it (after saving
// their global state); done in place like the original, see
// ScriptHost::request_reboot.
// SystemCall: the scripts open web pages (http:// and https:// only, for
// example the support and official sites from the options) in the system's
// browser (SDL_OpenURL: ACTION_VIEW intent on Android, the default browser on
// a Mac); test runs only log them. Anything else (F1 opens the save folder in
// Explorer) is logged, not run.
SQInteger fn_RebootRequest(HSQUIRRELVM v) {
    fprintf(stdout, "[system] RebootRequest: the game asks to restart itself\n");
    H(v).note_feature("system: restart of the game process");
    H(v).request_reboot();
    return retb(v, true);  // the original returns 1
}

SQInteger fn_SystemCall(HSQUIRRELVM v) {
    std::string cmd = sq_gettop(v) >= 2 ? args(v, 2) : std::string();
    H(v).note_feature("system: command");
    const bool web = (cmd.rfind("http://", 0) == 0 || cmd.rfind("https://", 0) == 0) &&
                     std::none_of(cmd.begin(), cmd.end(), [](char c) { return c >= 0 && c <= ' '; });
    if (!web) {
        fprintf(stdout, "[system] SystemCall(%s): not run (not a web page)\n", cmd.c_str());
        return ret(v, -1);  // the scripts take 0 as success
    }
    const auto& open = H(v).options().open_url;
    if (!open) {
        fprintf(stdout, "[system] SystemCall(%s): web page, would open (test run)\n", cmd.c_str());
        return ret(v, 0);
    }
    bool ok = open(cmd);
    fprintf(stdout, "[system] SystemCall(%s): web page %s\n", cmd.c_str(), ok ? "opened" : "could not be opened");
    return ret(v, ok ? 0 : -1);
}

// FileDelete(path): the scripts delete save files (for example from the save
// menu). Only files below the save folder are deleted.
SQInteger fn_FileDelete(HSQUIRRELVM v) {
    std::string path = windows_save_path(v, args(v, 2));
    H(v).note_feature("file deletion");
    if (!in_save_root(v, path)) {
        fprintf(stdout, "[system] FileDelete outside the save folder refused: %s\n", path.c_str());
        return retb(v, false);
    }
    bool ok = remove(path.c_str()) == 0;
    fprintf(stdout, "[file] deleted %s%s\n", path.c_str(), ok ? "" : " (failed or absent)");
    return retb(v, ok);
}

void set_global_float(HSQUIRRELVM v, const std::string& k, float f) {
    sq_pushroottable(v);
    sq_pushstring(v, k.c_str(), -1);
    sq_pushfloat(v, f);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);
}

void set_global_int(HSQUIRRELVM v, const char* k, int n) {
    sq_pushroottable(v);
    sq_pushstring(v, k, -1);
    sq_pushinteger(v, n);
    sq_newslot(v, -3, SQFalse);
    sq_pop(v, 1);
}

}  // namespace

bool path_in_save_root(HSQUIRRELVM v, const std::string& path) { return in_save_root(v, path); }
std::string save_path_from_windows(HSQUIRRELVM v, const std::string& path) { return windows_save_path(v, path); }

bool nut_file_stream(HSQUIRRELVM v, const std::string& nut_name, bool writing, FileStream& out,
                     HSQOBJECT* keep) {
    SQInteger top = sq_gettop(v);
    auto fail = [&] { sq_settop(v, top); return false; };
    // LoadVMState puts the load file in the root table; otherwise ask the nut manager.
    sq_pushroottable(v);
    sq_pushstring(v, nut_name.c_str(), -1);
    if (SQ_FAILED(sq_rawget(v, -2)) || sq_gettype(v, -1) != OT_INSTANCE) {
        sq_settop(v, top);
        sq_pushroottable(v);
        sq_pushstring(v, "g_NutManager", -1);
        if (SQ_FAILED(sq_get(v, -2))) return fail();
        sq_pushstring(v, "get", -1);
        if (SQ_FAILED(sq_get(v, -2))) return fail();
        sq_push(v, -2);
        sq_pushstring(v, nut_name.c_str(), -1);
        if (SQ_FAILED(sq_call(v, 2, SQTrue, SQTrue))) return fail();
        if (sq_gettype(v, -1) != OT_INSTANCE) return fail();
    }
    sq_resetobject(keep);
    sq_getstackobj(v, -1, keep);
    sq_pushstring(v, "m_File", -1);
    if (SQ_FAILED(sq_get(v, -2))) return fail();
    SQUserPointer up = nullptr;
    if (SQ_FAILED(sq_getinstanceup(v, -1, &up, nullptr)) || !up) return fail();
    File* f = static_cast<File*>(up);
    if (f->mode != (writing ? kFileWrite : kFileRead)) return fail();
    sq_addref(v, keep);
    out.data = &f->data;
    out.pos = &f->pos;
    sq_settop(v, top);
    return true;
}

DisplayConfig& display_config() {
    static DisplayConfig c;
    return c;
}

void register_core_natives(ScriptHost& host, HSQUIRRELVM v) {
    read_settings(host.vfs());
    load_system_config(host.options().save_root + "/diesel-system.ini");

    // Engine globals the scripts expect.
    for (int i = 1; i <= 16; ++i) set_global_float(v, "SQMATH_RET_" + std::to_string(i), 0);
    for (const char* p : {"SQMATH_V3_1_", "SQMATH_V3_2_"})
        for (const char* c : {"X", "Y", "Z"}) set_global_float(v, std::string(p) + c, 0);
    for (const char* p : {"SQMATH_Q_1_", "SQMATH_Q_2_"})
        for (const char* c : {"W", "X", "Y", "Z"}) set_global_float(v, std::string(p) + c, 0);
    set_global_int(v, "FILE_OPEN_MODE_READ", kFileRead);
    set_global_int(v, "FILE_OPEN_MODE_WRITE", kFileWrite);

    std::vector<Method> app_methods = {
        {"getMilliTime", app_getMilliTime},
        {"getSystemTime", app_getSystemTime},
        {"getFrameSpeed", app_getFrameSpeed},
        {"getFrameRate", app_getFrameRate},
        {"getConfig_FrameRate", app_getFrameRate},
        {"getPlatformName", app_getPlatformName},
        {"getProductName", app_getProductName},
        {"isFullScreen", app_isFullScreen},
        {"getConfig_FullScreen", app_isFullScreen},
        {"setWindowTitle", app_setWindowTitle},
        {"getCursorPosition", app_getCursorPosition},
        {"getMouseMove", app_getMouseMove},
        {"getMouseButtonStateL", app_getMouseButtonStateL},
        {"getMouseButtonStateR", app_getMouseButtonStateR},
        {"getMouseWheelState", app_getMouseWheelState},
        {"clearMouseInput", app_clearMouseInput},
        {"getKeyState", app_getKeyState},
        {"isKeyDown", app_isKeyDown},
        {"getTouchContactNum", app_getTouchContactNum},
        {"getTouchState", app_getTouchState},
        {"isTouchMoving", app_isTouchMoving},
        {"getTouchMove", app_getTouchMove},
        {"getTouchPosition", app_getTouchPosition},
        {"getTouchVelocity", app_getTouchVelocity},
        {"getTouchTime", app_getTouchTime},
        {"getGamepadButtonState", app_zero},
        {"isButtonDown", app_zero},
        {"exit", app_exit},
        {"createDirectory", app_createDirectory},
        {"getFileTime", app_getFileTime},
        {"loadSystemFont", app_loadSystemFont},
        {"loadFont", app_loadFont},
        {"mountFile", app_true},
        {"isMounted", app_true},
        {"setMaxFrameTime", app_nothing},
        {"setCursor", app_setCursor},
        {"getCursor", app_getCursor},
        {"setCloseCallback", app_setCloseCallback},
        {"setConfig_FullScreen", app_setConfig_FullScreen},
        {"getConfig_ScreenSize", app_getConfig_ScreenSize},
        {"setConfig_ScreenSize", app_setConfig_ScreenSize},
        {"getConfig_FixedAspect", app_getConfig_FixedAspect},
        {"setConfig_FixedAspect", app_setConfig_FixedAspect},
        {"applySystemConfig", app_applySystemConfig},
        {"saveSystemConfig", app_saveSystemConfig},
        {"loadSystemConfig", app_loadSystemConfig},
        // No font cache to empty (glyphs stay in the atlas).
        {"clearFontCache", app_nothing},
        {"clearTouchInput", app_clearTouchInput},
    };
    for (const Method& m : app_sound_methods()) app_methods.push_back(m);
    define_class<App>(v, "SQApp", app_methods);

    define_class<File>(v, "SQFile", {
        {"open", file_open},
        {"close", file_close},
        {"readString", file_readString},
        {"readInteger", file_readInteger},
        {"readFloat", file_readFloat},
        {"writeString", file_writeString},
        {"writeInteger", file_writeInteger},
        {"writeFloat", file_writeFloat},
        {"getFileSize", file_getFileSize},
        {"seekStart", file_seekStart},
        {"seekEnd", file_seekEnd},
        {"seek", file_seek},
        {"getFilePosition", file_getFilePosition},
        {"setStringCodePage", app_nothing},
    });

    define_class<Action>(v, "SQAction1D", {
        {"setAction", act_setAction},
        {"isActive", act_isActive},
        {"getNow", act_getNow},
        {"getNowNoPower", act_getNowNoPower},
        {"getSrc", act_getSrc},
        {"getDst", act_getDst},
        {"getTimer", act_getTimer},
        {"getActionTime", act_getActionTime},
        {"getPower", act_getPower},
        {"getTimeScale", act_getTimeScale},
        {"getRate", act_getRate},
        {"setTimer", act_setTimer},
        {"resetTimer", act_resetTimer},
        {"setPower", act_setPower},
        {"setTimeScale", act_setTimeScale},
        {"setTempo", act_setTempo},
        {"setSrc", act_setSrc},
        {"setDst", act_setDst},
        {"setActionTime", act_setActionTime},
        {"setNow", act_setNow},
        {"resetNow", act_resetNow},
    });

    register_sprite_natives(host, v);
    register_camera_natives(host, v);
    register_text_natives(host, v);
    register_sound_natives(host, v);
    register_save_natives(host, v);

    define_class<Process>(v, "SQProcess", {
        {"getFunctionName", proc_getFunctionName},
    });

    // SetClearTrue(n): called by the scripts after they write their global
    // data. What the original exe does with it was not looked into (a Steam
    // achievement?); here it does nothing.
    define_function(v, "SetClearTrue", fn_SetClearTrue);
    define_function(v, "RebootRequest", fn_RebootRequest);
    define_function(v, "SystemCall", fn_SystemCall);
    define_function(v, "FileDelete", fn_FileDelete);

    host.bind_after_load("CountTextLength", fn_CountTextLength);
    host.bind_after_load("RandomI", fn_RandomI);
    host.bind_after_load("RandomF", fn_RandomF);
    host.bind_after_load("GetSavePathRoot", fn_GetSavePathRoot);
}

void reset_engine_state() {
    size_t sounds = reset_sound_state();
    reset_generic_props();
    size_t sprites = all_sprites().size(), texts = live_texts();
    fprintf(stdout, "[reboot] engine reset: %zu sprites, %zu texts, %zu sounds left after the VM\n", sprites,
            texts, sounds);
}

}  // namespace diesel
