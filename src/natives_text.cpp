// SQText: laid-out text with typewriter reveal.
//
// Text arrives as UTF-8 with "\r\n" line breaks. Lines starting with "//" carry
// the speaker's name and are not drawn here; <...> tags are skipped for now.
// Typing, as computed by the original engine (CText, read in the executable):
// the scripts give a speed from 0 (instant) to 1 (slowest) and the fade time
// of one character at the fastest and slowest speeds, in seconds. Each time t
// gives a rate r = 255 / (60 t) (alpha per 16 ms); the speed s picks
// r_slow + (r_fast - r_slow)(1 - s)^4. Character k of a print starts at alpha
// -48 k (layout, 0x49e6a3 / 0x4a13b8), one progress value v runs from 0 to
// M = 255 + 48 (n - 1) in 16 M / r ms, and character k shows at
// min(v - 48 k, 255): about five characters fade in at the same time. Each
// one fades in or pops up depending on setTypingThreshold (text_glyph_alpha).
#include <algorithm>
#include <cmath>
#include <set>
#include <string>

#include "bind.h"
#include "font.h"
#include "natives.h"
#include "nodes.h"
#include "script.h"

namespace diesel {

namespace {

struct TextObj : SpriteObj {
    std::string raw;               // text as given by the script
    std::string font_name, ruby_font_name;
    float field_w = 0, field_h = 0;
    float pitch_full = 0, pitch_half = 0, row_space = 0;
    float speed = 0.29511747f;     // 0..1, engine default
    float rate_slow = 5.3125f;     // from the max typing time (0.8 s by default)
    float rate_fast = 212.5f;      // from the min typing time (0.02 s by default)
    float typing_rate = 0;         // progress v gained per ms for this print (alpha units)
    float ruby_offset = 0;         // setRubyOffset (no ruby in the English text)
    bool typing = false;           // a print is being typed (not finished)
    bool running = true;           // beginType(1) / beginType(0): the typing advances or waits

    explicit TextObj(HSQUIRRELVM v) : SpriteObj(v) {
        s.kind = SpriteKind::Text;
        s.text = std::make_unique<TextData>();
        all().insert(this);
    }
    ~TextObj() { all().erase(this); }

    static std::set<TextObj*>& all() {
        static std::set<TextObj*> a;
        return a;
    }

