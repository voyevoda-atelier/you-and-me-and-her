#include "sprite.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <map>

#include <png.h>
#include <webp/decode.h>

namespace diesel {

namespace {

std::vector<Sprite*>& sprites() {
    static std::vector<Sprite*> s;
    return s;
}

std::map<std::string, std::weak_ptr<Texture>>& texture_cache() {
    static std::map<std::string, std::weak_ptr<Texture>> c;
    return c;
}

bool decode_png(const Bytes& data, Texture& t) {
    png_image img;
    memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    if (!png_image_begin_read_from_memory(&img, data.data(), data.size())) return false;
    img.format = PNG_FORMAT_RGBA;
    t.w = int(img.width);
    t.h = int(img.height);
    t.rgba.resize(PNG_IMAGE_SIZE(img));
    if (!png_image_finish_read(&img, nullptr, t.rgba.data(), 0, nullptr)) {
        png_image_free(&img);
        return false;
    }
    return true;
}

// The archives store most ".png" images as lossless WebP.
bool decode_webp(const Bytes& data, Texture& t) {
    int w = 0, h = 0;
    if (!WebPGetInfo(data.data(), data.size(), &w, &h)) return false;
    t.w = w;
    t.h = h;
    t.rgba.resize(size_t(w) * h * 4);
    return WebPDecodeRGBAInto(data.data(), data.size(), t.rgba.data(), t.rgba.size(), w * 4) != nullptr;
}

bool decode_image(const Bytes& d, Texture& t) {
    if (d.size() >= 12 && memcmp(d.data(), "RIFF", 4) == 0 && memcmp(&d[8], "WEBP", 4) == 0)
        return decode_webp(d, t);
    return decode_png(d, t);
}

}  // namespace

void release_gl_texture(unsigned id);  // render_gl.cpp

Texture::~Texture() {
    if (gl) release_gl_texture(gl);
}

std::shared_ptr<Texture> load_texture(Vfs& vfs, const std::string& path) {
    std::string key = normalize_path(path);
    auto& cache = texture_cache();
    auto it = cache.find(key);
    if (it != cache.end())
        if (auto t = it->second.lock()) return t;
    Bytes data;
    std::string err;
    if (!vfs.read(path, data, &err)) {
        fprintf(stderr, "[texture] %s\n", err.c_str());
        return nullptr;
    }
    auto t = std::make_shared<Texture>();
    t->path = key;
    if (!decode_image(data, *t)) {
        fprintf(stderr, "[texture] cannot decode %s\n", path.c_str());
        return nullptr;
    }
    t->alpha.resize(size_t(t->w) * t->h);
    for (size_t i = 0; i < t->alpha.size(); ++i) t->alpha[i] = t->rgba[i * 4 + 3];
    cache[key] = t;
    return t;
}

std::shared_ptr<Texture> load_texture_file(const std::string& path) {
    FILE* f = fopen(path.c_str(), "rb");
    if (!f) return nullptr;
    Bytes data;
    fseek(f, 0, SEEK_END);
    data.resize(size_t(ftell(f)));
    fseek(f, 0, SEEK_SET);
    data.resize(fread(data.data(), 1, data.size(), f));
    fclose(f);
    auto t = std::make_shared<Texture>();
    t->path = path;
    if (!decode_image(data, *t)) return nullptr;
    t->alpha.resize(size_t(t->w) * t->h);
    for (size_t i = 0; i < t->alpha.size(); ++i) t->alpha[i] = t->rgba[i * 4 + 3];
    return t;
}

bool save_png(const std::string& path, const Texture& t, int w, int h) {
    if (t.rgba.size() < size_t(t.w) * t.h * 4 || t.w <= 0 || t.h <= 0) return false;
    if (w <= 0) w = t.w;
    if (h <= 0) h = t.h;
    // Box filter: each output pixel averages the source pixels it covers.
    std::vector<uint8_t> out(size_t(w) * h * 4);
    for (int y = 0; y < h; ++y) {
        int y0 = y * t.h / h, y1 = std::max(y0 + 1, (y + 1) * t.h / h);
        for (int x = 0; x < w; ++x) {
            int x0 = x * t.w / w, x1 = std::max(x0 + 1, (x + 1) * t.w / w);
            unsigned sum[4] = {0, 0, 0, 0}, n = 0;
            for (int sy = y0; sy < y1; ++sy)
                for (int sx = x0; sx < x1; ++sx, ++n)
                    for (int c = 0; c < 4; ++c) sum[c] += t.rgba[(size_t(sy) * t.w + sx) * 4 + c];
            for (int c = 0; c < 4; ++c) out[(size_t(y) * w + x) * 4 + c] = uint8_t(sum[c] / n);
        }
    }
    png_image img;
    memset(&img, 0, sizeof img);
    img.version = PNG_IMAGE_VERSION;
    img.width = unsigned(w);
    img.height = unsigned(h);
    img.format = PNG_FORMAT_RGBA;
    return png_image_write_to_file(&img, path.c_str(), 0, out.data(), 0, nullptr) != 0;
}

Sprite::Sprite(std::string n) : name(std::move(n)) {
    static uint64_t next = 0;
    serial = next++;
    alpha.set(1, 1, 0, 0);
    scale_x.set(1, 1, 0, 0);
    scale_y.set(1, 1, 0, 0);
    for (auto& c : color)
        for (auto& ch : c) ch.set(1, 1, 0, 0);
    sprites().push_back(this);
}

Sprite::~Sprite() {
    auto& s = sprites();
    s.erase(std::remove(s.begin(), s.end(), this), s.end());
    for (Sprite* o : s)
        if (o->parent == this) o->parent = nullptr;
}

void Sprite::set_time_scale(float s) {
    time_scale = s;
    for (Action1D* a : {&x, &y, &z, &alpha, &scale_x, &scale_y, &rot_x, &rot_y, &rot_z, &scroll_u,
                        &scroll_v, &trans, &shake_x, &shake_y, &bezier})
        a->time_scale = s;
    for (auto& c : color)
        for (auto& ch : c) ch.time_scale = s;
}

// Offsets alternate (+a, -a, +a...) or are pseudo-random in [-a, a], held for
// one period each, or eased from one to the next when shake_smooth is set.
// This is a guess: the original Mware code was not read.
void Sprite::shake_offset(float& dx, float& dy) const {
    dx = dy = 0;
    if (!shake_x.active && !shake_y.active) return;
    float period = shake_period > 1 ? shake_period : 16;
    float pos = std::max(shake_x.timer, shake_y.timer) / period;
    long k = long(pos);
    float f = pos - float(k);
    auto pick = [&](long n, int axis) -> float {
        if (!shake_random) return (n & 1) ? -1.f : 1.f;
        uint32_t h = uint32_t(n) * 2654435761u ^ uint32_t(axis + 1) * 40503u ^ uint32_t(serial) * 97u;
        h ^= h >> 15;
        h *= 2246822519u;
        h ^= h >> 13;
        return float(h & 0xffff) / 32767.5f - 1.f;
    };
    float px = pick(k, 0), py = pick(k, 1);
    if (shake_smooth) {
        px += (pick(k + 1, 0) - px) * f;
        py += (pick(k + 1, 1) - py) * f;
    }
    dx = px * shake_x.now;
    dy = py * shake_y.now;
}

const std::vector<Sprite*>& all_sprites() { return sprites(); }

// ---- cameras -------------------------------------------------------------------

namespace {
std::vector<Camera*>& cameras() {
    static std::vector<Camera*> c;
    return c;
}
}  // namespace

Camera::Camera(std::string n) : name(std::move(n)) { cameras().push_back(this); }

Camera::~Camera() {
    auto& c = cameras();
    c.erase(std::remove(c.begin(), c.end(), this), c.end());
    for (Sprite* s : sprites())
        if (s->camera == this) s->camera = nullptr;
}

void Camera::set_time_scale(float s) {
    time_scale = s;
    for (Action1D* a : {&x, &y, &z, &rx, &ry, &rz}) a->time_scale = s;
}

Camera* find_camera(const std::string& name) {
    auto& c = cameras();
    for (auto it = c.rbegin(); it != c.rend(); ++it)
        if ((*it)->name == name) return *it;
    return nullptr;
}

void set_screen_copy(Sprite& s, std::shared_ptr<Texture> t) {
    s.capture_pending = false;
    s.kind = SpriteKind::Image;
    s.src_x = s.src_y = 0;
    s.src_w = s.width = float(t->w);
    s.src_h = s.height = float(t->h);
    s.tex = std::move(t);
}

bool screen_copy_rect(const Sprite& s, int sw, int sh, int& x, int& y, int& w, int& h) {
    x = std::clamp(int(s.src_x), 0, sw);
    y = std::clamp(int(s.src_y), 0, sh);
    w = std::min(int(s.src_w) > 0 ? int(s.src_w) : sw, sw - x);
    h = std::min(int(s.src_h) > 0 ? int(s.src_h) : sh, sh - y);
    return w > 0 && h > 0;
}

// ---- geometry ----------------------------------------------------------------

Affine Affine::operator*(const Affine& o) const {
    return {a * o.a + c * o.b, b * o.a + d * o.b, a * o.c + c * o.d,
            b * o.c + d * o.d, a * o.e + c * o.f + e, b * o.e + d * o.f + f};
}

void Affine::apply(float x, float y, float& ox, float& oy) const {
    ox = a * x + c * y + e;
    oy = b * x + d * y + f;
}

bool Affine::invert(Affine& o) const {
    float det = a * d - b * c;
    if (std::fabs(det) < 1e-12f) return false;
    float k = 1.f / det;
    o.a = d * k;
    o.b = -b * k;
    o.c = -c * k;
    o.d = a * k;
    o.e = -(o.a * e + o.c * f);
    o.f = -(o.b * e + o.d * f);
    return true;
}

namespace {

constexpr float kDeg = 3.14159265358979f / 180.f;

Affine translate(float x, float y) { return {1, 0, 0, 1, x, y}; }
Affine scale(float x, float y) { return {x, 0, 0, y, 0, 0}; }
Affine rotate(float deg) {
    float cs = std::cos(deg * kDeg), sn = std::sin(deg * kDeg);
    return {cs, sn, -sn, cs, 0, 0};
}

Affine local_transform(const Sprite& s) {
    float cx = s.center_set ? s.center_x : s.width * 0.5f;
    float cy = s.center_set ? s.center_y : s.height * 0.5f;
    // Rotations about X and Y are flattened to a squash of the other axis.
    float sx = s.scale_x.now * std::cos(s.rot_y.now * kDeg);
    float sy = s.scale_y.now * std::cos(s.rot_x.now * kDeg);
    float shx, shy;
    s.shake_offset(shx, shy);
    return translate(s.x.now + shx, s.y.now + shy) * translate(cx, cy) * rotate(s.rot_z.now) * scale(sx, sy) *
           translate(-cx, -cy);
}

constexpr float kScreenW = 1024, kScreenH = 576;  // game resolution

// Projection by the camera of sprite s of the 2-D screen space, at depth `zw`. The original builds the sprite's world matrix in a space
// centred on the screen, y upwards (0x44a7b0: the last translation is
// ((w - W) / 2, (H - h) / 2)), scaled by k when setCamera got a depth, and lets
// the camera's view and projection matrices (D3D, left-handed, vertical fov)
// place it. For a sprite facing the camera this reduces to a scale about the
// screen centre by F / (zw - camera z), F = (H / 2) / tan(fov / 2): with the
// scripts' camera (z -1000, fov 32.13 degrees) a sprite at z 0 keeps its size.
Affine camera_projection(const Sprite& s, float zw) {
    const Camera& c = *s.camera;
    const float cx = kScreenW * 0.5f, cy = kScreenH * 0.5f;
    float k = 1;
    if (s.cam_depth > 0) {
        float fov = (s.cam_fov > 0 ? s.cam_fov : c.fov) * kDeg;
        k = 2.f * std::tan(fov * 0.5f) * s.cam_depth / kScreenH;
    }
    float fx, fy;
    if (c.ortho) {
        fx = c.ortho_w > 0 ? kScreenW / c.ortho_w : 1;
        fy = c.ortho_h > 0 ? kScreenH / c.ortho_h : 1;
    } else {
        float dist = zw - c.z.now;
        if (dist < std::max(c.near_clip, 1e-3f)) return {0, 0, 0, 0, -1e6f, -1e6f};  // behind the camera
        float f = (kScreenH * 0.5f) / std::tan(c.fov * kDeg * 0.5f) / dist;
        fx = fy = f;
    }
    // View space: (k (px - cx) - camera x, k (cy - py) - camera y); y goes back down on screen.
    return {k * fx, 0, 0, k * fy, cx - k * fx * cx - c.x.now * fx, cy - k * fy * cy + c.y.now * fy};
}

}  // namespace

Affine world_transform(const Sprite& s) {
    Affine m = local_transform(s);
    float zw = s.z.now;
    int guard = 0;
    for (const Sprite* p = s.parent; p && guard < 64; p = p->parent, ++guard) {
        m = local_transform(*p) * m;
        zw += p->z.now;
    }
    if (s.camera && s.camera->created) m = camera_projection(s, zw) * m;
    return m;
}

float world_alpha(const Sprite& s) {
    float a = s.alpha.now;
    int guard = 0;
    for (const Sprite* p = s.parent; p && guard < 64; p = p->parent, ++guard) a *= p->alpha.now;
    return std::clamp(a, 0.f, 1.f);
}

// setErase(true) hides a sprite and what is linked to it; hidden sprites are
// neither drawn nor clicked (the save menu hides its pop-up menu this way).
bool erased(const Sprite& s) {
    int guard = 0;
    for (const Sprite* p = &s; p && guard < 64; p = p->parent, ++guard)
        if (p->erase) return true;
    return false;
}

std::vector<Sprite*> draw_order() {
    std::vector<Sprite*> order;
    for (Sprite* s : sprites())
        if ((s->kind == SpriteKind::Image || s->kind == SpriteKind::Color || s->kind == SpriteKind::Text ||
             s->kind == SpriteKind::Movie || s->kind == SpriteKind::Surface) &&
            !s->is_mask && !erased(*s))
            order.push_back(s);
    std::stable_sort(order.begin(), order.end(),
                     [](const Sprite* a, const Sprite* b) { return a->priority < b->priority; });
    return order;
}

static bool hit(const Sprite& s, float mx, float my) {
    if (!s.clickable) return false;  // invisible hit areas (alpha 0) still count
    Affine inv;
    if (!world_transform(s).invert(inv)) return false;
    float lx, ly;
    inv.apply(mx, my, lx, ly);
    if (lx < 0 || ly < 0 || lx >= s.width || ly >= s.height) return false;
    if (s.check_alpha && s.kind == SpriteKind::Image && s.tex && !s.tex->alpha.empty()) {
        int tx = int(s.src_x + lx * s.src_w / s.width), ty = int(s.src_y + ly * s.src_h / s.height);
        if (tx < 0 || ty < 0 || tx >= s.tex->w || ty >= s.tex->h) return false;
        return s.tex->alpha[size_t(ty) * s.tex->w + tx] > 0;
    }
    return true;
}

void update_hover(float mx, float my) {
    for (Sprite* s : sprites()) {
        s->over_prev = s->over;
        s->over = false;
    }
    // Every clickable sprite under the cursor is "over", not only the topmost:
    // the scripts settle overlaps themselves (inactive buttons ignore it). The
    // save menu relies on it: its pop-up menu lies on the slot thumbnails, at
    // the same priority, and was created before them.
    for (Sprite* s : draw_order())
        if (hit(*s, mx, my)) s->over = true;
}

void dump_sprites(FILE* out) {
    static const char* kinds[] = {"empty", "image", "color", "movie", "screen", "scene", "text", "surface"};
    fprintf(out, "---- %zu sprites ----\n", sprites().size());
    for (Sprite* s : sprites()) {
        float x0, y0;
        world_transform(*s).apply(0, 0, x0, y0);
        fprintf(out, "  %-6s pri %6d  at %7.1f %7.1f  size %6.1f x %6.1f  alpha %.2f (world %.2f)%s%s%s  %s%s%s",
                kinds[int(s->kind)], s->priority, x0, y0, s->width, s->height, s->alpha.now,
                world_alpha(*s), s->clickable ? " click" : "", s->over ? " over" : "", erased(*s) ? " erased" : "",
                s->name.c_str(), s->parent ? " <- " : "", s->parent ? s->parent->name.c_str() : "");
        if (!s->surface_name.empty()) fprintf(out, "  [surface %s]", s->surface_name.c_str());
        if (!s->mask_name.empty()) fprintf(out, "  [mask %s]", s->mask_name.c_str());
        if (s->camera) fprintf(out, "  [camera %s z %.0f]", s->camera->name.c_str(), s->z.now);
        if (s->blend != 1) fprintf(out, "  [blend %d]", s->blend);
        if (s->tex && s->tex->path == "SCREEN") fprintf(out, "  [screen copy %dx%d]", s->tex->w, s->tex->h);
        fputc('\n', out);
    }
}

Sprite* find_sprite(const std::string& name) {
    auto& s = sprites();
    for (auto it = s.rbegin(); it != s.rend(); ++it)
        if ((*it)->name == name) return *it;
    return nullptr;
}

Sprite* find_surface(const std::string& name) {
    auto& s = sprites();
    for (auto it = s.rbegin(); it != s.rend(); ++it)
        if ((*it)->kind == SpriteKind::Surface && (*it)->name == name) return *it;
    return nullptr;
}

Sprite* find_mask(const std::string& name) {
    auto& s = sprites();
    for (auto it = s.rbegin(); it != s.rend(); ++it)
        if ((*it)->is_mask && (*it)->name == name) return *it;
    return nullptr;
}

}  // namespace diesel

namespace diesel {

float text_glyph_alpha(const TextData& td, int index) {
    if (td.type_value >= td.type_end) return 1.f;  // typing over (or text shown at once)
    if (index < td.typed_from) return 1.f;
    const float start = -kTypeStep * float(index - td.typed_from);
    if (td.threshold < 0) return std::clamp((start + td.type_value) / 255.f, 0.f, 1.f);
    const float t = float(td.threshold), m = td.type_end;
    const float vp = (m - t) * td.type_value / m + t;
    return start + vp >= t ? 1.f : 0.f;
}

}  // namespace diesel
