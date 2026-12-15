// SQSprite: 2-D sprites (images, plain colours, movies, screen captures).
//
// Movies are decoded by FFmpeg (video.h) and their sound goes to the mixer.
// The many filters (blur, ripple, sepia...) are not drawn yet: they keep their
// state through the generic members so scripts run.
#include <algorithm>
#include <cstdio>
#include <map>
#include <memory>
#include <cmath>
#include <cstdlib>
#include <string>

#include "bind.h"
#include "input.h"
#include "natives.h"
#include "nodes.h"
#include "script.h"
#include "sprite.h"
#include "audio.h"
#include "video.h"

namespace diesel {

struct MovieState {
    std::string file;
    Vfs* vfs = nullptr;  // the file is read as it plays: one stream for the picture, one for the sound
    std::unique_ptr<VideoDecoder> dec;
    std::shared_ptr<Voice> voice;
    bool has_audio = true;
    bool playing = false, paused = false, loop = false, stopping = false;
    double clock_ms = 0;         // position of the picture (ms)
    int64_t duration = 0;
    int64_t seek_ms = 0;         // start point of the next play()
    int64_t last_audio_pos = -1;
    Action1D volume, fader;
    float fadein_time = 0, fadeout_time = 0;
    int fadein_tempo = 0, fadeout_tempo = 0;
    std::vector<std::string> groups;

