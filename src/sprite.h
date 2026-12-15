// 2-D sprites of the Diesel engine (SQSprite) and their textures.
//
// Conventions read from the framework scripts:
//   - positions are the sprite's top-left corner, in the parent's space;
//   - fade, scale and colours go from 0 to 1 (scripts write thousandths);
//   - setColor(num, r, g, b) sets one of the 4 corner colours;
//   - a higher priority is drawn on top.
#pragma once

#include <cstdint>
#include <cstdio>
#include <deque>
#include <memory>
#include <string>
#include <vector>

#include "action.h"
#include "npk.h"

namespace diesel {

struct Texture {
    std::string path;
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;   // straight alpha, freed once uploaded
    std::vector<uint8_t> alpha;  // kept for hit tests (setClickable with checkalpha)
    unsigned gl = 0;            // GL texture name, 0 until uploaded
    bool keep_pixels = false;   // glyph atlas: pixels stay in memory
    bool dirty = false;         // pixels changed since the upload
    ~Texture();
};

// Decodes media files (PNG) from the archives; textures are shared while used.
std::shared_ptr<Texture> load_texture(Vfs& vfs, const std::string& path);
// Decodes an image file on disk (save thumbnails), without caching.
std::shared_ptr<Texture> load_texture_file(const std::string& path);
// Writes the texture's pixels (kept in memory) scaled to w x h as a PNG file.
bool save_png(const std::string& path, const Texture& t, int w, int h);

struct MovieState;  // natives_sprite.cpp: decoder, sound and clock of a movie sprite

// SQCamera (CNutCamera): perspective (or orthographic) camera through which
// the sprites given to setCamera are drawn. Space of the original (exe
// 0x44a7b0 for the sprites, 0x4fcfd0 for the camera): x to the right and y
// upwards from the middle of the screen, in pixels; z away from the viewer.
// The camera looks along +z; its rotation and look-at point are kept but not
// applied yet (no scene of the game uses them).
struct Camera {
    std::string name;
    bool created = false, ortho = false;
    float fov = 0, aspect = 1, near_clip = 1, far_clip = 100000;  // fov: vertical, degrees
    float ortho_w = 0, ortho_h = 0;
    Action1D x, y, z;        // position (move3D)
    Action1D rx, ry, rz;     // rotation, degrees (rotate)
    float look_x = 0, look_y = 0, look_z = 0, up_x = 0, up_y = 1, up_z = 0;
    bool fixed_look_at = false;
    float time_scale = 1;

    explicit Camera(std::string n);
    ~Camera();
    Camera(const Camera&) = delete;
    Camera& operator=(const Camera&) = delete;
    void set_time_scale(float s);
};
// Last live camera created with this name.
Camera* find_camera(const std::string& name);

// Surface: SQSpriteRenderTarget, a sprite showing what the sprites attached to
// it by setSurface(name) draw (rendered into a texture each frame).
enum class SpriteKind { Empty, Image, Color, Movie, Screen, Scene, Text, Surface };

// A laid-out character of a text (SQText), in the text's own space.
struct TextGlyph {
    float x, y, w, h;
    int page;
    float u0, v0, u1, v1;
    int index;  // character index (typing order)
};

struct TextData {
    std::vector<TextGlyph> glyphs;
    int chars = 0;          // characters laid out
    float type_value = 0;   // typing progress v (alpha units), 0..type_end
    float type_end = 0;     // v at the end of the typing: 255 + 48 (n - 1)
    int typed_from = 0;     // first character of the current typing
    // setTypingThreshold, on the original's 0..255 scale (-1: none). Without a
    // threshold a typed character fades in; with one it appears at once.
    int threshold = -1;
    bool shadow = false;
    float shadow_dx = 2, shadow_dy = 2;
    float shadow_rgb[3] = {0, 0, 0};
};

// Opacity (0..1) of character `index` of a typed text. From the original
// renderer (CText, 0x4a7bc5): each typed character has a level a, its start
// offset plus the typing progress v, capped at 255; with a threshold T the
// progress is first remapped to v' = (M - T) v / M + T (M: progress at the
// end) and the character is shown in full once a >= T, hidden before; without
// one its opacity is a / 255. Character k of the typing starts at -48 k
// (kTypeStep, read in the layout code).
constexpr float kTypeStep = 48.f;
inline float type_end_for(int n) { return n > 0 ? 255.f + kTypeStep * float(n - 1) : 0.f; }
float text_glyph_alpha(const TextData& td, int index);

// 2-D affine transform: (x, y) -> (a x + c y + e, b x + d y + f).
struct Affine {
    float a = 1, b = 0, c = 0, d = 1, e = 0, f = 0;
    Affine operator*(const Affine& o) const;
    void apply(float x, float y, float& ox, float& oy) const;
    bool invert(Affine& out) const;
};

struct Sprite {
    std::string name;
    SpriteKind kind = SpriteKind::Empty;
    std::shared_ptr<Texture> tex;
    float src_x = 0, src_y = 0, src_w = 0, src_h = 0;  // texture rectangle (pixels)
    float width = 0, height = 0;

