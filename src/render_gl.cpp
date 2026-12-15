#include "render_gl.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

#if defined(__ANDROID__)
#include <GLES3/gl3.h>
#elif defined(__APPLE__)
#define GL_SILENCE_DEPRECATION
#include <OpenGL/gl3.h>
#else
#define GL_GLEXT_PROTOTYPES
#include <GL/gl.h>
#include <GL/glext.h>
#endif

#include "font.h"
#include "sprite.h"

namespace diesel {

namespace {

bool g_gl_alive = false;

const char* kVertex = R"(
in vec2 a_pos;
in vec2 a_uv;
in vec4 a_col;
in vec2 a_ruv;
in vec2 a_tr;
in vec4 a_hsv;
in vec3 a_tone;
uniform vec2 u_screen;
out vec2 v_uv;
out vec4 v_col;
out vec2 v_ruv;
out vec2 v_tr;
out vec4 v_hsv;
out vec3 v_tone;
void main() {
    v_hsv = a_hsv;
    v_tone = a_tone;
    v_uv = a_uv;
    v_col = a_col;
    v_ruv = a_ruv;
    v_tr = a_tr;
    gl_Position = vec4(a_pos.x / u_screen.x * 2.0 - 1.0, 1.0 - a_pos.y / u_screen.y * 2.0, 0.0, 1.0);
}
)";

// Blend modes 6..20 (overlay, dodge, burn, light modes...) need the colour
// already on screen: it is copied to u_dest before such a sprite is drawn,
// the mode's formula is applied here, and the result is laid over the
// destination with the usual alpha blending. Standard formulas of these
// modes, written for this engine (the original computes the same thing).
const char* kFragment = R"(
in vec2 v_uv;
in vec4 v_col;
in vec2 v_ruv;
in vec2 v_tr;  // rule transition: threshold (0 = no rule), soft edge width
in vec4 v_hsv;  // HSV filter: hue turn, saturation, value, glow (all 0: off)
in vec3 v_tone;  // tones: negative, monochrome, sepia powers (0: off)
uniform sampler2D u_tex;
uniform sampler2D u_rule;
uniform sampler2D u_dest;
uniform sampler2D u_mask;
uniform vec2 u_screen;
uniform int u_mode;
uniform bool u_use_mask;  // setMask: colour times the mask, at the same pixel
uniform bool u_unpremul;  // surface texture: colours stored premultiplied
uniform bool u_diffuse;   // stencil mask: shape from the texture, colour from the sprite
out vec4 o_color;

vec3 blend_modes(int m, vec3 d, vec3 s) {
    vec3 lo, hi;
    if (m == 6) {         // overlay
        lo = 2.0 * d * s; hi = 1.0 - 2.0 * (1.0 - d) * (1.0 - s);
        return mix(hi, lo, vec3(lessThan(d, vec3(0.5))));
    }
    if (m == 7) return d / max(1.0 - s, 1e-5);                 // colour dodge
    if (m == 8) return d + s;                                   // linear dodge
    if (m == 9) return 1.0 - (1.0 - d) / max(s, 1e-5);         // colour burn
    if (m == 10) return d + s - 1.0;                            // linear burn
    if (m == 11) {        // soft light (power form)
        lo = pow(d, 2.0 * (1.0 - s)); hi = pow(d, 0.5 / max(s, 1e-5));
        return mix(hi, lo, vec3(lessThan(s, vec3(0.5))));
    }
    if (m == 12) {        // hard light
        lo = 2.0 * d * s; hi = 1.0 - 2.0 * (1.0 - d) * (1.0 - s);
        return mix(hi, lo, vec3(lessThan(s, vec3(0.5))));
    }
    if (m == 13) {        // vivid light: burn below 0.5, dodge above
        lo = 1.0 - (1.0 - d) / max(2.0 * s, 1e-5);
        hi = d / max(2.0 - 2.0 * s, 1e-5);
        return mix(hi, lo, vec3(lessThan(s, vec3(0.5))));
    }
    if (m == 14) return d + 2.0 * s - 1.0;                      // linear light
    if (m == 15) {        // pin light
        lo = min(d, 2.0 * s); hi = max(d, 2.0 * s - 1.0);
        return mix(hi, lo, vec3(lessThan(s, vec3(0.5))));
    }
    if (m == 16) return step(1.0, d + s);                       // hard mix
    if (m == 17) return min(d, s);                              // darken
    if (m == 18) return max(d, s);                              // lighten
    if (m == 19) return abs(d - s);                             // difference
    if (m == 20) return d + s - 2.0 * d * s;                    // exclusion
    return s;
}

// HSV filter of the original (posteffect pshsv), rewritten: saturation
// shifted and clamped, value raised by glow x alpha, hue turned, then the
// value shift added to the RGB result.
vec3 hsv_filter(vec3 c, float a, vec4 k) {
    float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b)), d = mx - mn;
    float h = 0.0;
    if (d > 0.0) {
        if (c.r == mx) h = (c.g - c.b) / d;
        else if (c.g == mx) h = 2.0 + (c.b - c.r) / d;
        else h = 4.0 + (c.r - c.g) / d;
        h = h < 0.0 ? h / 6.0 + 1.0 : h / 6.0;
    }
    float s = mx > 0.0 ? d / mx : 0.0;
    h = clamp(h, 0.0, 1.0);
    s = clamp(s, 0.0, 1.0);
    float v = clamp(mx, 0.0, 1.0) + a * k.w;
    s = s + k.y >= 1.0 ? 1.0 : max(s + k.y, 0.0);
    vec3 o;
    if (s == 0.0) {
        o = vec3(v);
    } else {
        h += k.x;
        if (h >= 1.0) h -= 1.0;
        else if (h <= 0.0) h += 1.0;
        if (h >= 1.0) h -= 1.0;
        float i = floor(h * 6.0), f = h * 6.0 - i;
        float p = v * (1.0 - s), q = v * (1.0 - s * f), t = v * (1.0 - s * (1.0 - f));
        if (i < 1.0) o = vec3(v, t, p);
        else if (i < 2.0) o = vec3(q, v, p);
        else if (i < 3.0) o = vec3(p, v, t);
        else if (i < 4.0) o = vec3(p, q, v);
        else if (i < 5.0) o = vec3(t, p, v);
        else o = vec3(v, p, q);
    }
    return o + k.z;
}