    MovieState() {
        volume.set(1, 1, 0, 0);
        fader.set(1, 1, 0, 0);
    }
    ~MovieState() { audio_stop(voice); }
};

namespace {

Sprite& S(HSQUIRRELVM v) { return self<SpriteObj>(v)->s; }

struct MaskObj : SpriteObj {
    explicit MaskObj(HSQUIRRELVM v) : SpriteObj(v) { s.is_mask = true; }
};

// DIESEL_TRACE=<part of a name>: logs moves, fades, scales, transitions, shakes and blend modes of the matching sprites with the
// script call stack (debugging aid).
void trace(HSQUIRRELVM v, const Sprite& s, const char* what, float a, float b) {
    static const char* pat = getenv("DIESEL_TRACE");
    if (!pat || s.name.find(pat) == std::string::npos) return;
    fprintf(stdout, "[trace] %s %s (%g, %g)", s.name.c_str(), what, a, b);
    SQStackInfos si;
    for (SQInteger lvl = 1; lvl < 6 && SQ_SUCCEEDED(sq_stackinfos(v, lvl, &si)); ++lvl)
        fprintf(stdout, " <- %s:%d", si.funcname ? si.funcname : "?", int(si.line));
    fputc('\n', stdout);
}

// Scripts pass "media/<file>"; the extension is sometimes left out.
std::shared_ptr<Texture> texture_for(HSQUIRRELVM v, const std::string& file) {
    // Save thumbnails: "file:///" + a path in the save folder.
    const std::string disk = "file:///";
    if (file.rfind(disk, 0) == 0) {
        std::string path = save_path_from_windows(v, file.substr(disk.size()));
        if (!path.empty() && path[0] != '/' && !path_in_save_root(v, path)) path = "/" + path;
        if (!path_in_save_root(v, path)) {
            fprintf(stderr, "[sprite] image outside the save folder refused: %s\n", file.c_str());
            return nullptr;
        }
        return load_texture_file(path);  // missing file: empty slot, not an error
    }
    Vfs& vfs = host_of(v)->vfs();
    if (vfs.exists(file)) return load_texture(vfs, file);
    if (vfs.exists(file + ".png")) return load_texture(vfs, file + ".png");
    fprintf(stderr, "[sprite] missing image %s\n", file.c_str());
    return nullptr;
}

// create(file, u, v, w, h): -1 for the whole image. Returns 0, or -1 on failure.
// "suf://<name>": the picture of another sprite, by name. In the original
// (totono_Steam.exe 0x46e320 and the sprite native at 0x4df1c0) a named
// screen copy or surface registers its texture as "suf://" + name in the
// texture manager, and create() with that name gets the same texture. Only
// e1165c uses it, on a screen copy (createScreen). Returns true when handled.
bool create_from_surface(HSQUIRRELVM v, Sprite& s, const std::string& file) {
    const std::string pre = "suf://";
    if (file.rfind(pre, 0) != 0) return false;
    const std::string name = file.substr(pre.size());
    Sprite* src = nullptr;
    for (Sprite* o : all_sprites())
        if (o != &s && o->name == name) src = o;
    host_of(v)->note_feature("surface by name (suf://)");
    if (!src) {
        fprintf(stderr, "[sprite] no sprite named %s for %s\n", name.c_str(), file.c_str());
        return true;
    }
    if (src->capture_pending) {  // the copy is taken at the next draw: take the same one
        s.kind = SpriteKind::Screen;
        s.tex.reset();
        s.capture_pending = true;
    } else if (src->tex) {
        s.kind = SpriteKind::Image;
        s.tex = src->tex;
    } else {
        fprintf(stderr, "[sprite] %s: not a picture (surface targets are not shared yet)\n", file.c_str());
        return true;
    }
    s.src_x = src->src_x, s.src_y = src->src_y, s.src_w = src->src_w, s.src_h = src->src_h;
    s.width = src->width, s.height = src->height;
    return true;
}

SQInteger sp_create(HSQUIRRELVM v) {
    Sprite& s = S(v);
    if (create_from_surface(v, s, args(v, 2))) return ret(v, s.kind == SpriteKind::Empty ? -1 : 0);
    auto tex = texture_for(v, args(v, 2));
    if (!tex) return ret(v, -1);
    int u = argi(v, 3, -1), vv = argi(v, 4, -1), w = argi(v, 5, -1), h = argi(v, 6, -1);
    s.kind = SpriteKind::Image;
    s.tex = tex;
    s.src_x = u < 0 ? 0 : float(u);
    s.src_y = vv < 0 ? 0 : float(vv);
    s.src_w = w < 0 ? float(tex->w) - s.src_x : float(w);
    s.src_h = h < 0 ? float(tex->h) - s.src_y : float(h);
    s.width = s.src_w;
    s.height = s.src_h;
    return ret(v, 0);
}

SQInteger sp_createColor(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.kind = SpriteKind::Color;
    s.tex.reset();
    s.width = float(argi(v, 2));
    s.height = float(argi(v, 3));
    for (auto& c : s.color)
        for (int ch = 0; ch < 3; ++ch) c[ch].set(argf(v, 4 + ch), argf(v, 4 + ch), 0, 0);
    return ret(v, 0);
}

// createMovie(file, alpha): opens the movie (WMV) and sizes the sprite; nothing
// is shown until play(). Returns 0, or -1 when the file cannot be decoded.
SQInteger sp_createMovie(HSQUIRRELVM v) {
    Sprite& s = S(v);
    std::string file = args(v, 2);
    if (argi(v, 3, 0) != 0) fprintf(stdout, "[sprite] movie %s: alpha flag ignored\n", file.c_str());
    Vfs& vfs = host_of(v)->vfs();
    auto data = vfs.open_stream(file);
    if (!data) {
        fprintf(stderr, "[sprite] missing movie %s\n", file.c_str());
        return ret(v, -1);
    }
    auto m = std::make_shared<MovieState>();
    m->file = file;
    m->vfs = &vfs;
    m->dec = std::make_unique<VideoDecoder>();
    if (!m->dec->open(data)) {
        fprintf(stderr, "[sprite] cannot decode movie %s\n", file.c_str());
        return ret(v, -1);
    }
    m->duration = m->dec->duration_ms();
    m->has_audio = m->dec->has_audio();
    auto tex = std::make_shared<Texture>();
    tex->path = file;
    tex->w = m->dec->width();
    tex->h = m->dec->height();
    tex->keep_pixels = true;  // a new picture is uploaded each frame
    s.kind = SpriteKind::Movie;
    s.tex = tex;
    s.src_x = s.src_y = 0;
    s.width = s.src_w = float(tex->w);
    s.height = s.src_h = float(tex->h);
    s.movie = m;
    return ret(v, 0);
}

// createScreen(x, y, w, h): a copy of that part of the screen (taken by the
// renderer before it draws the next frame).
SQInteger sp_createScreen(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.kind = SpriteKind::Screen;
    s.tex.reset();
    s.capture_pending = true;
    s.src_x = float(argi(v, 2));
    s.src_y = float(argi(v, 3));
    // w or h <= 0: up to the edge of the screen. The size must be right at once:
    // the scripts centre the sprite from getSize() before the capture is taken.
    int w = argi(v, 4), h = argi(v, 5);
    s.width = s.src_w = float(w > 0 ? w : 1024 - int(s.src_x));
    s.height = s.src_h = float(h > 0 ? h : 576 - int(s.src_y));
    return ret(v, 0);
}

// saveImage(path, w, h, format): the sprite's image scaled to w x h, as PNG
// (the game's own save thumbnails, thum.npf, are PNG files).
SQInteger sp_saveImage(HSQUIRRELVM v) {
    Sprite& s = S(v);
    std::string path = args(v, 2);
    if (!path_in_save_root(v, path)) {
        fprintf(stderr, "[sprite] saveImage outside the save folder refused: %s\n", path.c_str());
        return retb(v, false);
    }
    if (!s.tex || s.tex->rgba.empty()) {
        fprintf(stderr, "[sprite] saveImage: no pixels for %s\n", s.name.c_str());
        return retb(v, false);
    }
    return retb(v, save_png(path, *s.tex, argi(v, 3), argi(v, 4)));
}

SQInteger sp_createScene(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.kind = SpriteKind::Scene;
    s.width = float(argi(v, 4));
    s.height = float(argi(v, 5));
    return ret(v, 0);
}

SQInteger sp_setPriority(HSQUIRRELVM v) { S(v).priority = argi(v, 2); return 0; }
SQInteger sp_getPriority(HSQUIRRELVM v) { return ret(v, S(v).priority); }

SQInteger sp_move(HSQUIRRELVM v) {
    Sprite& s = S(v);
    float t = argf(v, 4);
    int tp = argi(v, 5);
    trace(v, s, "move", argf(v, 2), argf(v, 3));
    s.x.set(s.x.now_np, argf(v, 2), t, tp);
    s.y.set(s.y.now_np, argf(v, 3), t, tp);
    return 0;
}

SQInteger sp_move3D(HSQUIRRELVM v) {
    Sprite& s = S(v);
    float t = argf(v, 5);
    int tp = argi(v, 6);
    s.x.set(s.x.now_np, argf(v, 2), t, tp);
    s.y.set(s.y.now_np, argf(v, 3), t, tp);
    s.z.set(s.z.now_np, argf(v, 4), t, tp);
    return 0;
}

SQInteger sp_getMove(HSQUIRRELVM v) {
    Sprite& s = S(v);
    return ret_vec3(v, s.x.now_np, s.y.now_np, s.z.now_np);
}

SQInteger sp_getSize(HSQUIRRELVM v) { return ret_vec2(v, S(v).width, S(v).height); }

SQInteger sp_isMoving(HSQUIRRELVM v) {
    Sprite& s = S(v);
    // As the original (CSprite at 0x44edd0): the move, the Bezier path or the
    // spline (not done yet) still running.
    return retb(v, s.x.active || s.y.active || s.z.active || s.bezier.active);
}

// ---- Bezier paths ----------------------------------------------------------
// Read in totono_Steam.exe (Diesel::CBezier<Vector3D>, vtable 0x5b42c0; CSprite
// methods 0x44efa0 reset, 0x44eff0 add a point, 0x44f000 begin; position
// 0x4575c0). The points form cubic segments of 4 points each (CCommand's
// BezierMove repeats the last point of a segment as the first of the next
// one); with n points, n > 2 and n a multiple of 4, beginBezier(time, tempo)
// runs an action from 0 to 1 (tempo above 60 counts as 0); progress p falls in
// segment i = floor(p * n / 4) at t = p * n / 4 - i, and the position is the
// usual cubic (1-t)^3 P0 + 3(1-t)^2 t P1 + 3(1-t) t^2 P2 + t^3 P3. While the
// action runs, and on the frame it ends (last point), this position replaces
// the sprite's. Another number of points: the sprite jumps to the last point.

void bezier_point(const Sprite& s, float p, float& x, float& y, float& z) {
    const std::vector<float>& b = s.bezier_pts;
    const size_t n = b.size() / 3, segs = n / 4;
    if (segs == 0) return;
    float f = std::clamp(p, 0.f, 1.f) * float(segs);
    size_t i = size_t(f);
    if (i >= segs) {
        x = b[(n - 1) * 3], y = b[(n - 1) * 3 + 1], z = b[(n - 1) * 3 + 2];
        return;
    }
    float t = f - float(i), c = 1 - t;
    float w[4] = {c * c * c, 3 * c * c * t, 3 * c * t * t, t * t * t};
    x = y = z = 0;
    for (int k = 0; k < 4; ++k) {
        const float* q = &b[(i * 4 + k) * 3];
        x += w[k] * q[0], y += w[k] * q[1], z += w[k] * q[2];
    }
}

void bezier_place(Sprite& s, float p) {
    float x = s.x.now_np, y = s.y.now_np, z = s.z.now_np;
    bezier_point(s, p, x, y, z);
    s.x.set(x, x, 0, 0);
    s.y.set(y, y, 0, 0);
    s.z.set(z, z, 0, 0);
}

SQInteger sp_resetBezier(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.bezier_pts.clear();
    if (s.bezier.active) s.bezier.set(1, 1, 0, 0);  // stopped where it was
    s.bezier_running = false;
    return 0;
}

SQInteger sp_setBezier(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.bezier_pts.insert(s.bezier_pts.end(), {argf(v, 2), argf(v, 3), argf(v, 4, s.z.now_np)});
    return 0;
}

SQInteger sp_beginBezier(HSQUIRRELVM v) {
    Sprite& s = S(v);
    const size_t n = s.bezier_pts.size() / 3;
    if (n == 0) return 0;
    if (n <= 2 || n % 4 != 0) {  // not a set of cubic segments: last point
        const float* q = &s.bezier_pts[(n - 1) * 3];
        s.x.set(q[0], q[0], 0, 0), s.y.set(q[1], q[1], 0, 0), s.z.set(q[2], q[2], 0, 0);
        return 0;
    }
    int tempo = argi(v, 3);
    if (tempo > 60) tempo = 0;
    float time = float(argi(v, 2));
    trace(v, s, "bezier", time, float(n));
    s.bezier.set(0, 1, time, tempo);
    s.bezier.time_scale = s.time_scale;
    s.bezier_running = true;
    bezier_place(s, s.bezier.now_np);
    if (!s.bezier.active) s.bezier_running = false;  // no time: already at the end
    return 0;
}

SQInteger sp_getBezierTimer(HSQUIRRELVM v) { return ret(v, S(v).bezier.timer); }
SQInteger sp_setBezierTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.bezier.set_timer(argf(v, 2));
    return 0;
}

SQInteger sp_fade(HSQUIRRELVM v) {
    Sprite& s = S(v);
    trace(v, s, "fade", argf(v, 2), argf(v, 3));
    s.alpha.set(s.alpha.now_np, argf(v, 2), argf(v, 3), argi(v, 4));
    return 0;
}
SQInteger sp_getFade(HSQUIRRELVM v) { return ret(v, S(v).alpha.now_np); }
SQInteger sp_isFading(HSQUIRRELVM v) { return retb(v, S(v).alpha.active); }

SQInteger sp_scale(HSQUIRRELVM v) {
    Sprite& s = S(v);
    float t = argf(v, 4);
    int tp = argi(v, 5);
    trace(v, s, "scale", argf(v, 2), argf(v, 3));
    s.scale_x.set(s.scale_x.now_np, argf(v, 2), t, tp);
    s.scale_y.set(s.scale_y.now_np, argf(v, 3), t, tp);
    return 0;
}
SQInteger sp_getScale(HSQUIRRELVM v) { return ret_vec2(v, S(v).scale_x.now_np, S(v).scale_y.now_np); }
SQInteger sp_isScaling(HSQUIRRELVM v) { return retb(v, S(v).scale_x.active || S(v).scale_y.active); }

SQInteger sp_rotate(HSQUIRRELVM v) {
    Sprite& s = S(v);
    float t = argf(v, 5);
    int tp = argi(v, 6);
    s.rot_x.set(s.rot_x.now_np, argf(v, 2), t, tp);
    s.rot_y.set(s.rot_y.now_np, argf(v, 3), t, tp);
    s.rot_z.set(s.rot_z.now_np, argf(v, 4), t, tp);
    return 0;
}
SQInteger sp_getRotate(HSQUIRRELVM v) {
    Sprite& s = S(v);
    return ret_vec3(v, s.rot_x.now_np, s.rot_y.now_np, s.rot_z.now_np);
}
SQInteger sp_isRotating(HSQUIRRELVM v) {
    Sprite& s = S(v);
    return retb(v, s.rot_x.active || s.rot_y.active || s.rot_z.active);
}

SQInteger sp_scroll(HSQUIRRELVM v) {
    Sprite& s = S(v);
    float t = argf(v, 4);
    int tp = argi(v, 5);
    s.scroll_u.set(s.scroll_u.now_np, argf(v, 2), t, tp);
    s.scroll_v.set(s.scroll_v.now_np, argf(v, 3), t, tp);
    return 0;
}
// setUVOffset(u, v): texture offset as a fraction of the picture (CSprite at
// 0x4510e0 stores the pair at +0x620 and hands it to its primitive; the
// scripts pass pixels / size). Added to the texture coordinates when drawing.
SQInteger sp_setUVOffset(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.uv_off_x = argf(v, 2);
    s.uv_off_y = argf(v, 3);
    return 0;
}
SQInteger sp_getUVOffset(HSQUIRRELVM v) { return ret_vec2(v, S(v).uv_off_x, S(v).uv_off_y); }

// setCamera(name, depth, fov): as the original (exe 0x4e0850, then CSprite
// 0x44f7b0), the sprite first leaves any camera, then takes the camera nut of
// that name ("null" or an unknown name: none). Drawn through it from then on
// (projection in sprite.cpp, world_transform).
SQInteger sp_setCamera(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.camera = nullptr;
    s.cam_depth = argf(v, 3, -1);
    s.cam_fov = argf(v, 4, -1);
    std::string name = args(v, 2);
    if (!name.empty() && name != "null") {
        s.camera = find_camera(name);
        if (!s.camera) fprintf(stderr, "[sprite] %s: no camera named %s\n", s.name.c_str(), name.c_str());
        else host_of(v)->note_feature("sprite seen by a 3-D camera");
    }
    return 0;
}

SQInteger sp_getScroll(HSQUIRRELVM v) { return ret_vec2(v, S(v).scroll_u.now_np, S(v).scroll_v.now_np); }

// setColor(num, r, g, b, time, tempo): one corner (0-3), or all of them when
// num is negative (CNutSprite/CNutText.setColor pass -1 for the whole sprite).
SQInteger sp_setColor(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int n = argi(v, 2);
    if (n > 3) return 0;
    float t = argf(v, 6);
    int tp = argi(v, 7);
    for (int c = n < 0 ? 0 : n; c <= (n < 0 ? 3 : n); ++c)
        for (int ch = 0; ch < 3; ++ch) s.color[c][ch].set(s.color[c][ch].now_np, argf(v, 3 + ch), t, tp);
    return 0;
}

SQInteger sp_getColor(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int n = argi(v, 2);
    if (n < 0 || n > 3) n = 0;
    return ret_floats(v, {s.color[n][0].now_np, s.color[n][1].now_np, s.color[n][2].now_np, 1.f});
}

SQInteger sp_setCenter(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.center_x = argf(v, 2);
    s.center_y = argf(v, 3);
    s.center_set = true;
    return 0;
}

SQInteger sp_setPivot(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.pivot_x = argf(v, 2);
    s.pivot_y = argf(v, 3);
    return 0;
}

SQInteger sp_link(HSQUIRRELVM v) {
    Sprite& s = S(v);
    std::string target = args(v, 2);
    Sprite* p = target.empty() ? nullptr : find_sprite(target);
    for (Sprite* q = p; q; q = q->parent)
        if (q == &s) return 0;  // would make a loop
    s.parent = p;
    return 0;
}

SQInteger sp_setBlendMode(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.blend = argi(v, 2);
    host_of(v)->note_feature("blend mode " + std::to_string(s.blend));
    trace(v, s, "blend mode", float(s.blend), 0);
    return 0;
}
SQInteger sp_setErase(HSQUIRRELVM v) { S(v).erase = argi(v, 2) != 0; return 0; }
SQInteger sp_getErase(HSQUIRRELVM v) { return retb(v, S(v).erase); }
SQInteger sp_setTimeScale(HSQUIRRELVM v) { S(v).set_time_scale(argf(v, 2, 1)); return 0; }
SQInteger sp_isDeletedTexture(HSQUIRRELVM v) { return retb(v, false); }

SQInteger sp_setClickable(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.clickable = argi(v, 2) != 0;
    s.check_alpha = argi(v, 3) != 0;
    return 0;
}

// isOver(trigger): the cursor is over the sprite (trigger: it just came in).
SQInteger sp_isOver(HSQUIRRELVM v) {
    Sprite& s = S(v);
    return retb(v, argi(v, 2) ? (s.over && !s.over_prev) : s.over);
}

// isDown(trigger): left button pressed on the sprite (trigger: this frame only).
SQInteger sp_isDown(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int st = input().mouse_l.state;
    bool down = argi(v, 2) ? st == MouseDown : (st == MouseDown || st == MouseHold);
    return retb(v, s.over && down);
}

SQInteger sp_isUp(HSQUIRRELVM v) { return retb(v, S(v).over && input().mouse_l.state == MouseUp); }

// ---- transitions ------------------------------------------------------------

// transition(src, dst, rate, file, time, tempo): src, dst and rate in 0..1
// (the command layer divides thousandths). An empty file means a plain fade.
SQInteger sp_transition(HSQUIRRELVM v) {
    Sprite& s = S(v);
    std::string file = args(v, 5);
    if (file != s.trans_file) {
        s.trans_file = file;
        s.trans_rule = file.empty() ? nullptr : texture_for(v, file);
    }
    s.trans_rate = std::max(argf(v, 4), 0.f);
    host_of(v)->note_feature(file.empty() ? "transition (fade)" : "transition (rule image)");
    trace(v, s, ("transition " + file).c_str(), argf(v, 2), argf(v, 3));
    s.trans.set(argf(v, 2), argf(v, 3), argf(v, 6), argi(v, 7));
    return 0;
}
SQInteger sp_isTransitioning(HSQUIRRELVM v) { return retb(v, S(v).trans.active); }
SQInteger sp_getTransitionFilename(HSQUIRRELVM v) { return ret(v, S(v).trans_file); }

// ---- shakes -------------------------------------------------------------------

// Member x or y of a vector passed by the scripts (Vector3D instance or table).
float vec_field(HSQUIRRELVM v, SQInteger idx, const char* key) {
    SQFloat f = 0;
    sq_pushstring(v, key, -1);
    if (SQ_SUCCEEDED(sq_get(v, idx))) {
        SQObjectType t = sq_gettype(v, -1);
        if (t == OT_FLOAT) sq_getfloat(v, -1, &f);
        else if (t == OT_INTEGER) {
            SQInteger i = 0;
            sq_getinteger(v, -1, &i);
            f = SQFloat(i);
        }
        sq_pop(v, 1);
    }
    return float(f);
}

// shake(start, end, frequency, interpolation, time, tempo, beattempo): start and
// end are amplitudes (pixels). `frequency` is taken as the period in ms (the
// scenario passes about one frame, 17) and a non-zero `interpolation` as a
// smooth move between offsets; both are guesses.
SQInteger shake_common(HSQUIRRELVM v, bool random) {
    Sprite& s = S(v);
    float t = argf(v, 6);
    int tp = argi(v, 7);
    trace(v, s, random ? "randomShake" : "shake", vec_field(v, 2, "x"), argf(v, 6));
    s.shake_random = random;
    s.shake_period = argf(v, 4);
    s.shake_smooth = argi(v, 5) != 0;
    s.shake_x.set(vec_field(v, 2, "x"), vec_field(v, 3, "x"), t, tp);
    s.shake_y.set(vec_field(v, 2, "y"), vec_field(v, 3, "y"), t, tp);
    return 0;
}
SQInteger sp_shake(HSQUIRRELVM v) { return shake_common(v, false); }
SQInteger sp_randomShake(HSQUIRRELVM v) { return shake_common(v, true); }
SQInteger sp_isShaking(HSQUIRRELVM v) { return retb(v, S(v).shake_x.active || S(v).shake_y.active); }
SQInteger sp_getShakeTimer(HSQUIRRELVM v) { return ret(v, S(v).shake_x.timer); }
SQInteger sp_setShakeTimer(HSQUIRRELVM v) {
    S(v).shake_x.set_timer(argf(v, 2));
    S(v).shake_y.set_timer(argf(v, 2));
    return 0;
}

// ---- action timers (save and load) ------------------------------------------
//
// The save scripts store get<Action>Timer() of each node and, after replaying
// the last action on load, set<Action>Timer(t) to resume it where it was.

void set_timers(std::initializer_list<Action1D*> acts, float t) {
    for (Action1D* a : acts)
        if (a->time > 0) a->set_timer(t);
}
float timer_of(std::initializer_list<const Action1D*> acts) {
    float t = 0;
    for (const Action1D* a : acts) t = std::max(t, a->timer);
    return t;
}

SQInteger sp_getFadeTimer(HSQUIRRELVM v) { return ret(v, S(v).alpha.timer); }
SQInteger sp_setFadeTimer(HSQUIRRELVM v) { set_timers({&S(v).alpha}, argf(v, 2)); return 0; }
SQInteger sp_getMoveTimer(HSQUIRRELVM v) { Sprite& s = S(v); return ret(v, timer_of({&s.x, &s.y, &s.z})); }
SQInteger sp_setMoveTimer(HSQUIRRELVM v) { Sprite& s = S(v); set_timers({&s.x, &s.y, &s.z}, argf(v, 2)); return 0; }
SQInteger sp_getScaleTimer(HSQUIRRELVM v) { Sprite& s = S(v); return ret(v, timer_of({&s.scale_x, &s.scale_y})); }
SQInteger sp_setScaleTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    set_timers({&s.scale_x, &s.scale_y}, argf(v, 2));
    return 0;
}
SQInteger sp_getRotateTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    return ret(v, timer_of({&s.rot_x, &s.rot_y, &s.rot_z}));
}
SQInteger sp_setRotateTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    set_timers({&s.rot_x, &s.rot_y, &s.rot_z}, argf(v, 2));
    return 0;
}
SQInteger sp_getScrollTimer(HSQUIRRELVM v) { Sprite& s = S(v); return ret(v, timer_of({&s.scroll_u, &s.scroll_v})); }
SQInteger sp_setScrollTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    set_timers({&s.scroll_u, &s.scroll_v}, argf(v, 2));
    return 0;
}
SQInteger sp_getTransitionTimer(HSQUIRRELVM v) { return ret(v, S(v).trans.timer); }
SQInteger sp_setTransitionTimer(HSQUIRRELVM v) { set_timers({&S(v).trans}, argf(v, 2)); return 0; }

