#include "ui/draw.hpp"

#include <ft2build.h>
#include FT_FREETYPE_H

#include <map>
#include <sys/stat.h>
#include <vector>

struct FontFace {
    FT_Face face = nullptr;
    int pixel = 0;
    int ascender = 0;  // px
    int height = 0;    // px (line height)
};

namespace {
FT_Library g_ft = nullptr;

struct Glyph {
    int w = 0, h = 0, left = 0, top = 0, advance = 0;
    std::vector<uint8_t> gray;  // w*h, 8-bit coverage
};
std::map<std::pair<FontFace*, uint32_t>, Glyph> g_glyphs;

bool file_exists(const char* p) { struct stat st; return ::stat(p, &st) == 0; }

FontFace* open_face(const char* const* paths, int n, int px) {
    if (!g_ft) return nullptr;
    for (int i = 0; i < n; ++i) {
        if (!file_exists(paths[i])) continue;
        FT_Face face = nullptr;
        if (FT_New_Face(g_ft, paths[i], 0, &face) != 0) continue;
        FT_Set_Pixel_Sizes(face, 0, px);
        FontFace* f = new FontFace();
        f->face = face;
        f->pixel = px;
        f->ascender = (int)(face->size->metrics.ascender >> 6);
        f->height = (int)(face->size->metrics.height >> 6);
        return f;
    }
    return nullptr;
}

// Decode one UTF-8 codepoint starting at i; advances i past it.
uint32_t utf8_next(const std::string& s, size_t& i) {
    unsigned char c = (unsigned char)s[i++];
    if (c < 0x80) return c;
    int extra; uint32_t cp;
    if ((c & 0xE0) == 0xC0) { extra = 1; cp = c & 0x1F; }
    else if ((c & 0xF0) == 0xE0) { extra = 2; cp = c & 0x0F; }
    else if ((c & 0xF8) == 0xF0) { extra = 3; cp = c & 0x07; }
    else return '?';
    for (int k = 0; k < extra && i < s.size(); ++k) {
        unsigned char cc = (unsigned char)s[i];
        if ((cc & 0xC0) != 0x80) break;
        cp = (cp << 6) | (cc & 0x3F);
        ++i;
    }
    return cp;
}

const Glyph* glyph_for(FontFace* f, uint32_t cp) {
    auto key = std::make_pair(f, cp);
    auto it = g_glyphs.find(key);
    if (it != g_glyphs.end()) return &it->second;
    if (!f || !f->face) return nullptr;
    if (FT_Load_Char(f->face, cp, FT_LOAD_RENDER) != 0) return nullptr;
    FT_GlyphSlot gs = f->face->glyph;
    Glyph g;
    g.w = gs->bitmap.width;
    g.h = gs->bitmap.rows;
    g.left = gs->bitmap_left;
    g.top = gs->bitmap_top;
    g.advance = (int)(gs->advance.x >> 6);
    g.gray.resize((size_t)g.w * g.h);
    for (int y = 0; y < g.h; ++y)
        for (int x = 0; x < g.w; ++x)
            g.gray[(size_t)y * g.w + x] = gs->bitmap.buffer[y * gs->bitmap.pitch + x];
    auto res = g_glyphs.emplace(key, std::move(g));
    return &res.first->second;
}
} // namespace

bool Fonts::load() {
    if (!g_ft && FT_Init_FreeType(&g_ft) != 0) return false;

    static const char* sans[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans.ttf",
        "/usr/share/fonts/TTF/DejaVuSans.ttf",
    };
    static const char* sans_bold[] = {
        "/usr/share/fonts/truetype/dejavu/DejaVuSans-Bold.ttf",
        "/usr/share/fonts/TTF/DejaVuSans-Bold.ttf",
    };
    static const char* mono_paths[] = {
        "/usr/share/fonts/truetype/jetbrains-mono/JetBrainsMono-Regular.ttf",
        "/usr/share/fonts/truetype/dejavu/DejaVuSansMono.ttf",
        "/usr/share/fonts/TTF/JetBrainsMono-Regular.ttf",
    };

    title    = open_face(sans_bold, 2, 18);
    subtitle = open_face(sans, 2, 13);
    list     = open_face(sans, 2, 13);
    small    = open_face(sans, 2, 12);
    mono     = open_face(mono_paths, 3, 12);

    if (!title) title = subtitle ? subtitle : list;
    if (!mono) mono = small;
    return title && subtitle && list && small && mono;
}

void Fonts::unload() {
    text_cache_clear();
    FontFace* seen[5] = {nullptr, nullptr, nullptr, nullptr, nullptr};
    int n = 0;
    auto close_once = [&](FontFace*& f) {
        if (!f) return;
        for (int i = 0; i < n; ++i) if (seen[i] == f) { f = nullptr; return; }
        seen[n++] = f;
        if (f->face) FT_Done_Face(f->face);
        delete f;
        f = nullptr;
    };
    close_once(title); close_once(subtitle); close_once(list);
    close_once(small); close_once(mono);
    if (g_ft) { FT_Done_FreeType(g_ft); g_ft = nullptr; }
}

int text_width(FontFace* f, const std::string& s) {
    if (!f) return 0;
    int w = 0;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        const Glyph* g = glyph_for(f, cp);
        if (g) w += g->advance;
    }
    return w;
}

void draw_text(Framebuffer& fb, FontFace* f, const std::string& s,
               int x, int y, Color c, Align align) {
    if (!f || s.empty()) return;
    int pen = x;
    if (align != Align::Left) {
        int tw = text_width(f, s);
        pen = (align == Align::Center) ? x - tw / 2 : x - tw;
    }
    const int baseline = y + f->ascender;
    size_t i = 0;
    while (i < s.size()) {
        uint32_t cp = utf8_next(s, i);
        const Glyph* g = glyph_for(f, cp);
        if (!g) continue;
        for (int gy = 0; gy < g->h; ++gy) {
            for (int gx = 0; gx < g->w; ++gx) {
                uint8_t cov = g->gray[(size_t)gy * g->w + gx];
                if (!cov) continue;
                Color pc{c.r, c.g, c.b, (uint8_t)((cov * c.a) / 255)};
                fb.put_pixel(pen + g->left + gx, baseline - g->top + gy, pc);
            }
        }
        pen += g->advance;
    }
}

std::string fit_text(FontFace* f, const std::string& s, int max_w) {
    if (!f || text_width(f, s) <= max_w) return s;
    const std::string ell = "\xE2\x80\xA6";  // …
    std::string out = s;
    // Trim whole UTF-8 characters off the end until it fits.
    while (!out.empty() && text_width(f, out + ell) > max_w) {
        size_t cut = out.size() - 1;
        while (cut > 0 && ((unsigned char)out[cut] & 0xC0) == 0x80) --cut;
        out.erase(cut);
    }
    return out + ell;
}

void text_cache_clear() { g_glyphs.clear(); }