// Tones of the original (psnegaposi, psmonochrome, pssepia), rewritten: each
// moves the colour towards its target by its power. The grey uses the
// original's weights (0.114 on red, 0.299 on blue: kept as they are), sepia
// adds 30/255 to red and green.
vec3 tones(vec3 c, vec3 k) {
    c += k.x * (vec3(1.0) - 2.0 * c);
    float y = dot(c, vec3(0.114, 0.587, 0.299));
    c += k.y * (vec3(y) - c);
    y = dot(c, vec3(0.114, 0.587, 0.299));
    c += k.z * (vec3(y + 30.0 / 255.0, y + 30.0 / 255.0, y) - c);
    return c;
}

void main() {
    vec4 t = texture(u_tex, v_uv);
    if (u_unpremul) t.rgb /= max(t.a, 1.0 / 255.0);
    if (u_diffuse) t.rgb = vec3(1.0);
    vec4 c = t * v_col;
    if (v_tone != vec3(0.0)) c.rgb = tones(c.rgb, v_tone);
    if (v_hsv != vec4(0.0)) c.rgb = hsv_filter(c.rgb, c.a, v_hsv);
    // Masks and the destination copy have the size of the screen; a surface
    // pixel is the screen pixel at the same place.
    ivec2 px = ivec2(gl_FragCoord.xy);
    if (u_use_mask) c *= texelFetch(u_mask, min(px, textureSize(u_mask, 0) - 1), 0);
    if (c.a < 1.0 / 255.0) discard;  // as the original shaders
    if (v_tr.x > 0.0) {
        float r = texture(u_rule, v_ruv).r;
        float s = max(v_tr.y, 0.001);
        c.a *= clamp((r - v_tr.x * (1.0 + s) + s) / s, 0.0, 1.0);
    }
    if (u_mode >= 6) {
        vec3 d = texelFetch(u_dest, min(px, textureSize(u_dest, 0) - 1), 0).rgb;
        c.rgb = clamp(blend_modes(u_mode, d, c.rgb), 0.0, 1.0);
    }
    o_color = c;
}
)";

// Picture filters, one full-picture pass at a time (written for this engine
// from the formulas of the original shaders and of the code that feeds them;
// see docs/original-engine.md). op 0: copy (with u_rect: part of the source,
// linear filtering = 2x2 average when halving); 1: 16-tap Gaussian along
// u_step; 2: shading commit (mix towards the blurred levels by u_tu);
// 3: ripple.
const char* kPostVertex = R"(
in vec2 a_pos;
out vec2 v_uv;
void main() {
    v_uv = a_pos * 0.5 + 0.5;
    gl_Position = vec4(a_pos, 0.0, 1.0);
}
)";

const char* kPostFragment = R"(
in vec2 v_uv;
uniform sampler2D u_src;
uniform sampler2D u_lv0;
uniform sampler2D u_lv1;
uniform sampler2D u_lv2;
uniform sampler2D u_lv3;
uniform int u_op;
uniform vec4 u_rect;    // op 0: source uv = u_rect.xy + v_uv * u_rect.zw
uniform float u_w[8];   // op 1: weights
uniform vec2 u_step;    // op 1: tap spacing (uv)
uniform vec4 u_tu;      // op 2: share of each blurred level
uniform vec2 u_aspect;  // op 3: ripple
uniform float u_phase;
uniform float u_freq;
uniform float u_power;
uniform vec2 u_center;
out vec4 o_color;
void main() {
    if (u_op == 0) {
        o_color = texture(u_src, u_rect.xy + v_uv * u_rect.zw);
    } else if (u_op == 1) {
        // Taps at -k and k + 1 steps share weight k (as the original).
        vec4 c = vec4(0.0);
        for (int k = 0; k < 8; ++k)
            c += u_w[k] * (texture(u_src, v_uv - float(k) * u_step) + texture(u_src, v_uv + float(k + 1) * u_step));
        o_color = c;
    } else if (u_op == 2) {
        vec4 c = texture(u_src, v_uv);
        c = mix(c, texture(u_lv0, v_uv), u_tu.x);
        c = mix(c, texture(u_lv1, v_uv), u_tu.y);
        c = mix(c, texture(u_lv2, v_uv), u_tu.z);
        c = mix(c, texture(u_lv3, v_uv), u_tu.w);
        if (c.a <= 0.0) discard;
        o_color = c;
    } else {
        // Waves around the centre; inside the first quarter wave they fade
        // in (sin^2), as in the original.
        vec2 d = (u_center - v_uv) * u_aspect;
        float l = length(d);
        vec2 n = l > 0.0 ? d / l : vec2(0.0);
        float a = l * u_freq;
        vec2 off = n * sin(a - u_phase) * u_power;
        float s = sin(a);
        float k = abs(a) >= 1.5708 ? 1.0 : s * s;
        o_color = texture(u_src, v_uv + off * k / u_aspect);
    }
}
)";

unsigned compile(GLenum type, const std::string& src) {
    GLuint s = glCreateShader(type);
    const char* p = src.c_str();
    glShaderSource(s, 1, &p, nullptr);
    glCompileShader(s);
    GLint ok = 0;
    glGetShaderiv(s, GL_COMPILE_STATUS, &ok);
    if (!ok) {
        char log[1024];
        glGetShaderInfoLog(s, sizeof log, nullptr, log);
        fprintf(stderr, "[gl] shader: %s\n", log);
        glDeleteShader(s);
        return 0;
    }
    return s;
}

struct Vertex {
    float x, y, u, v, r, g, b, a;
    float ru = 0, rv = 0;    // position in the transition rule image
    float thr = 0, soft = 0;  // rule threshold (0: no rule) and soft edge
    float hue = 0, sat = 0, val = 0, glow = 0;  // HSV filter (all 0: off)
    float nega = 0, mono = 0, sepia = 0;        // tones (0: off)
};