    void layout();
};

TextObj& T(HSQUIRRELVM v) { return *static_cast<TextObj*>(self<SpriteObj>(v)); }

std::u32string utf8_decode(const std::string& s) {
    std::u32string out;
    for (size_t i = 0; i < s.size();) {
        unsigned char c = s[i];
        char32_t cp;
        int n;
        if (c < 0x80) { cp = c; n = 1; }
        else if ((c >> 5) == 6) { cp = c & 0x1F; n = 2; }
        else if ((c >> 4) == 14) { cp = c & 0x0F; n = 3; }
        else if ((c >> 3) == 30) { cp = c & 0x07; n = 4; }
        else { ++i; continue; }
        if (i + n > s.size()) break;
        for (int k = 1; k < n; ++k) cp = (cp << 6) | (s[i + k] & 0x3F);
        out += cp;
        i += n;
    }
    return out;
}

// Visible characters: drops "//name" lines, tags and carriage returns.
std::u32string visible_text(const std::string& raw) {
    std::u32string in = utf8_decode(raw), out;
    size_t i = 0;
    bool line_start = true;
    while (i < in.size()) {
        char32_t c = in[i];
        if (line_start && c == U'/' && i + 1 < in.size() && in[i + 1] == U'/') {
            while (i < in.size() && in[i] != U'\n') ++i;
            ++i;
            continue;
        }
        line_start = false;
        if (c == U'<') {
            size_t close = in.find(U'>', i);
            if (close != std::u32string::npos) {
                i = close + 1;
                continue;
            }
        }
        if (c == U'\r') { ++i; continue; }
        if (c == U'\n') line_start = true;
        out += c;
        ++i;
    }
    // Leading and trailing line breaks only frame the text.
    while (!out.empty() && out.front() == U'\n') out.erase(out.begin());
    while (!out.empty() && out.back() == U'\n') out.pop_back();
    return out;
}

bool is_wide(char32_t c) { return c >= 0x1100; }

void TextObj::layout() {
    TextData& td = *s.text;
    td.glyphs.clear();
    const FontSpec* fs = find_font(font_name);
    FontFace* face = fs ? fs->face : nullptr;
    std::u32string text = visible_text(raw);
    td.chars = int(text.size());
    if (!face) {
        static std::set<std::string> warned;
        if (warned.insert(font_name).second) fprintf(stderr, "[text] no font '%s'\n", font_name.c_str());
        s.width = field_w;
        s.height = field_h;
        return;
    }
    float asc = font_ascender(face), line_h = float(fs->size) + row_space;
    float x = 0, y = 0, max_x = 0;
    std::vector<float> pen;  // pen position of each glyph (for word wrap)
    size_t line_first = 0;   // first glyph of the current line
    for (size_t i = 0; i < text.size(); ++i) {
        char32_t c = text[i];
        if (c == U'\n') {
            x = 0;
            y += line_h;
            line_first = td.glyphs.size();
            continue;
        }
        const Glyph& g = glyph(face, c);
        float adv = g.advance + (is_wide(c) ? pitch_full : pitch_half);
        if (field_w > 0 && x + adv > field_w && x > 0) {
            // Move the word being written to the next line (Latin text only).
            size_t k = td.glyphs.size();
            if (!is_wide(c) && c != U' ')
                while (k > line_first && text[size_t(td.glyphs[k - 1].index)] != U' ') --k;
            if (k == line_first) k = td.glyphs.size();  // one long word: break here
            float dx = k < td.glyphs.size() ? pen[k] : x;
            for (size_t j = k; j < td.glyphs.size(); ++j) {
                td.glyphs[j].x -= dx;
                td.glyphs[j].y += line_h;
                pen[j] -= dx;
            }
            x -= dx;
            y += line_h;
            line_first = k;
            if (c == U' ' && x == 0) continue;  // no space at the start of a line
        }
        TextGlyph tg{x + float(g.left), y + asc - float(g.top), float(g.w), float(g.h), g.page,
                     g.u0, g.v0, g.u1, g.v1, int(i)};
        td.glyphs.push_back(tg);
        pen.push_back(x);
        x += adv;
        max_x = std::max(max_x, x);
    }
    s.width = field_w > 0 ? field_w : max_x;
    s.height = field_h > 0 ? field_h : y + line_h;
}

// Rate of the typing progress (alpha units per ms) for the current speed;
// 0 when the speed is 0 (text shown at once).
float typing_rate_ms(const TextObj& t) {
    if (t.speed <= 0) return 0;
    float k = (1 - t.speed) * (1 - t.speed);
    float rate = t.rate_slow + (t.rate_fast - t.rate_slow) * k * k;
    return rate > 0 ? rate / 16.f : 0.f;
}

// Types the characters from `from` to the end (the ones before stay shown).
void start_typing(TextObj& t, int from) {
    TextData& td = *t.s.text;
    from = std::clamp(from, 0, td.chars);
    td.typed_from = from;
    td.type_value = 0;
    td.type_end = type_end_for(td.chars - from);
    t.typing_rate = typing_rate_ms(t);
    t.typing = t.typing_rate > 0 && td.type_end > 0;
    if (!t.typing) td.type_value = td.type_end;
}

void show_all(TextObj& t) {
    t.typing = false;
    t.s.text->type_value = t.s.text->type_end;
}

SQInteger tx_initialize(HSQUIRRELVM) { return 0; }

SQInteger tx_setFont(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.font_name = args(v, 2);
    t.layout();
    return 0;
}

SQInteger tx_setRubyFont(HSQUIRRELVM v) { T(v).ruby_font_name = args(v, 2); return 0; }

// create(text): replaces the text, shown at once.
SQInteger tx_create(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.raw = args(v, 2);
    t.layout();
    t.s.text->typed_from = t.s.text->chars;
    t.s.text->type_end = 0;
    show_all(t);
    return ret(v, 0);
}

// print(text): appends; the new characters are typed.
SQInteger tx_print(HSQUIRRELVM v) {
    TextObj& t = T(v);
    int before = t.s.text->chars;
    t.raw += args(v, 2);
    t.layout();
    start_typing(t, before);
    return 0;
}

SQInteger tx_clear(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.raw.clear();
    t.layout();
    t.s.text->typed_from = 0;
    t.s.text->type_end = 0;
    show_all(t);
    return 0;
}

SQInteger tx_pushAll(HSQUIRRELVM v) {
    show_all(T(v));
    return 0;
}

// beginType(on): the typing advances (1) or waits where it is (0). The
// original only sets a flag (CText+0x128, 0x4a91e0) tested by the update
// (0x4a6df7); CNutText.pause / stop pass 0 and onResume / start pass 1. Here
// the flag starts on, so a print the scripts never begin still types.
SQInteger tx_beginType(HSQUIRRELVM v) {
    T(v).running = argi(v, 2, 0) != 0;
    return 0;
}

// resetType(): the whole text goes back to before its typing (CNutText.start
// then calls beginType(1): the text sample of the options types itself again).
SQInteger tx_resetType(HSQUIRRELVM v) {
    start_typing(T(v), 0);
    return 0;
}

SQInteger tx_isTyping(HSQUIRRELVM v) { return retb(v, T(v).typing); }

SQInteger tx_setField(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.field_w = float(argi(v, 2));
    t.field_h = float(argi(v, 3));
    t.layout();
    return 0;
}

SQInteger tx_getFieldSize(HSQUIRRELVM v) { return ret_vec2(v, T(v).field_w, T(v).field_h); }

SQInteger tx_setPitchSpace(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.pitch_full = float(argi(v, 2));
    t.pitch_half = float(argi(v, 3));
    t.layout();
    return 0;
}

SQInteger tx_setRowSpace(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.row_space = float(argi(v, 2));
    t.layout();
    return 0;
}

SQInteger tx_setShadow(HSQUIRRELVM v) {
    TextData& td = *T(v).s.text;
    td.shadow = argi(v, 2) != 0;
    if (argc(v) >= 4) {
        td.shadow_dx = argf(v, 4, 2);
        td.shadow_dy = argf(v, 5, 2);
    }
    return 0;
}

SQInteger tx_setShadowColor(HSQUIRRELVM v) {
    TextData& td = *T(v).s.text;
    for (int ch = 0; ch < 3; ++ch) td.shadow_rgb[ch] = argf(v, 3 + ch);
    return 0;
}

// setTypingSpeed during a print keeps the share already typed.
SQInteger tx_setTypingSpeed(HSQUIRRELVM v) {
    TextObj& t = T(v);
    t.speed = argf(v, 2);
    if (t.typing) {
        // The original keeps the progress and recomputes the duration from it.
        t.typing_rate = typing_rate_ms(t);
        if (t.typing_rate <= 0) show_all(t);
    }
    return 0;
}
SQInteger tx_getTypingSpeed(HSQUIRRELVM v) { return ret(v, T(v).speed); }
float typing_rate(float seconds) { return seconds > 0 ? 255.f / (60.f * seconds) : 0.f; }
SQInteger tx_setMinTypingTime(HSQUIRRELVM v) { T(v).rate_fast = typing_rate(argf(v, 2)); return 0; }
SQInteger tx_setMaxTypingTime(HSQUIRRELVM v) { T(v).rate_slow = typing_rate(argf(v, 2)); return 0; }
SQInteger tx_getMinTypingTime(HSQUIRRELVM v) { float r = T(v).rate_fast; return ret(v, r > 0 ? 255.f / (60.f * r) : 0.f); }
SQInteger tx_getMaxTypingTime(HSQUIRRELVM v) { float r = T(v).rate_slow; return ret(v, r > 0 ? 255.f / (60.f * r) : 0.f); }
SQInteger tx_getString(HSQUIRRELVM v) { return ret(v, T(v).raw); }

// getCharacterRect(index) -> Rect2D in the text's space.
SQInteger tx_getCharacterRect(HSQUIRRELVM v) {
    TextObj& t = T(v);
    int idx = argi(v, 2);
    const auto& gl = t.s.text->glyphs;
    if (gl.empty()) return ret_floats(v, {0, 0, 0, 0});
    const TextGlyph* best = &gl.back();
    for (const TextGlyph& g : gl)
        if (g.index == idx) {
            best = &g;
            break;
        }
    return ret_floats(v, {best->x, best->y, best->w, best->h});
}

// Typing progress in ms (saved and restored by the save scripts).
SQInteger tx_getTypingTimer(HSQUIRRELVM v) {
    TextObj& t = T(v);
    return ret(v, t.typing_rate > 0 ? t.s.text->type_value / t.typing_rate : 0.f);
}
SQInteger tx_setTypingTimer(HSQUIRRELVM v) {
    TextObj& t = T(v);
    TextData& td = *t.s.text;
    if (t.typing_rate <= 0) return 0;
    td.type_value = std::clamp(argf(v, 2) * t.typing_rate, 0.f, td.type_end);
    t.typing = td.type_value < td.type_end;
    return 0;
}

// setTypingThreshold(t), t in 0..1 (the scripts pass 0.9 for the text box,
// the backlog and the config sample): kept on the 0..255 scale like the
// original (0x4f4680 truncates t * 255 and stores it at CText+0x51c).
SQInteger tx_setTypingThreshold(HSQUIRRELVM v) {
    T(v).s.text->threshold = int(double(argf(v, 2)) * 255.0);
    return 0;
}

// setRubyOffset(dy): vertical offset of the ruby (CText+0x158, then a new
// layout). Kept, but the English text has no ruby, so it changes nothing.
SQInteger tx_setRubyOffset(HSQUIRRELVM v) {
    T(v).ruby_offset = argf(v, 2);
    return 0;
}

// Accepted without effect: shading of the shadow (every font the game makes
// has a shading power of 0 or 0.001 and a density of 0 or 100: no visible
// shading is expected; deduced, not read).
SQInteger tx_nothing(HSQUIRRELVM) { return 0; }

}  // namespace

void update_texts(float ms) {
    for (TextObj* t : TextObj::all()) {
        if (!t->typing || !t->running) continue;
        TextData& td = *t->s.text;
        td.type_value += ms * t->s.time_scale * t->typing_rate;
        if (td.type_value >= td.type_end) {
            td.type_value = td.type_end;
            t->typing = false;
        }
    }
}

void register_text_natives(ScriptHost& host, HSQUIRRELVM v) {
    fonts_init(host.vfs());
    std::vector<Method> m = {
        {"initialize", tx_initialize},
        {"setFont", tx_setFont},
        {"setRubyFont", tx_setRubyFont},
        {"create", tx_create},
        {"print", tx_print},
        {"clear", tx_clear},
        {"pushAll", tx_pushAll},
        {"beginType", tx_beginType},
        {"resetType", tx_resetType},
        {"isTyping", tx_isTyping},
        {"setField", tx_setField},
        {"getFieldSize", tx_getFieldSize},
        {"setPitchSpace", tx_setPitchSpace},
        {"setRowSpace", tx_setRowSpace},
        {"setShadow", tx_setShadow},
        {"setShadowColor", tx_setShadowColor},
        {"setTypingSpeed", tx_setTypingSpeed},
        {"getTypingSpeed", tx_getTypingSpeed},
        {"setMinTypingTime", tx_setMinTypingTime},
        {"setMaxTypingTime", tx_setMaxTypingTime},
        {"getMinTypingTime", tx_getMinTypingTime},
        {"getMaxTypingTime", tx_getMaxTypingTime},
        {"getString", tx_getString},
        {"getCharacterRect", tx_getCharacterRect},
        {"getTypingTimer", tx_getTypingTimer},
        {"setTypingTimer", tx_setTypingTimer},
        {"setRubyOffset", tx_setRubyOffset},
        {"setShadowShadingParameter", tx_nothing},
        {"setTypingThreshold", tx_setTypingThreshold},
    };
    for (const Method& nm : node_methods()) m.push_back(nm);
    // setFontColor(num, r, g, b, time, tempo) colours the glyphs like setColor.
    for (const Method& nm : node_methods()) {
        if (std::string(nm.name) == "setColor") m.push_back({"setFontColor", nm.fn});
        if (std::string(nm.name) == "getColor") m.push_back({"getFontColor", nm.fn});
    }
    define_class<TextObj>(v, "SQText", m);
}

size_t live_texts() { return TextObj::all().size(); }

}  // namespace diesel