// getColorTimer(num) / setColorTimer(num, t): one corner, all four when num < 0.
SQInteger sp_getColorTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int n = std::clamp(argi(v, 2), 0, 3);
    return ret(v, timer_of({&s.color[n][0], &s.color[n][1], &s.color[n][2]}));
}
SQInteger sp_setColorTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int n = argi(v, 2);
    if (n > 3) return 0;
    for (int c = n < 0 ? 0 : n; c <= (n < 0 ? 3 : n); ++c)
        set_timers({&s.color[c][0], &s.color[c][1], &s.color[c][2]}, argf(v, 3));
    return 0;
}

// Effects that are not drawn yet (splines, split actions): their timers read 0
// and setting them does nothing.
// ---- Movies -------------------------------------------------------------
// play(loop) starts from the beginning (or from the point given by seek);
// pause/onResume hold and continue; stop ends the playback and keeps the last
// picture. The sound track plays as sound type MOVIE (4).

MovieState* M(HSQUIRRELVM v) { return S(v).movie.get(); }

void movie_start_sound(MovieState& m, int64_t from_ms) {
    audio_stop(m.voice);
    m.voice.reset();
    if (!m.has_audio) return;
    m.voice = audio_play(m.vfs->open_stream(m.file), 1, 0, 0, from_ms, m.file);
    if (!m.voice) m.has_audio = false;
    m.last_audio_pos = -1;
}