void set_blend(int mode) {
    glEnable(GL_BLEND);
    switch (mode) {
    case 0:  // DISABLE: no blending, the sprite replaces what is under it (Mware.dll
             // 0x1000da6c: blend off, factors one / zero, where NORMAL has it on)
        glBlendEquation(GL_FUNC_ADD);
        glBlendFunc(GL_ONE, GL_ZERO);
        break;
    case 2:  // ADD
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case 3:  // SUB
        glBlendEquationSeparate(GL_FUNC_REVERSE_SUBTRACT, GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE, GL_ZERO, GL_ONE);
        break;
    case 4:  // MULTIPLE
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA, GL_ZERO, GL_ONE);
        break;
    case 5:  // SCREEN
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_ONE_MINUS_DST_COLOR, GL_ONE, GL_ZERO, GL_ONE);
        break;
    default: {  // NORMAL, and 6..20 (formula in the fragment shader)
        static bool warned[64];
        if (mode > 20 && mode < 64 && !warned[mode]) {
            warned[mode] = true;
            fprintf(stderr, "[gl] blend mode %d drawn as normal\n", mode);
        }
        glBlendEquation(GL_FUNC_ADD);
        glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
    }
    }
}

// Uploads a texture on first use, and again when its pixels changed (atlas).
unsigned bind_texture(Texture& t) {
    if (!t.gl) {
        glGenTextures(1, &t.gl);
        glBindTexture(GL_TEXTURE_2D, t.gl);
        glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, t.w, t.h, 0, GL_RGBA, GL_UNSIGNED_BYTE, t.rgba.data());
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
        glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
        t.dirty = false;
        if (!t.keep_pixels) {
            t.rgba.clear();
            t.rgba.shrink_to_fit();
        }
    } else if (t.dirty && !t.rgba.empty()) {
        glBindTexture(GL_TEXTURE_2D, t.gl);
        glTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, t.w, t.h, GL_RGBA, GL_UNSIGNED_BYTE, t.rgba.data());
        t.dirty = false;
    }
    return t.gl;
}

// Quads sharing a texture and a blend mode are drawn in one call.
struct Batch {
    unsigned tex = 0;
    unsigned rule = 0;
    int blend = -1;
    std::vector<Vertex> v;
    // Modes that read the screen: destination copy and the mode's uniform.
    unsigned dest = 0;
    int u_mode = -1, cur_mode = 0, w = 0, h = 0;
    // Mask texture (0: none) and premultiplied source (surface texture).
    unsigned mask = 0;
    bool unpremul = false;
    int u_use_mask = -1, u_unpremul = -1;
    unsigned cur_mask = ~0u;
    int cur_unpremul = -1;
};

bool reads_destination(int mode) { return mode >= 6 && mode <= 20; }

void flush(Batch& b) {
    if (b.v.empty()) return;
    set_blend(b.blend);
    int mode = reads_destination(b.blend) ? b.blend : 0;
    if (mode) {
        // Copy of the frame drawn so far (the offscreen buffer is bound for reading).
        glActiveTexture(GL_TEXTURE2);
        glBindTexture(GL_TEXTURE_2D, b.dest);
        glCopyTexSubImage2D(GL_TEXTURE_2D, 0, 0, 0, 0, 0, b.w, b.h);
        glActiveTexture(GL_TEXTURE0);
    }
    if (mode != b.cur_mode) {
        glUniform1i(b.u_mode, mode);
        b.cur_mode = mode;
    }
    if (b.mask != b.cur_mask) {
        glUniform1i(b.u_use_mask, b.mask != 0);
        glActiveTexture(GL_TEXTURE3);
        glBindTexture(GL_TEXTURE_2D, b.mask);
        glActiveTexture(GL_TEXTURE0);
        b.cur_mask = b.mask;
    }
    if (int(b.unpremul) != b.cur_unpremul) {
        glUniform1i(b.u_unpremul, b.unpremul);
        b.cur_unpremul = b.unpremul;
    }
    if (b.rule) {
        glActiveTexture(GL_TEXTURE1);
        glBindTexture(GL_TEXTURE_2D, b.rule);
        glActiveTexture(GL_TEXTURE0);
    }
    glBindTexture(GL_TEXTURE_2D, b.tex);
    glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(b.v.size() * sizeof(Vertex)), b.v.data(), GL_STREAM_DRAW);
    glDrawArrays(GL_TRIANGLES, 0, GLsizei(b.v.size()));
    b.v.clear();
}

// Corners: 0 top-left, 1 top-right, 2 bottom-left, 3 bottom-right.
void add_quad(Batch& b, unsigned tex, int blend, const Vertex (&q)[4], unsigned rule = 0, unsigned mask = 0,
              bool unpremul = false) {
    if (tex != b.tex || blend != b.blend || (rule && rule != b.rule) || mask != b.mask || unpremul != b.unpremul) {
        flush(b);
        b.tex = tex;
        b.blend = blend;
        if (rule) b.rule = rule;
        b.mask = mask;
        b.unpremul = unpremul;
    }
    for (int i : {0, 1, 2, 1, 3, 2}) b.v.push_back(q[i]);
    // Each quad must see the screen with the previous ones drawn.
    if (reads_destination(blend)) flush(b);
}

}  // namespace

void release_gl_texture(unsigned id) {
    if (g_gl_alive) glDeleteTextures(1, &id);
}

