// Fonts (FreeType) and the glyph atlas shared by every text.
//
// The scripts register fonts by name: loadSystemFont(name, family, size,
// weight, ...). Families are mapped to the files of font.npk through the
// [Font] section of setting.ini; unknown families (Windows fonts such as
// "MS PGothic") fall back to the first font of the archive.
#pragma once

#include <memory>
#include <string>
#include <vector>

#include "npk.h"
#include "sprite.h"

namespace diesel {

struct Glyph {
    int page = -1;            // atlas page, -1 for an empty glyph (space)
    float u0, v0, u1, v1;     // atlas coordinates
    int w = 0, h = 0;         // bitmap size
    int left = 0, top = 0;    // bearing from the pen position (top: above the baseline)
    float advance = 0;
};

struct FontFace;  // FreeType face at one pixel size

struct FontSpec {
    std::string name, family;
    int size = 24, weight = 400;
    FontFace* face = nullptr;
};

void fonts_init(Vfs& vfs);
// loadSystemFont / loadFont
void register_font(const std::string& name, const std::string& family, int size, int weight);
void register_font_file(const std::string& family, const std::string& path);
const FontSpec* find_font(const std::string& name);

const Glyph& glyph(FontFace* face, char32_t c);
float font_ascender(FontFace* face);
float font_line_height(FontFace* face);
// Atlas pages, as textures (re-uploaded when `dirty`).
std::vector<std::shared_ptr<Texture>>& atlas_pages();

}  // namespace diesel
