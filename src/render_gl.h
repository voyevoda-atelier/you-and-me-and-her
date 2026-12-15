// OpenGL (3.3 core / ES 3.0) renderer: draws the sprites into a 1024x576
// offscreen buffer, then scales it into the window.
#pragma once

#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace diesel {

struct Sprite;

class Renderer {
public:
    // Needs a current GL context. `es` selects GLSL ES shaders (Android).
    bool init(int width, int height, bool es);
    void shutdown();

    void draw_scene();                       // all sprites, by priority
    // Copy into the window: letterboxed, or stretched over it (fill = true).
    void present(int window_w, int window_h, bool fill = false);
    void blank(int window_w, int window_h);    // black window (restart of the game)
    // Last drawn frame, RGBA, top row first.
    bool read_frame(std::vector<uint8_t>& rgba) const;

    int width() const { return w_; }
    int height() const { return h_; }

private:
    // Texture with its frame buffer: contents of a surface, or a mask.
    struct RenderTex {
        unsigned fbo = 0, tex = 0;
        int w = 0, h = 0;
    };
    void take_captures();  // createScreen sprites waiting for a copy of the screen
    RenderTex& target_for(const Sprite* s, int w, int h);
    void release_dead_targets();
    void bind_target(unsigned fbo, int w, int h, float r, float g, float b, float a);
    // Draws the sprites into the bound target (w x h), back to front.
    void draw_sprites(const std::vector<Sprite*>& list, int w, int h, bool for_mask = false);
    // Picture filters (ripple, shading blur) of one sprite: work buffers and
    // the last result, kept while the inputs do not change.
    struct FilterChain {
        RenderTex full[2], level[4][2];
        std::string key;
        unsigned out = 0;
    };
    bool init_filters(const std::string& head);
    void make_buffer(RenderTex& t, int w, int h);
    // Runs the filters of `s` on its picture (texture `tex`, rectangle u0..v1)
    // and returns the filtered picture (same orientation, uv 0..1), or 0.
    unsigned run_filters(const Sprite& s, unsigned tex, float u0, float v0, float u1, float v1, int w, int h,
                         bool dynamic);
    void filter_pass(RenderTex& dst, int op, unsigned src);
    std::unordered_map<const Sprite*, FilterChain> filters_;
    unsigned post_prog_ = 0, post_vao_ = 0, post_vbo_ = 0;
    int pu_op_ = -1, pu_rect_ = -1, pu_w_ = -1, pu_step_ = -1, pu_tu_ = -1;
    int pu_aspect_ = -1, pu_phase_ = -1, pu_freq_ = -1, pu_power_ = -1, pu_center_ = -1;
    unsigned cur_fbo_ = 0;
    int cur_w_ = 0, cur_h_ = 0;
    std::unordered_map<const Sprite*, RenderTex> targets_;
    std::unordered_map<std::string, unsigned> mask_tex_;  // this frame: mask name -> texture
    int w_ = 0, h_ = 0;
    unsigned prog_ = 0, vao_ = 0, vbo_ = 0, fbo_ = 0, color_ = 0, white_ = 0;
    unsigned dest_ = 0;  // copy of the screen for the blend modes that read it
    int u_screen_ = -1, u_tex_ = -1;
    int u_rule_ = -1, u_dest_ = -1, u_mode_ = -1;
    int u_mask_ = -1, u_use_mask_ = -1, u_unpremul_ = -1, u_diffuse_ = -1;
};

}  // namespace diesel