bool Renderer::init(int width, int height, bool es) {
    w_ = width;
    h_ = height;
    std::string head = es ? "#version 300 es\nprecision mediump float;\n" : "#version 330 core\n";
    GLuint vs = compile(GL_VERTEX_SHADER, head + kVertex);
    GLuint fs = compile(GL_FRAGMENT_SHADER, head + kFragment);
    if (!vs || !fs) return false;
    prog_ = glCreateProgram();
    glAttachShader(prog_, vs);
    glAttachShader(prog_, fs);
    glBindAttribLocation(prog_, 0, "a_pos");
    glBindAttribLocation(prog_, 1, "a_uv");
    glBindAttribLocation(prog_, 2, "a_col");
    glBindAttribLocation(prog_, 3, "a_ruv");
    glBindAttribLocation(prog_, 4, "a_tr");
    glBindAttribLocation(prog_, 5, "a_hsv");
    glBindAttribLocation(prog_, 6, "a_tone");
    glLinkProgram(prog_);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        fprintf(stderr, "[gl] program does not link\n");
        return false;
    }
    u_screen_ = glGetUniformLocation(prog_, "u_screen");
    u_tex_ = glGetUniformLocation(prog_, "u_tex");
    u_rule_ = glGetUniformLocation(prog_, "u_rule");
    u_dest_ = glGetUniformLocation(prog_, "u_dest");
    u_mode_ = glGetUniformLocation(prog_, "u_mode");
    u_mask_ = glGetUniformLocation(prog_, "u_mask");
    u_use_mask_ = glGetUniformLocation(prog_, "u_use_mask");
    u_unpremul_ = glGetUniformLocation(prog_, "u_unpremul");
    u_diffuse_ = glGetUniformLocation(prog_, "u_diffuse");

    glGenVertexArrays(1, &vao_);
    glBindVertexArray(vao_);
    glGenBuffers(1, &vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(Vertex) * 4, nullptr, GL_DYNAMIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)0);
    glEnableVertexAttribArray(1);
    glVertexAttribPointer(1, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(2 * sizeof(float)));
    glEnableVertexAttribArray(2);
    glVertexAttribPointer(2, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(4 * sizeof(float)));
    glEnableVertexAttribArray(3);
    glVertexAttribPointer(3, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(8 * sizeof(float)));
    glEnableVertexAttribArray(4);
    glVertexAttribPointer(4, 2, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(10 * sizeof(float)));
    glEnableVertexAttribArray(5);
    glVertexAttribPointer(5, 4, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(12 * sizeof(float)));
    glEnableVertexAttribArray(6);
    glVertexAttribPointer(6, 3, GL_FLOAT, GL_FALSE, sizeof(Vertex), (void*)(16 * sizeof(float)));

    // 1x1 white texture for plain colours.
    const uint8_t white[4] = {255, 255, 255, 255};
    glGenTextures(1, &white_);
    glBindTexture(GL_TEXTURE_2D, white_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, 1, 1, 0, GL_RGBA, GL_UNSIGNED_BYTE, white);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);

    glGenTextures(1, &color_);
    glBindTexture(GL_TEXTURE_2D, color_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glGenTextures(1, &dest_);
    glBindTexture(GL_TEXTURE_2D, dest_);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w_, h_, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glGenFramebuffers(1, &fbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, color_, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE) {
        fprintf(stderr, "[gl] offscreen buffer incomplete\n");
        return false;
    }
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    if (!init_filters(head)) return false;
    g_gl_alive = true;
    return true;
}

bool Renderer::init_filters(const std::string& head) {
    GLuint vs = compile(GL_VERTEX_SHADER, head + kPostVertex);
    GLuint fs = compile(GL_FRAGMENT_SHADER, head + kPostFragment);
    if (!vs || !fs) return false;
    post_prog_ = glCreateProgram();
    glAttachShader(post_prog_, vs);
    glAttachShader(post_prog_, fs);
    glBindAttribLocation(post_prog_, 0, "a_pos");
    glLinkProgram(post_prog_);
    glDeleteShader(vs);
    glDeleteShader(fs);
    GLint ok = 0;
    glGetProgramiv(post_prog_, GL_LINK_STATUS, &ok);
    if (!ok) {
        fprintf(stderr, "[gl] filter program does not link\n");
        return false;
    }
    glUseProgram(post_prog_);
    glUniform1i(glGetUniformLocation(post_prog_, "u_src"), 0);
    for (int i = 0; i < 4; ++i)
        glUniform1i(glGetUniformLocation(post_prog_, ("u_lv" + std::to_string(i)).c_str()), 4 + i);
    pu_op_ = glGetUniformLocation(post_prog_, "u_op");
    pu_rect_ = glGetUniformLocation(post_prog_, "u_rect");
    pu_w_ = glGetUniformLocation(post_prog_, "u_w");
    pu_step_ = glGetUniformLocation(post_prog_, "u_step");
    pu_tu_ = glGetUniformLocation(post_prog_, "u_tu");
    pu_aspect_ = glGetUniformLocation(post_prog_, "u_aspect");
    pu_phase_ = glGetUniformLocation(post_prog_, "u_phase");
    pu_freq_ = glGetUniformLocation(post_prog_, "u_freq");
    pu_power_ = glGetUniformLocation(post_prog_, "u_power");
    pu_center_ = glGetUniformLocation(post_prog_, "u_center");
    // Weights of the original: exp(-0.02 (2k + 1)^2), both sides summing to 1.
    float w[8], sum = 0;
    for (int k = 0; k < 8; ++k) sum += w[k] = std::exp(-0.02f * float((2 * k + 1) * (2 * k + 1)));
    for (float& x : w) x /= 2 * sum;
    glUniform1fv(pu_w_, 8, w);
    glUseProgram(0);
    const float quad[8] = {-1, -1, 1, -1, -1, 1, 1, 1};
    glGenVertexArrays(1, &post_vao_);
    glBindVertexArray(post_vao_);
    glGenBuffers(1, &post_vbo_);
    glBindBuffer(GL_ARRAY_BUFFER, post_vbo_);
    glBufferData(GL_ARRAY_BUFFER, sizeof(quad), quad, GL_STATIC_DRAW);
    glEnableVertexAttribArray(0);
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 2 * sizeof(float), (void*)0);
    glBindVertexArray(0);
    return true;
}