void movie_play(MovieState& m, int64_t from_ms) {
    m.dec->seek(from_ms);
    m.clock_ms = from_ms;
    m.playing = true;
    m.paused = false;
    m.stopping = false;
    if (m.fadein_time > 0) m.fader.set(0, 1, m.fadein_time, m.fadein_tempo);
    else m.fader.set(1, 1, 0, 0);
    movie_start_sound(m, from_ms);
}

SQInteger sp_play(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m) return 0;
    m->loop = argi(v, 2, 0) != 0;
    movie_play(*m, m->seek_ms);
    m->seek_ms = 0;
    return 0;
}

SQInteger sp_stop(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m) return 0;
    m->playing = false;
    m->paused = false;
    if (m->voice && m->fadeout_time > 0) {
        m->fader.set(m->fader.now, 0, m->fadeout_time, m->fadeout_tempo);
        m->stopping = true;
    } else {
        audio_stop(m->voice);
        m->voice.reset();
    }
    return 0;
}

SQInteger sp_pause(HSQUIRRELVM v) {
    if (MovieState* m = M(v); m && m->playing) m->paused = true;
    return 0;
}
SQInteger sp_onResume(HSQUIRRELVM v) {
    if (MovieState* m = M(v)) m->paused = false;
    return 0;
}
SQInteger sp_setLoop(HSQUIRRELVM v) {
    if (MovieState* m = M(v)) m->loop = argi(v, 2, 0) != 0;
    return 0;
}
SQInteger sp_isPaused(HSQUIRRELVM v) { MovieState* m = M(v); return retb(v, m && m->paused); }
SQInteger sp_isPlaying(HSQUIRRELVM v) { MovieState* m = M(v); return retb(v, m && m->playing); }
SQInteger sp_seek(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m) return 0;
    int64_t ms = std::max(0, argi(v, 2));
    if (m->playing) movie_play(*m, ms);
    else m->seek_ms = ms;
    return 0;
}
SQInteger sp_getDurationTime(HSQUIRRELVM v) { MovieState* m = M(v); return ret(v, m ? int(m->duration) : 0); }
SQInteger sp_getRemainTime(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m || !m->playing) return ret(v, 0);
    return ret(v, int(std::max<int64_t>(0, m->duration - int64_t(m->clock_ms))));
}
SQInteger sp_setVolume(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (m) m->volume.set(m->volume.now, argf(v, 2), argf(v, 3), argi(v, 4));
    return 0;
}
SQInteger sp_getVolume(HSQUIRRELVM v) { MovieState* m = M(v); return ret(v, m ? m->volume.now : 1.f); }
SQInteger sp_getVolumeTimer(HSQUIRRELVM v) { MovieState* m = M(v); return ret(v, m ? m->volume.timer : 0.f); }
SQInteger sp_setVolumeTimer(HSQUIRRELVM v) {
    if (MovieState* m = M(v)) m->volume.set_timer(argf(v, 2));
    return 0;
}
// addSoundGroup(name, priority, minor_volume_rate): only the group volume is
// applied (priorities between groups are not handled).
SQInteger sp_addSoundGroup(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m) return 0;
    std::string g = args(v, 2);
    if (std::find(m->groups.begin(), m->groups.end(), g) == m->groups.end()) m->groups.push_back(g);
    return 0;
}
SQInteger sp_setVolumeControlFadeTime(HSQUIRRELVM v) {
    MovieState* m = M(v);
    if (!m) return 0;
    m->fadein_time = argf(v, 2);
    m->fadein_tempo = argi(v, 3);
    m->fadeout_time = argf(v, 4);
    m->fadeout_tempo = argi(v, 5);
    return 0;
}