    Action1D x, y, z;
    Action1D alpha;
    Action1D scale_x, scale_y;
    Action1D rot_x, rot_y, rot_z;  // degrees
    Action1D color[4][3];          // corners: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right
    Action1D scroll_u, scroll_v;   // texture offset (pixels)
    float uv_off_x = 0, uv_off_y = 0;  // setUVOffset: texture offset, fraction of the picture
    // setColorHue / Saturation / Brightness / Glow: HSV filter (shader
    // pshsv): hue turns (1 = full turn), saturation added, value added to the
    // RGB result, glow = value added in proportion to alpha.
    Action1D hsv_hue, hsv_sat, hsv_val, hsv_glow;
    // Picture filters of the original engine (applied to the sprite's own
    // picture, in this order: ripple, shading, then the per-pixel tones).
    // setShadingParameter(level, density) / setShadingPower: multi-level
    // Gaussian blur (level 0, 2 or 4; density as given by the scripts, /1000).
    Action1D shade_power;
    int shade_level = 0;
    float shade_density = 16.f / 256.f;  // engine default (16 once scaled by 256)
    // setRipple(x, y, power, frequency, speed): circular waves around (x, y)
    // (pixels of the picture); the phase turns `speed` times per second.
    float ripple_x = 0, ripple_y = 0, ripple_phase = 0;
    Action1D ripple_power, ripple_freq, ripple_speed;
    // setNegaposiPower / setMonochromePower / setSepiaPower: 0 (off) to 1.
    Action1D nega_power, mono_power, sepia_power;
    float mono_cb = 0, mono_cr = 0;  // kept for getMonochromeCb/Cr (the shader ignores them)
    // setBlur(on, count, alpha, latency, back): afterimages (alpha 0..1, the
    // scripts divide by 1000). Copy i (0 = the most recent) shows the sprite
    // as it was (i + 1) * latency ms earlier.
    struct BlurState {
        bool on = false, back = false;
        int count = 1, mode = 0;
        float alpha = 0, latency = 16, clock = 0;
        struct Past { float t; Affine m; };
        std::deque<Past> history;
    };
    std::unique_ptr<BlurState> blur;
    // transition(src, dst, rate, rule, time, tempo): threshold from 0 (shown) to
    // 1 (hidden). With a rule image, a pixel shows while rule >= threshold
    // (`trans_rate` = width of the soft edge); without one it is a plain fade.
    Action1D trans;
    std::shared_ptr<Texture> trans_rule;
    std::string trans_file;
    float trans_rate = 0;
    // shake / randomShake: amplitude from start to end over the shake time; a
    // new offset every `shake_period` ms (see shake_offset in sprite.cpp).
    Action1D shake_x, shake_y;
    float shake_period = 16;
    bool shake_random = false, shake_smooth = false;
    // Bezier path (setBezier, beginBezier): cubic segments of 4 points each
    // (x, y, z), every segment taking the same share of the time; `bezier`
    // goes from 0 to 1 with the tempo and drives the position while it runs
    // (see update_effects).
    std::vector<float> bezier_pts;
    Action1D bezier;
    bool bezier_running = false;
    float center_x = 0, center_y = 0;  // origin of rotation and scale
    bool center_set = false;            // otherwise the middle of the sprite
    float pivot_x = 0, pivot_y = 0;
    int priority = 0;
    int blend = 1;  // BLEND_MODE_NORMAL
    bool erase = false;
    float time_scale = 1;
    Sprite* parent = nullptr;
    bool clickable = false, check_alpha = false;
    bool over = false, over_prev = false;  // cursor over this sprite (clickable, not erased)
    std::unique_ptr<TextData> text;        // SpriteKind::Text
    uint64_t serial = 0;  // creation order, ties on priority
    bool capture_pending = false;  // createScreen: copy of the last frame, taken at the next draw
    std::shared_ptr<MovieState> movie;  // SpriteKind::Movie
    // setSurface(name): drawn into that surface instead of the screen.
    // setMask(name): colour multiplied by that mask, read at screen position.
    std::string surface_name, mask_name;
    // SQSpriteMask: never drawn on screen; rendered into its own screen-sized
    // texture, which masks the sprites naming it. diffuse_only (stencil): the
    // texture gives only the shape (alpha), the colour is the sprite colour.
    bool is_mask = false, diffuse_only = false;
    bool delay_rendering = false;  // SQSpriteRenderTarget.setDelayRendering (kept, not used)
    // setCamera(name, depth, fov): drawn through that camera, at the depth
    // given by its z and its parents' (see world_transform). depth > 0 scales
    // the sprite so that it keeps its size at that distance (fov <= 0: the
    // camera's); -1 (what the scripts pass) keeps one pixel per unit.
    Camera* camera = nullptr;
    float cam_depth = -1, cam_fov = -1;