void Renderer::make_buffer(RenderTex& t, int w, int h) {
    w = std::clamp(w, 1, 4096);
    h = std::clamp(h, 1, 4096);
    if (t.tex && t.w == w && t.h == h) return;
    if (!t.tex) glGenTextures(1, &t.tex);
    if (!t.fbo) glGenFramebuffers(1, &t.fbo);
    t.w = w;
    t.h = h;
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
}

void Renderer::filter_pass(RenderTex& dst, int op, unsigned src) {
    glBindFramebuffer(GL_FRAMEBUFFER, dst.fbo);
    glViewport(0, 0, dst.w, dst.h);
    glClearColor(0, 0, 0, 0);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform1i(pu_op_, op);
    glActiveTexture(GL_TEXTURE0);
    glBindTexture(GL_TEXTURE_2D, src);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
}

// Ripple, then the shading blur of the original texture filter (Mware): the
// picture and four copies at 1/2 .. 1/16 size are blurred (16 taps across,
// then down, taps `power` texels apart), and the result moves from the
// full-size blur towards each smaller one by a share that grows with
// level x density x power. Constants read in the original engine.
unsigned Renderer::run_filters(const Sprite& s, unsigned tex, float u0, float v0, float u1, float v1, int w,
                               int h, bool dynamic) {
    bool ripple = s.ripple_power.now > 0 && s.ripple_freq.now > 0;
    float p = std::clamp(s.shade_power.now, 0.f, 1.f);
    bool shade = p > 0;
    if (!ripple && !shade) return 0;  // buffers kept until the sprite goes
    w = std::clamp(w, 1, 4096);
    h = std::clamp(h, 1, 4096);
    char key[256];
    snprintf(key, sizeof key, "%u %g %g %g %g %d %d %g %d %g %d %g %g %g %g %g", tex, u0, v0, u1, v1, w, h, p,
             s.shade_level, s.shade_density, int(ripple), s.ripple_x, s.ripple_y, s.ripple_power.now,
             s.ripple_freq.now, s.ripple_phase);
    FilterChain& fc = filters_[&s];
    if (!dynamic && fc.out && fc.key == key) return fc.out;
    fc.key = key;

    glUseProgram(post_prog_);
    glBindVertexArray(post_vao_);
    glDisable(GL_BLEND);
    make_buffer(fc.full[0], w, h);
    make_buffer(fc.full[1], w, h);
    // The sprite's rectangle of its texture, alone in a buffer.
    glUniform4f(pu_rect_, u0, v0, u1 - u0, v1 - v0);
    filter_pass(fc.full[0], 0, tex);
    glUniform4f(pu_rect_, 0, 0, 1, 1);
    int cur = 0;
    if (ripple) {
        glUniform2f(pu_aspect_, float(w) / float(h), 1.f);
        glUniform1f(pu_phase_, s.ripple_phase * 6.2831853f);
        glUniform1f(pu_freq_, s.ripple_freq.now * 0.0490873852f * float(h));  // pi / 64
        glUniform1f(pu_power_, s.ripple_power.now * 12.8f / float(h));
        glUniform2f(pu_center_, s.ripple_x / float(w), s.ripple_y / float(h));
        filter_pass(fc.full[1], 3, fc.full[0].tex);
        cur = 1;
    }
    if (shade) {
        static const float kA[3] = {3, 5, 10}, kB[3] = {0.05625f, 0.15625f, 0.625f};
        int li = s.shade_level == 4 ? 2 : s.shade_level == 2 ? 1 : 0;
        float sq = kA[li] * kA[li];
        float strength = kB[li] * s.shade_density * 256.f * p * sq;
        static const float kK[4] = {4, 16, 64, 256}, kM[4] = {0.75f, 0.9375f, 63.f / 64.f, 255.f / 256.f};
        float tu[4];
        bool on[4];
        for (int i = 0; i < 4; ++i) {
            float k = sq * kK[i];
            float t = std::min(strength, k) / k;
            on[i] = t * kM[i] >= 1.f / 255.f;
            tu[i] = on[i] ? t : 0.f;
        }
        RenderTex& src = fc.full[cur];
        RenderTex& tmp = fc.full[1 - cur];
        for (int i = 0; i < 4 && on[i]; ++i) {
            make_buffer(fc.level[i][0], w >> (i + 1), h >> (i + 1));
            make_buffer(fc.level[i][1], w >> (i + 1), h >> (i + 1));
            filter_pass(fc.level[i][0], 0, i == 0 ? src.tex : fc.level[i - 1][0].tex);
        }
        auto blur = [&](RenderTex& dst, unsigned from, int fw, int fh, bool down) {
            glUniform2f(pu_step_, down ? 0.f : p / float(fw), down ? p / float(fh) : 0.f);
            filter_pass(dst, 1, from);
        };
        blur(tmp, src.tex, w, h, false);
        for (int i = 3; i >= 0; --i)
            if (on[i]) blur(fc.level[i][1], fc.level[i][0].tex, fc.level[i][0].w, fc.level[i][0].h, false);
        blur(src, tmp.tex, w, h, true);
        for (int i = 3; i >= 0; --i)
            if (on[i]) blur(fc.level[i][0], fc.level[i][1].tex, fc.level[i][1].w, fc.level[i][1].h, true);
        for (int i = 0; i < 4; ++i) {
            glActiveTexture(GL_TEXTURE4 + i);
            glBindTexture(GL_TEXTURE_2D, on[i] ? fc.level[i][0].tex : white_);
        }
        glUniform4f(pu_tu_, tu[0], tu[1], tu[2], tu[3]);
        filter_pass(tmp, 2, src.tex);
        glActiveTexture(GL_TEXTURE0);
        cur = 1 - cur;
    }
    fc.out = fc.full[cur].tex;
    // Back to the sprite program and the target being drawn.
    glUseProgram(prog_);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);
    glBindFramebuffer(GL_FRAMEBUFFER, cur_fbo_);
    glViewport(0, 0, cur_w_, cur_h_);
    return fc.out;
}

void Renderer::shutdown() {
    g_gl_alive = false;
}