// ---- Surfaces and masks --------------------------------------------------
// setSurface(name) / setMask(name): the framework passes the nut name, or the
// string "null" to detach.
std::string target_name(HSQUIRRELVM v) {
    std::string n = args(v, 2);
    return n == "null" ? std::string() : n;
}
SQInteger sp_setSurface(HSQUIRRELVM v) {
    S(v).surface_name = target_name(v);
    if (!S(v).surface_name.empty()) host_of(v)->note_feature("surface (setSurface)");
    return 0;
}
SQInteger sp_setMask(HSQUIRRELVM v) {
    S(v).mask_name = target_name(v);
    if (!S(v).mask_name.empty()) host_of(v)->note_feature("mask (setMask)");
    return 0;
}

// SQSpriteRenderTarget.create(w, h, flag): an empty w x h surface.
SQInteger rt_create(HSQUIRRELVM v) {
    Sprite& s = S(v);
    int w = argi(v, 2), h = argi(v, 3);
    if (w <= 0) w = 1024;
    if (h <= 0) h = 576;
    s.kind = SpriteKind::Surface;
    s.tex.reset();
    s.src_x = s.src_y = 0;
    s.width = s.src_w = float(w);
    s.height = s.src_h = float(h);
    host_of(v)->note_feature("surface (create)");
    return ret(v, 0);
}
SQInteger rt_setDelayRendering(HSQUIRRELVM v) { S(v).delay_rendering = argi(v, 2) != 0; return 0; }
// Custom shader effects and copy targets: not rewritten (no call seen yet).
SQInteger rt_unsupported(HSQUIRRELVM v) {
    host_of(v)->note_feature("surface: unsupported call (custom effect / copy target)");
    return ret(v, 0);
}
SQInteger rt_saveImage(HSQUIRRELVM v) {
    fprintf(stderr, "[sprite] saveImage of a surface not supported (%s)\n", S(v).name.c_str());
    return retb(v, false);
}

