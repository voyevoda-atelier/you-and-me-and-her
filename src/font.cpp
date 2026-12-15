#include "font.h"

#include <cstdio>
#include <cstring>
#include <map>
#include <unordered_map>

#include <ft2build.h>
#include FT_FREETYPE_H

namespace diesel {

namespace {

constexpr int kPage = 1024;  // atlas page size

struct FontFile {
    Bytes data;  // FreeType reads from memory: must outlive the faces
};

struct State {
    Vfs* vfs = nullptr;
    FT_Library ft = nullptr;
    std::map<std::string, std::string> family_files;  // family -> archive path
    std::map<std::string, std::unique_ptr<FontFile>> files;
    std::map<std::string, FontSpec> fonts;            // registered names
    std::map<std::pair<std::string, int>, std::unique_ptr<FontFace>> faces;
    std::string fallback;
    // atlas packing
    int pen_x = 0, pen_y = 0, row_h = 0;
};

State& st() {
    static State s;
    return s;
}

std::string ascii_only(const std::string& s) {
    std::string o;
    for (unsigned char c : s)
        if (c < 0x80) o += char(c);
    return o;
}

}  // namespace

struct FontFace {
    FT_Face face = nullptr;
    int size = 0;
    std::unordered_map<char32_t, Glyph> glyphs;
};

std::vector<std::shared_ptr<Texture>>& atlas_pages() {
    static std::vector<std::shared_ptr<Texture>> p;
    return p;
}

void fonts_init(Vfs& vfs) {
    State& s = st();
    s.vfs = &vfs;
    if (!s.ft && FT_Init_FreeType(&s.ft)) {
        fprintf(stderr, "[font] FreeType does not start\n");
        return;
    }
    // [Font] of setting.ini: family = "media/font/file". Keys are Shift-JIS, so
    // they are compared on their ASCII characters only.
    Bytes ini;
    if (vfs.read("setting.ini", ini) || vfs.read("system/setting.ini", ini)) {
        std::string text(ini.begin(), ini.end()), section;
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
            if (section != "Font" || eq == std::string::npos) continue;
            std::string val = line.substr(eq + 1);
            if (val.size() >= 2 && val[0] == '"') val = val.substr(1, val.find('"', 1) - 1);
            s.family_files[ascii_only(line.substr(0, eq))] = val;
            if (s.fallback.empty()) s.fallback = val;
        }
    }
}

void register_font_file(const std::string& family, const std::string& path) {
    st().family_files[ascii_only(family)] = path;
}

static FontFace* open_face(const std::string& family, int size) {
    State& s = st();
    if (!s.ft || !s.vfs) return nullptr;
    auto key = std::make_pair(family, size);
    auto it = s.faces.find(key);
    if (it != s.faces.end()) return it->second.get();
    std::string path;
    auto f = s.family_files.find(ascii_only(family));
    path = f != s.family_files.end() ? f->second : s.fallback;
    if (path.empty()) return nullptr;
    auto& file = s.files[path];
    if (!file) {
        file = std::make_unique<FontFile>();
        if (!s.vfs->read(path, file->data)) {
            fprintf(stderr, "[font] missing %s\n", path.c_str());
            s.files.erase(path);
            return nullptr;
        }
    }
    auto face = std::make_unique<FontFace>();
    if (FT_New_Memory_Face(s.ft, file->data.data(), FT_Long(file->data.size()), 0, &face->face)) {
        fprintf(stderr, "[font] cannot open %s\n", path.c_str());
        return nullptr;
    }
    FT_Set_Pixel_Sizes(face->face, 0, FT_UInt(size));
    face->size = size;
    fprintf(stdout, "[font] %s %dpx -> %s\n", family.c_str(), size, path.c_str());
    FontFace* r = face.get();
    s.faces[key] = std::move(face);
    return r;
}

void register_font(const std::string& name, const std::string& family, int size, int weight) {
    FontSpec spec;
    spec.name = name;
    spec.family = family;
    spec.size = size > 0 ? size : 24;
    spec.weight = weight;
    st().fonts[name] = spec;
}

const FontSpec* find_font(const std::string& name) {
    State& s = st();
    auto it = s.fonts.find(name);
    if (it == s.fonts.end()) return nullptr;
    if (!it->second.face) it->second.face = open_face(it->second.family, it->second.size);
    return &it->second;
}

float font_ascender(FontFace* f) {
    return f ? float(f->face->size->metrics.ascender) / 64.f : 0.f;
}

float font_line_height(FontFace* f) {
    return f ? float(f->face->size->metrics.height) / 64.f : 24.f;
}

static bool place(int w, int h, int& x, int& y, int& page) {
    State& s = st();
    auto& pages = atlas_pages();
    if (w + 2 > kPage || h + 2 > kPage) return false;
    if (pages.empty() || s.pen_x + w + 1 > kPage) {
        s.pen_x = 1;
        s.pen_y += s.row_h + 1;
        s.row_h = 0;
    }
    if (pages.empty() || s.pen_y + h + 1 > kPage) {
        auto t = std::make_shared<Texture>();
        t->path = "<glyph atlas>";
        t->keep_pixels = true;
        t->w = t->h = kPage;
        t->rgba.assign(size_t(kPage) * kPage * 4, 0);
        for (size_t i = 0; i < t->rgba.size(); i += 4) t->rgba[i] = t->rgba[i + 1] = t->rgba[i + 2] = 255;
        pages.push_back(t);
        s.pen_x = s.pen_y = 1;
        s.row_h = 0;
    }
    x = s.pen_x;
    y = s.pen_y;
    page = int(pages.size()) - 1;
    s.pen_x += w + 1;
    if (h > s.row_h) s.row_h = h;
    return true;
}

const Glyph& glyph(FontFace* f, char32_t c) {
    static Glyph empty;
    if (!f) return empty;
    auto it = f->glyphs.find(c);
    if (it != f->glyphs.end()) return it->second;
    Glyph g;
    FT_UInt idx = FT_Get_Char_Index(f->face, c);
    if (FT_Load_Glyph(f->face, idx, FT_LOAD_RENDER | FT_LOAD_TARGET_NORMAL) == 0) {
        FT_GlyphSlot slot = f->face->glyph;
        const FT_Bitmap& bm = slot->bitmap;
        g.advance = float(slot->advance.x) / 64.f;
        g.left = slot->bitmap_left;
        g.top = slot->bitmap_top;
        g.w = int(bm.width);
        g.h = int(bm.rows);
        int x, y, page;
        if (g.w > 0 && g.h > 0 && bm.pixel_mode == FT_PIXEL_MODE_GRAY && place(g.w, g.h, x, y, page)) {
            Texture& t = *atlas_pages()[size_t(page)];
            for (int r = 0; r < g.h; ++r)
                for (int col = 0; col < g.w; ++col)
                    t.rgba[(size_t(y + r) * kPage + size_t(x + col)) * 4 + 3] =
                        bm.buffer[r * bm.pitch + col];
            t.dirty = true;
            g.page = page;
            g.u0 = float(x) / kPage;
            g.v0 = float(y) / kPage;
            g.u1 = float(x + g.w) / kPage;
            g.v1 = float(y + g.h) / kPage;
        }
    }
    return f->glyphs.emplace(c, g).first->second;
}

}  // namespace diesel