// createScreen: the sprite shows a copy of the screen as it was when it was
// created, i.e. the last frame, still in the frame buffer before this one is drawn.
void Renderer::take_captures() {
    std::vector<Sprite*> pending;
    for (Sprite* s : all_sprites())
        if (s->capture_pending) pending.push_back(s);
    if (pending.empty()) return;
    std::vector<uint8_t> frame;
    read_frame(frame);
    for (Sprite* s : pending) {
        int x0, y0, cw, ch;
        if (!screen_copy_rect(*s, w_, h_, x0, y0, cw, ch)) {
            s->capture_pending = false;
            continue;
        }
        auto t = std::make_shared<Texture>();
        t->path = "SCREEN";
        t->w = cw;
        t->h = ch;
        t->keep_pixels = true;  // saveImage and saves read them
        t->rgba.resize(size_t(cw) * ch * 4);
        for (int y = 0; y < ch; ++y)
            std::copy_n(&frame[(size_t(y0 + y) * w_ + x0) * 4], size_t(cw) * 4, &t->rgba[size_t(y) * cw * 4]);
        for (size_t i = 3; i < t->rgba.size(); i += 4) t->rgba[i] = 255;
        set_screen_copy(*s, t);
    }
}

Renderer::RenderTex& Renderer::target_for(const Sprite* s, int w, int h) {
    RenderTex& t = targets_[s];
    w = std::clamp(w, 1, 4096);
    h = std::clamp(h, 1, 4096);
    if (t.tex && t.w == w && t.h == h) return t;
    if (!t.tex) glGenTextures(1, &t.tex);
    if (!t.fbo) glGenFramebuffers(1, &t.fbo);
    t.w = w;
    t.h = h;
    glBindTexture(GL_TEXTURE_2D, t.tex);
    glTexImage2D(GL_TEXTURE_2D, 0, GL_RGBA8, w, h, 0, GL_RGBA, GL_UNSIGNED_BYTE, nullptr);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glBindFramebuffer(GL_FRAMEBUFFER, t.fbo);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, t.tex, 0);
    if (glCheckFramebufferStatus(GL_FRAMEBUFFER) != GL_FRAMEBUFFER_COMPLETE)
        fprintf(stderr, "[gl] render target %dx%d incomplete\n", w, h);
    return t;
}

// Targets of surfaces and masks that no longer exist.
void Renderer::release_dead_targets() {
    const auto& live = all_sprites();
    for (auto it = filters_.begin(); it != filters_.end();) {
        if (std::find(live.begin(), live.end(), it->first) == live.end()) {
            FilterChain& fc = it->second;
            for (RenderTex* t : {&fc.full[0], &fc.full[1], &fc.level[0][0], &fc.level[0][1], &fc.level[1][0],
                                 &fc.level[1][1], &fc.level[2][0], &fc.level[2][1], &fc.level[3][0], &fc.level[3][1]}) {
                if (t->tex) glDeleteTextures(1, &t->tex);
                if (t->fbo) glDeleteFramebuffers(1, &t->fbo);
            }
            it = filters_.erase(it);
        } else {
            ++it;
        }
    }
    if (targets_.empty()) return;
    for (auto it = targets_.begin(); it != targets_.end();) {
        if (std::find(live.begin(), live.end(), it->first) == live.end()) {
            glDeleteTextures(1, &it->second.tex);
            glDeleteFramebuffers(1, &it->second.fbo);
            it = targets_.erase(it);
        } else {
            ++it;
        }
    }
}

void Renderer::bind_target(unsigned fbo, int w, int h, float r, float g, float b, float a) {
    cur_fbo_ = fbo;
    cur_w_ = w;
    cur_h_ = h;
    glBindFramebuffer(GL_FRAMEBUFFER, fbo);
    glViewport(0, 0, w, h);
    glClearColor(r, g, b, a);
    glClear(GL_COLOR_BUFFER_BIT);
    glUniform2f(u_screen_, float(w), float(h));
}