SQInteger mask_setDiffuseOnly(HSQUIRRELVM v) {
    S(v).diffuse_only = argi(v, 2) != 0;
    host_of(v)->note_feature(S(v).diffuse_only ? "mask: stencil (diffuse only)" : "mask: image");
    return 0;
}

SQInteger sp_zero(HSQUIRRELVM v) { return ret(v, 0); }

// ---- HSV filter ------------------------------------------------------------
#define HSV_NATIVES(Name, field)                                                           \
    SQInteger sp_set##Name(HSQUIRRELVM v) {                                                \
        Sprite& s = S(v);                                                                  \
        s.field.set(s.field.now_np, argf(v, 2), argf(v, 3), argi(v, 4));                   \
        host_of(v)->note_feature("hsv filter (" #Name ")");                                \
        return 0;                                                                          \
    }                                                                                      \
    SQInteger sp_get##Name(HSQUIRRELVM v) { return ret(v, S(v).field.now_np); }            \
    SQInteger sp_get##Name##Timer(HSQUIRRELVM v) { return ret(v, S(v).field.timer); }      \
    SQInteger sp_set##Name##Timer(HSQUIRRELVM v) { set_timers({&S(v).field}, argf(v, 2)); return 0; }
HSV_NATIVES(ColorHue, hsv_hue)
HSV_NATIVES(ColorSaturation, hsv_sat)
HSV_NATIVES(ColorBrightness, hsv_val)
HSV_NATIVES(ColorGlow, hsv_glow)
#undef HSV_NATIVES

// ---- Picture filters: tones, shading blur, ripple, afterimages -------------
// Power-like filters: set(power, time, tempo), get, timer get/set.
#define POWER_NATIVES(Name, field, feature)                                                \
    SQInteger sp_set##Name(HSQUIRRELVM v) {                                                \
        Sprite& s = S(v);                                                                  \
        s.field.set(s.field.now_np, argf(v, 2), argf(v, 3), argi(v, 4));                   \
        host_of(v)->note_feature(feature);                                                 \
        return 0;                                                                          \
    }                                                                                      \
    SQInteger sp_get##Name(HSQUIRRELVM v) { return ret(v, S(v).field.now_np); }            \
    SQInteger sp_get##Name##Timer(HSQUIRRELVM v) { return ret(v, S(v).field.timer); }      \
    SQInteger sp_set##Name##Timer(HSQUIRRELVM v) { set_timers({&S(v).field}, argf(v, 2)); return 0; }
POWER_NATIVES(NegaposiPower, nega_power, "tone: negative")
POWER_NATIVES(SepiaPower, sepia_power, "tone: sepia")
POWER_NATIVES(ShadingPower, shade_power, "shading blur (setShadingPower)")
#undef POWER_NATIVES

// setMonochromePower(power, cb, cr, time, tempo)
SQInteger sp_setMonochromePower(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.mono_cb = argf(v, 3);
    s.mono_cr = argf(v, 4);
    s.mono_power.set(s.mono_power.now_np, argf(v, 2), argf(v, 5), argi(v, 6));
    host_of(v)->note_feature("tone: monochrome");
    return 0;
}
SQInteger sp_getMonochromePower(HSQUIRRELVM v) { return ret(v, S(v).mono_power.now_np); }
SQInteger sp_getMonochromeCb(HSQUIRRELVM v) { return ret(v, S(v).mono_cb); }
SQInteger sp_getMonochromeCr(HSQUIRRELVM v) { return ret(v, S(v).mono_cr); }
SQInteger sp_getMonochromePowerTimer(HSQUIRRELVM v) { return ret(v, S(v).mono_power.timer); }
SQInteger sp_setMonochromePowerTimer(HSQUIRRELVM v) { set_timers({&S(v).mono_power}, argf(v, 2)); return 0; }

// setShadingParameter(level, density): level SHADE_LEVEL_LOW/MIDDLE/HIGH (0, 2,
// 4), density already divided by 1000 by the scripts.
SQInteger sp_setShadingParameter(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.shade_level = argi(v, 2);
    s.shade_density = argf(v, 3);
    return 0;
}
SQInteger sp_getShadingLevel(HSQUIRRELVM v) { return ret(v, S(v).shade_level); }
SQInteger sp_getShadingDensity(HSQUIRRELVM v) { return ret(v, S(v).shade_density); }

// setRipple(x, y, power, frequency, speed, time, tempo): the three values are
// actions; the centre is set at once.
SQInteger sp_setRipple(HSQUIRRELVM v) {
    Sprite& s = S(v);
    s.ripple_x = argf(v, 2);
    s.ripple_y = argf(v, 3);
    float t = argf(v, 7);
    int tp = argi(v, 8);
    s.ripple_power.set(s.ripple_power.now_np, argf(v, 4), t, tp);
    s.ripple_freq.set(s.ripple_freq.now_np, argf(v, 5), t, tp);
    s.ripple_speed.set(s.ripple_speed.now_np, argf(v, 6), t, tp);
    host_of(v)->note_feature("ripple");
    return 0;
}
SQInteger sp_getRippleCenter(HSQUIRRELVM v) { return ret_vec2(v, S(v).ripple_x, S(v).ripple_y); }
SQInteger sp_getRipplePower(HSQUIRRELVM v) { return ret(v, S(v).ripple_power.now); }
SQInteger sp_getRippleFrequency(HSQUIRRELVM v) { return ret(v, S(v).ripple_freq.now); }
SQInteger sp_getRippleSpeed(HSQUIRRELVM v) { return ret(v, S(v).ripple_speed.now); }
SQInteger sp_getRipplePhase(HSQUIRRELVM v) { return ret(v, S(v).ripple_phase); }
SQInteger sp_setRipplePhase(HSQUIRRELVM v) { S(v).ripple_phase = argf(v, 2); return 0; }
SQInteger sp_getRippleTimer(HSQUIRRELVM v) { return ret(v, S(v).ripple_power.timer); }
SQInteger sp_setRippleTimer(HSQUIRRELVM v) {
    Sprite& s = S(v);
    set_timers({&s.ripple_power, &s.ripple_freq, &s.ripple_speed}, argf(v, 2));
    return 0;
}