    explicit Sprite(std::string n);
    ~Sprite();
    Sprite(const Sprite&) = delete;
    Sprite& operator=(const Sprite&) = delete;

    void set_time_scale(float s);
    // Current shake displacement (0 when not shaking).
    void shake_offset(float& dx, float& dy) const;
    bool visible() const { return kind != SpriteKind::Empty; }
};


// Sprite space (pixels from its top-left corner) -> screen, through the parents
// and, for a sprite given to a camera, the camera's projection (exact for a
// sprite facing the camera: its corners share one depth).
Affine world_transform(const Sprite& s);
float world_alpha(const Sprite& s);
// Hidden by setErase, its own or a parent's.
bool erased(const Sprite& s);
// Drawable sprites from back to front (surfaces included, masks left out).
std::vector<Sprite*> draw_order();
// Recomputes which clickable sprite is under the cursor (once per frame).
void update_hover(float mouse_x, float mouse_y);

// Every live sprite, in creation order.
const std::vector<Sprite*>& all_sprites();
// Debug listing of the live sprites (name, kind, priority, position, alpha).
void dump_sprites(FILE* out);
// Last live sprite created with this name (link() designates parents by name).
Sprite* find_sprite(const std::string& name);
// Last live surface (SQSpriteRenderTarget) / mask (SQSpriteMask) with this name.
Sprite* find_surface(const std::string& name);
Sprite* find_mask(const std::string& name);
// A screen copy (createScreen) gets its picture: taken by the renderer, or read
// back from a save. The sprite becomes a plain image of t's size.
void set_screen_copy(Sprite& s, std::shared_ptr<Texture> t);
// Part of a sw x sh screen that the copy takes (createScreen's rectangle cut
// to the screen); false when nothing is left.
bool screen_copy_rect(const Sprite& s, int sw, int sh, int& x, int& y, int& w, int& h);

}  // namespace diesel