void Renderer::draw_sprites(const std::vector<Sprite*>& list, int w, int h, bool for_mask) {
    Batch batch;
    batch.dest = dest_;
    batch.u_mode = u_mode_;
    batch.u_use_mask = u_use_mask_;
    batch.u_unpremul = u_unpremul_;
    batch.w = std::min(w, w_);
    batch.h = std::min(h, h_);
    for (Sprite* s : list) {
        float alpha = world_alpha(*s);
        // transition(): with a rule image the shader masks the pixels, without
        // one (or on text) it is a plain fade.
        float thr = std::clamp(s->trans.now, 0.f, 1.f);
        bool rule = thr > 0.f && s->trans_rule && s->kind != SpriteKind::Text;
        if (thr > 0.f && !rule) alpha *= 1.f - thr;
        if (alpha <= 0.f) continue;
        Affine m = world_transform(*s);
        const float hsv[4] = {s->hsv_hue.now, s->hsv_sat.now, s->hsv_val.now, s->hsv_glow.now};
        const float tone[3] = {std::clamp(s->nega_power.now, 0.f, 1.f), std::clamp(s->mono_power.now, 0.f, 1.f),
                               std::clamp(s->sepia_power.now, 0.f, 1.f)};
        unsigned mask = 0;
        if (!for_mask && !s->mask_name.empty()) {
            auto it = mask_tex_.find(s->mask_name);
            if (it != mask_tex_.end()) mask = it->second;
        }
        float rgb[4][3];
        for (int i = 0; i < 4; ++i)
            for (int ch = 0; ch < 3; ++ch) rgb[i][ch] = std::clamp(s->color[i][ch].now, 0.f, 1.f);

        if (s->kind == SpriteKind::Text && s->text) {
            const TextData& td = *s->text;
            auto& pages = atlas_pages();
            for (int pass = td.shadow ? 0 : 1; pass < 2; ++pass) {
                float ox = pass == 0 ? td.shadow_dx : 0, oy = pass == 0 ? td.shadow_dy : 0;
                for (const TextGlyph& g : td.glyphs) {
                    if (g.page < 0) continue;
                    const float ga = alpha * text_glyph_alpha(td, g.index);
                    if (ga <= 0.f) continue;
                    if (size_t(g.page) >= pages.size()) continue;
                    unsigned tex = bind_texture(*pages[size_t(g.page)]);
                    const float px[4] = {g.x + ox, g.x + ox + g.w, g.x + ox, g.x + ox + g.w};
                    const float py[4] = {g.y + oy, g.y + oy, g.y + oy + g.h, g.y + oy + g.h};
                    const float uu[4] = {g.u0, g.u1, g.u0, g.u1};
                    const float vv[4] = {g.v0, g.v0, g.v1, g.v1};
                    Vertex q[4];
                    for (int i = 0; i < 4; ++i) {
                        m.apply(px[i], py[i], q[i].x, q[i].y);
                        q[i].u = uu[i];
                        q[i].v = vv[i];
                        const float* c = pass == 0 ? td.shadow_rgb : rgb[i];
                        q[i].r = c[0];
                        q[i].g = c[1];
                        q[i].b = c[2];
                        q[i].a = ga;
                        q[i].hue = hsv[0];
                        q[i].sat = hsv[1];
                        q[i].val = hsv[2];
                        q[i].glow = hsv[3];
                        q[i].nega = tone[0];
                        q[i].mono = tone[1];
                        q[i].sepia = tone[2];
                    }
                    add_quad(batch, tex, s->blend, q, 0, mask);
                }
            }
            continue;
        }

        if (s->width <= 0 || s->height <= 0) continue;
        // A movie is transparent until its first picture is decoded.
        if (s->kind == SpriteKind::Movie && (!s->tex || (!s->tex->gl && s->tex->rgba.empty()))) continue;
        float u0 = 0, v0 = 0, u1 = 1, v1 = 1;
        unsigned tex = white_;
        bool unpremul = false;
        if (s->kind == SpriteKind::Surface) {
            // Contents drawn this frame; GL rows go bottom-up.
            auto it = targets_.find(s);
            if (it == targets_.end() || !it->second.tex) continue;
            tex = it->second.tex;
            unpremul = true;
            u1 = s->width / float(it->second.w);
            v0 = 1;
            v1 = 1 - s->height / float(it->second.h);
        }
        if ((s->kind == SpriteKind::Image || s->kind == SpriteKind::Movie) && s->tex) {
            Texture& t = *s->tex;
            tex = bind_texture(t);
            float sx = s->src_x + s->scroll_u.now, sy = s->src_y + s->scroll_v.now;
            u0 = sx / float(t.w);
            v0 = sy / float(t.h);
            u1 = (sx + s->src_w) / float(t.w);
            v1 = (sy + s->src_h) / float(t.h);
        }
        if (s->uv_off_x != 0 || s->uv_off_y != 0) {  // setUVOffset (edges clamped)
            u0 += s->uv_off_x, u1 += s->uv_off_x;
            float dv = s->kind == SpriteKind::Surface ? -s->uv_off_y : s->uv_off_y;  // GL rows go up
            v0 += dv, v1 += dv;
        }
        // Ripple and shading blur work on the picture before it is drawn.
        if (s->shade_power.now > 0 || (s->ripple_power.now > 0 && s->ripple_freq.now > 0)) {
            int fw = s->kind == SpriteKind::Surface ? int(std::ceil(s->width)) : int(std::ceil(s->src_w));
            int fh = s->kind == SpriteKind::Surface ? int(std::ceil(s->height)) : int(std::ceil(s->src_h));
            bool dynamic = s->kind != SpriteKind::Image;
            flush(batch);
            if (unsigned out = run_filters(*s, tex, u0, v0, u1, v1, fw, fh, dynamic)) {
                tex = out;
                u0 = v0 = 0;
                u1 = v1 = 1;
            }
        }
        const float px[4] = {0, s->width, 0, s->width};
        const float py[4] = {0, 0, s->height, s->height};
        const float uu[4] = {u0, u1, u0, u1};
        const float vv[4] = {v0, v0, v1, v1};
        auto emit = [&](const Affine& mm, float a) {
        Vertex q[4];
        for (int i = 0; i < 4; ++i) {
            mm.apply(px[i], py[i], q[i].x, q[i].y);
            q[i].u = uu[i];
            q[i].v = vv[i];
            q[i].r = rgb[i][0];
            q[i].g = rgb[i][1];
            q[i].b = rgb[i][2];
            q[i].a = a;
            q[i].hue = hsv[0];
            q[i].sat = hsv[1];
            q[i].val = hsv[2];
            q[i].glow = hsv[3];
            q[i].nega = tone[0];
            q[i].mono = tone[1];
            q[i].sepia = tone[2];
            if (rule) {
                q[i].ru = px[i] / s->width;
                q[i].rv = py[i] / s->height;
                q[i].thr = thr;
                q[i].soft = s->trans_rate;
            }
        }
        add_quad(batch, tex, s->blend, q, rule ? bind_texture(*s->trans_rule) : 0, mask, unpremul);
        };
        // setBlur: afterimages at alpha x the sprite's alpha, copy i being the
        // sprite as it was (i + 1) x latency ms earlier; a copy that sits
        // where the sprite is now is left out. As in the original, they are
        // drawn after the sprite, or before it with `back`.
        std::vector<Affine> trail;
        if (s->blur && s->blur->on && !for_mask && s->blur->history.size() > 1) {
            const Sprite::BlurState& b = *s->blur;
            for (int i = 0; i < b.count; ++i) {
                float when = b.clock - float(i + 1) * b.latency;
                const Affine* past = &b.history.front().m;
                for (const auto& h : b.history) {
                    if (h.t > when) break;
                    past = &h.m;
                }
                auto same = [](float x, float y) { return std::fabs(x - y) < 0.5f; };
                auto close = [](float x, float y) { return std::fabs(x - y) < 1e-3f; };
                if (same(past->e, m.e) && same(past->f, m.f) && close(past->a, m.a) && close(past->b, m.b) &&
                    close(past->c, m.c) && close(past->d, m.d))
                    continue;
                trail.push_back(*past);
            }
        }
        float ta = s->blur ? alpha * std::clamp(s->blur->alpha, 0.f, 1.f) : 0.f;
        if (s->blur && s->blur->back)
            for (auto it = trail.rbegin(); it != trail.rend(); ++it) emit(*it, ta);
        emit(m, alpha);
        if (!(s->blur && s->blur->back))
            for (auto it = trail.rbegin(); it != trail.rend(); ++it) emit(*it, ta);
    }
    flush(batch);
}