// setBlur(on, count, alpha, latency, back) / setBlurMode(mode). The original
// keeps at least one copy and a latency of at least 16 ms.
SQInteger sp_setBlur(HSQUIRRELVM v) {
    Sprite& s = S(v);
    if (!s.blur) s.blur = std::make_unique<Sprite::BlurState>();
    Sprite::BlurState& b = *s.blur;
    b.on = argi(v, 2) != 0;
    b.count = std::max(1, argi(v, 3));
    b.alpha = argf(v, 4);
    b.latency = std::max(16.f, argf(v, 5));
    b.back = argi(v, 6) != 0;
    b.history.clear();
    if (b.on) host_of(v)->note_feature("afterimage (setBlur)");
    return 0;
}
SQInteger sp_setBlurMode(HSQUIRRELVM v) {
    Sprite& s = S(v);
    if (!s.blur) s.blur = std::make_unique<Sprite::BlurState>();
    s.blur->mode = argi(v, 2);
    return 0;
}


SQInteger sp_nothing(HSQUIRRELVM) { return 0; }

}  // namespace

// Advances the movies by `ms` of game time. The picture follows the game clock
// (so that --wav captures stay in step); while the sound track is really being
// mixed, the clock is pulled back to the sound's position when they drift apart.
// Per-frame part of the picture filters: ripple phase, afterimage history.
void update_effects(float ms) {
    for (Sprite* s : all_sprites()) {
        if (s->bezier_running) {  // after the actions: the path wins over a move
            bezier_place(*s, s->bezier.now_np);
            if (!s->bezier.active) s->bezier_running = false;
        }
        float dt = ms * s->time_scale;
        if (s->ripple_power.now != 0 && s->ripple_freq.now != 0 && s->ripple_speed.now != 0) {
            // As the original: the phase (in turns) wraps once past one turn.
            s->ripple_phase += dt * 0.001f * s->ripple_speed.now;
            if (std::fabs(s->ripple_phase) >= 1.f) s->ripple_phase -= float(int(s->ripple_phase));
        }
        if (s->blur && s->blur->on) {
            Sprite::BlurState& b = *s->blur;
            b.clock += dt;
            b.history.push_back({b.clock, world_transform(*s)});
            float keep = b.latency * float(b.count + 1) + 100.f;
            while (b.history.size() > 2 && b.clock - b.history[1].t > keep) b.history.pop_front();
        }
    }
}

void update_movies(float ms) {
    constexpr int kMovieType = 4;  // SOUND_TYPE_MOVIE
    for (Sprite* s : all_sprites()) {
        MovieState* m = s->movie.get();
        if (!m) continue;
        if (m->voice) {
            if (m->stopping && !m->fader.active) {
                audio_stop(m->voice);
                m->voice.reset();
                m->stopping = false;
            } else {
                VoiceControl c;
                c.volume = m->volume.now * m->fader.now * sound_mix_volume(kMovieType, m->groups);
                c.paused = m->paused;
                audio_control(m->voice, c);
            }
        }
        if (!m->playing || m->paused) continue;
        m->clock_ms += ms;
        if (m->voice && audio_playing(m->voice)) {
            int64_t pos = audio_position_ms(m->voice);
            if (m->last_audio_pos >= 0 && pos != m->last_audio_pos && std::abs(double(pos) - m->clock_ms) > 80)
                m->clock_ms = double(pos);
            m->last_audio_pos = pos;
        }
        if (s->tex && m->dec->advance_to(int64_t(m->clock_ms), s->tex->rgba)) s->tex->dirty = true;
        if (m->dec->ended() && m->clock_ms >= m->duration) {
            if (m->loop) {
                movie_play(*m, 0);
            } else {
                m->playing = false;
            }
        }
    }
}

const std::vector<Method>& node_methods() {
    static const std::vector<Method> m = {
        {"setPriority", sp_setPriority},
        {"getPriority", sp_getPriority},
        {"move", sp_move},
        {"move3D", sp_move3D},
        {"getMove", sp_getMove},
        {"getSize", sp_getSize},
        {"isMoving", sp_isMoving},
        {"fade", sp_fade},
        {"getFade", sp_getFade},
        {"isFading", sp_isFading},
        {"scale", sp_scale},
        {"getScale", sp_getScale},
        {"isScaling", sp_isScaling},
        {"rotate", sp_rotate},
        {"getRotate", sp_getRotate},
        {"isRotating", sp_isRotating},
        {"setColor", sp_setColor},
        {"getColor", sp_getColor},
        {"setCenter", sp_setCenter},
        {"setPivot", sp_setPivot},
        {"link", sp_link},
        {"setBlendMode", sp_setBlendMode},
        {"setErase", sp_setErase},
        {"getErase", sp_getErase},
        {"setTimeScale", sp_setTimeScale},
        {"setClickable", sp_setClickable},
        {"isOver", sp_isOver},
        {"isDown", sp_isDown},
        {"isUp", sp_isUp},
        {"serialize", node_serialize},
        {"deserialize", node_deserialize},
        {"transition", sp_transition},
        {"isTransitioning", sp_isTransitioning},
        {"getTransitionFilename", sp_getTransitionFilename},
        {"shake", sp_shake},
        {"randomShake", sp_randomShake},
        {"isShaking", sp_isShaking},
        {"getShakeTimer", sp_getShakeTimer},
        {"setShakeTimer", sp_setShakeTimer},
        {"getFadeTimer", sp_getFadeTimer},
        {"setFadeTimer", sp_setFadeTimer},
        {"getMoveTimer", sp_getMoveTimer},
        {"setMoveTimer", sp_setMoveTimer},
        {"getScaleTimer", sp_getScaleTimer},
        {"setScaleTimer", sp_setScaleTimer},
        {"getRotateTimer", sp_getRotateTimer},
        {"setRotateTimer", sp_setRotateTimer},
        {"getScrollTimer", sp_getScrollTimer},
        {"setScrollTimer", sp_setScrollTimer},
        {"getTransitionTimer", sp_getTransitionTimer},
        {"setTransitionTimer", sp_setTransitionTimer},
        {"getColorTimer", sp_getColorTimer},
        {"setColorHue", sp_setColorHue},
        {"getColorHue", sp_getColorHue},
        {"getColorHueTimer", sp_getColorHueTimer},
        {"setColorHueTimer", sp_setColorHueTimer},
        {"setColorSaturation", sp_setColorSaturation},
        {"getColorSaturation", sp_getColorSaturation},
        {"getColorSaturationTimer", sp_getColorSaturationTimer},
        {"setColorSaturationTimer", sp_setColorSaturationTimer},
        {"setColorBrightness", sp_setColorBrightness},
        {"getColorBrightness", sp_getColorBrightness},
        {"getColorBrightnessTimer", sp_getColorBrightnessTimer},
        {"setColorBrightnessTimer", sp_setColorBrightnessTimer},
        {"setColorGlow", sp_setColorGlow},
        {"getColorGlow", sp_getColorGlow},
        {"getColorGlowTimer", sp_getColorGlowTimer},
        {"setColorGlowTimer", sp_setColorGlowTimer},
        {"setColorTimer", sp_setColorTimer},
        {"getSplineTimer", sp_zero},
        {"setSplineTimer", sp_nothing},
        {"getBezierTimer", sp_getBezierTimer},
        {"setBezierTimer", sp_setBezierTimer},
        {"resetBezier", sp_resetBezier},
        {"setUVOffset", sp_setUVOffset},
        {"getUVOffset", sp_getUVOffset},
        {"setBezier", sp_setBezier},
        {"setBezier3D", sp_setBezier},  // x, y, z
        {"beginBezier", sp_beginBezier},
        {"resetSpline", sp_nothing},
        {"setActionCompatibleMode", sp_nothing},  // no visible effect found yet
        {"setTextureFiltering", sp_nothing},       // always bilinear here
        {"setSurface", sp_setSurface},
        {"setMask", sp_setMask},
        {"setCamera", sp_setCamera},
    };
    return m;
}

void register_sprite_natives(ScriptHost&, HSQUIRRELVM v) {
    std::vector<Method> m = {
        {"create", sp_create},
        {"createSubresource", sp_create},
        {"createColor", sp_createColor},
        {"createMovie", sp_createMovie},
        {"createScreen", sp_createScreen},
        {"saveImage", sp_saveImage},
        {"createScene", sp_createScene},
        {"scroll", sp_scroll},
        {"getScroll", sp_getScroll},
        {"isDeletedTexture", sp_isDeletedTexture},
        {"isPlaying", sp_isPlaying},
        {"play", sp_play},
        {"stop", sp_stop},
        {"pause", sp_pause},
        {"onResume", sp_onResume},
        {"setLoop", sp_setLoop},
        {"isPaused", sp_isPaused},
        {"seek", sp_seek},
        {"getDurationTime", sp_getDurationTime},
        {"getRemainTime", sp_getRemainTime},
        {"getTotalTime", sp_getDurationTime},
        {"setVolume", sp_setVolume},
        {"getVolume", sp_getVolume},
        {"getVolumeTimer", sp_getVolumeTimer},
        {"setVolumeTimer", sp_setVolumeTimer},
        {"addSoundGroup", sp_addSoundGroup},
        {"setVolumeControlFadeTime", sp_setVolumeControlFadeTime},
        // Filters not drawn yet: their timers and phases read 0.
        {"setNegaposiPower", sp_setNegaposiPower},
        {"getNegaposiPower", sp_getNegaposiPower},
        {"setNegaposiPowerTimer", sp_setNegaposiPowerTimer},
        {"setSepiaPower", sp_setSepiaPower},
        {"getSepiaPower", sp_getSepiaPower},
        {"setSepiaPowerTimer", sp_setSepiaPowerTimer},
        {"setMonochromePower", sp_setMonochromePower},
        {"getMonochromePower", sp_getMonochromePower},
        {"getMonochromeCb", sp_getMonochromeCb},
        {"getMonochromeCr", sp_getMonochromeCr},
        {"setMonochromePowerTimer", sp_setMonochromePowerTimer},
        {"setShadingParameter", sp_setShadingParameter},
        {"setShadingPower", sp_setShadingPower},
        {"getShadingPower", sp_getShadingPower},
        {"getShadingLevel", sp_getShadingLevel},
        {"getShadingDensity", sp_getShadingDensity},
        {"setShadingPowerTimer", sp_setShadingPowerTimer},
        {"setRipple", sp_setRipple},
        {"getRippleCenter", sp_getRippleCenter},
        {"getRipplePower", sp_getRipplePower},
        {"getRippleFrequency", sp_getRippleFrequency},
        {"getRippleSpeed", sp_getRippleSpeed},
        {"setRipplePhase", sp_setRipplePhase},
        {"setRippleTimer", sp_setRippleTimer},
        {"setBlur", sp_setBlur},
        {"setBlurMode", sp_setBlurMode},
        {"getColorBalanceTimer", sp_zero},
        {"getDirectionalBlurTimer", sp_zero},
        {"getLensTimer", sp_zero},
        {"getMonochromePowerTimer", sp_getMonochromePowerTimer},
        {"getNegaposiPowerTimer", sp_getNegaposiPowerTimer},
        {"getRadialBlurTimer", sp_zero},
        {"getRasterTimer", sp_zero},
        {"getRasterPhase", sp_zero},
        {"getRippleTimer", sp_getRippleTimer},
        {"getRipplePhase", sp_getRipplePhase},
        {"getSepiaPowerTimer", sp_getSepiaPowerTimer},
        {"getShadingPowerTimer", sp_getShadingPowerTimer},
        {"getSplitActionTimer", sp_zero},
        {"getMoveVertexTimer", sp_zero},
    };
    m.insert(m.end(), node_methods().begin(), node_methods().end());
    define_class<SpriteObj>(v, "SQSprite", m);

    // SQSpriteRenderTarget (CNutSurface): a sprite whose image is drawn by others.
    std::vector<Method> rt = m;
    rt.insert(rt.end(), {  // after the node methods: these win
        {"create", rt_create},
        {"setDelayRendering", rt_setDelayRendering},
        {"createCustomEffect", rt_unsupported},
        {"setCustomEffectParameter", rt_unsupported},
        {"setCopyTarget", rt_unsupported},
        {"saveImage", rt_saveImage},
        {"isCaptureEnabled", sp_zero},
    });
    define_class<SpriteObj>(v, "SQSpriteRenderTarget", rt);

    // SQSpriteMask (CNutMask): image or colour sprite used as a mask.
    std::vector<Method> mk = m;
    mk.insert(mk.end(), {{"setDiffuseOnly", mask_setDiffuseOnly}});
    define_class<MaskObj>(v, "SQSpriteMask", mk);
}

}  // namespace diesel