// Surface the sprite is drawn into: its own setSurface, else its parent's.
static Sprite* surface_of(const Sprite& s) {
    int guard = 0;
    for (const Sprite* p = &s; p && guard < 64; p = p->parent, ++guard)
        if (!p->surface_name.empty()) {
            Sprite* t = find_surface(p->surface_name);
            return t == &s ? nullptr : t;
        }
    return nullptr;
}

void Renderer::draw_scene() {
    take_captures();
    release_dead_targets();
    glUseProgram(prog_);
    glUniform1i(u_tex_, 0);
    glUniform1i(u_rule_, 1);
    glUniform1i(u_dest_, 2);
    glUniform1i(u_mask_, 3);
    glUniform1i(u_mode_, 0);
    glUniform1i(u_use_mask_, 0);
    glUniform1i(u_unpremul_, 0);
    glUniform1i(u_diffuse_, 0);
    // Units 1 to 3 always hold a valid texture (some drivers warn otherwise).
    glActiveTexture(GL_TEXTURE3);
    glBindTexture(GL_TEXTURE_2D, white_);
    glActiveTexture(GL_TEXTURE2);
    glBindTexture(GL_TEXTURE_2D, dest_);
    glActiveTexture(GL_TEXTURE1);
    glBindTexture(GL_TEXTURE_2D, white_);
    glActiveTexture(GL_TEXTURE0);
    glBindVertexArray(vao_);
    glBindBuffer(GL_ARRAY_BUFFER, vbo_);

    // Who draws where: the screen, or a surface (setSurface).
    std::vector<Sprite*> order = draw_order();
    std::vector<Sprite*> on_screen;
    std::unordered_map<Sprite*, std::vector<Sprite*>> in_surface;
    for (Sprite* s : order) {
        Sprite* t = surface_of(*s);
        (t ? in_surface[t] : on_screen).push_back(s);
    }

    // Masks used this frame, each drawn alone into a screen-sized texture
    // (transparent where the mask has nothing).
    mask_tex_.clear();
    for (Sprite* s : order) {
        if (s->mask_name.empty() || mask_tex_.count(s->mask_name)) continue;
        Sprite* m = find_mask(s->mask_name);
        if (!m) {
            mask_tex_[s->mask_name] = 0;  // unknown mask: drawn unmasked
            continue;
        }
        RenderTex& t = target_for(m, w_, h_);
        bind_target(t.fbo, w_, h_, 0, 0, 0, 0);
        if (!erased(*m)) {
            glUniform1i(u_diffuse_, m->diffuse_only);
            draw_sprites({m}, w_, h_, true);
            glUniform1i(u_diffuse_, 0);
        }
        mask_tex_[s->mask_name] = t.tex;
    }

    // Surfaces, the ones drawn into another surface first.
    std::unordered_map<Sprite*, int> state;  // 1: being drawn, 2: done
    auto render_surface = [&](Sprite* surf, auto&& self) -> void {
        int& st = state[surf];
        if (st) return;  // done, or a loop of surfaces
        st = 1;
        auto it = in_surface.find(surf);
        static const std::vector<Sprite*> none;
        const std::vector<Sprite*>& list = it == in_surface.end() ? none : it->second;
        for (Sprite* c : list)
            if (c->kind == SpriteKind::Surface) self(c, self);
        RenderTex& t = target_for(surf, int(std::ceil(surf->width)), int(std::ceil(surf->height)));
        bind_target(t.fbo, t.w, t.h, 0, 0, 0, 0);
        draw_sprites(list, t.w, t.h);
        state[surf] = 2;
    };
    for (Sprite* s : order)
        if (s->kind == SpriteKind::Surface) render_surface(s, render_surface);

    bind_target(fbo_, w_, h_, 0, 0, 0, 1);
    draw_sprites(on_screen, w_, h_);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::present(int ww, int wh, bool fill) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
    float k = std::min(float(ww) / float(w_), float(wh) / float(h_));
    int dw = int(float(w_) * k), dh = int(float(h_) * k);
    int dx = (ww - dw) / 2, dy = (wh - dh) / 2;
    if (fill) dw = ww, dh = wh, dx = dy = 0;
    glBindFramebuffer(GL_READ_FRAMEBUFFER, fbo_);
    glBindFramebuffer(GL_DRAW_FRAMEBUFFER, 0);
    glBlitFramebuffer(0, 0, w_, h_, dx, dy, dx + dw, dy + dh, GL_COLOR_BUFFER_BIT, GL_LINEAR);
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
}

void Renderer::blank(int ww, int wh) {
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    glViewport(0, 0, ww, wh);
    glClearColor(0, 0, 0, 1);
    glClear(GL_COLOR_BUFFER_BIT);
}

bool Renderer::read_frame(std::vector<uint8_t>& rgba) const {
    std::vector<uint8_t> raw(size_t(w_) * h_ * 4);
    glBindFramebuffer(GL_FRAMEBUFFER, fbo_);
    glPixelStorei(GL_PACK_ALIGNMENT, 1);
    glReadPixels(0, 0, w_, h_, GL_RGBA, GL_UNSIGNED_BYTE, raw.data());
    glBindFramebuffer(GL_FRAMEBUFFER, 0);
    rgba.resize(raw.size());
    size_t row = size_t(w_) * 4;
    for (int y = 0; y < h_; ++y)  // GL rows go bottom-up
        std::copy_n(&raw[size_t(h_ - 1 - y) * row], row, &rgba[size_t(y) * row]);
    return true;
}

}  // namespace diesel
