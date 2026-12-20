#include "ui/icons.hpp"
#include "ui/theme.hpp"

#include <cmath>

using namespace ui;

namespace {

constexpr float PI = 3.14159265f;
int g_set = 0;

// Per-style parameters. Index: 0 soft, 1 modern, 2 techno, 3 soothing, 4 sharp.
struct Style {
    int  thick;    // stroke thickness for outline glyphs
    int  round;    // corner radius for filled glyphs
    bool filled;   // filled vs outlined
    bool neon;     // draw an accent2 glow pad behind (techno)
    bool pointed;  // exaggerate points (sharp)
};
const Style STYLES[5] = {
    {3, 5, true,  false, false},  // soft:    thick, very rounded, filled
    {2, 1, false, false, false},  // modern:  medium outline
    {2, 0, true,  true,  false},  // techno:  filled + neon pad, angular
    {1, 2, false, false, false},  // soothing:thin, gently rounded outline
    {4, 0, true,  false, true },  // sharp:   bold filled, pointed
};
inline const Style& S() { return STYLES[g_set]; }

// Round the three corners of a filled triangle (used by the soft set).
void round_tips(Framebuffer& r, int x1, int y1, int x2, int y2, int x3, int y3, Color c) {
    fill_circle(r, x1, y1, 2, c);
    fill_circle(r, x2, y2, 2, c);
    fill_circle(r, x3, y3, 2, c);
}

void thick_line(Framebuffer& r, int x0, int y0, int x1, int y1, Color c, int t) {
    const int h = t / 2;
    for (int i = -h; i <= h; ++i) {
        draw_line(r, x0, y0 + i, x1, y1 + i, c);
        draw_line(r, x0 + i, y0, x1 + i, y1, c);
    }
}

void tri(Framebuffer& r, int x1, int y1, int x2, int y2, int x3, int y3, Color c,
         bool fill, int t) {
    if (fill) fill_triangle(r, x1, y1, x2, y2, x3, y3, c);
    else {
        thick_line(r, x1, y1, x2, y2, c, t);
        thick_line(r, x2, y2, x3, y3, c, t);
        thick_line(r, x3, y3, x1, y1, c, t);
    }
}

void bar(Framebuffer& r, int x, int y, int w, int h, Color c, const Style& s) {
    if (s.filled) {
        if (s.round > 0) fill_round_rect(r, x, y, w, h, s.round, c);
        else fill_rect(r, x, y, w, h, c);
    } else {
        thick_line(r, x, y, x + w, y, c, s.thick);
        thick_line(r, x, y + h, x + w, y + h, c, s.thick);
        thick_line(r, x, y, x, y + h, c, s.thick);
        thick_line(r, x + w, y, x + w, y + h, c, s.thick);
    }
}

// Techno glow pad: a faint accent2 rounded rect behind the glyph.
void glow(Framebuffer& r, int cx, int cy, int rad) {
    if (!S().neon) return;
    Color g = ACCENT2; g.a = 0x33;
    fill_round_rect(r, cx - rad, cy - rad, rad * 2, rad * 2, 4, g);
}

} // namespace

namespace icons {

void set(int idx) { if (idx < 0) idx = 0; if (idx > 4) idx = 4; g_set = idx; }
int  get() { return g_set; }

void play(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    const int tip = s.pointed ? 10 : 8;
    tri(r, cx - 6, cy - 8, cx - 6, cy + 8, cx + tip, cy, c, s.filled, s.thick);
    if (g_set == 0) round_tips(r, cx - 6, cy - 8, cx - 6, cy + 8, cx + tip, cy, c);
}

void pause(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    const int bw = s.pointed ? 5 : 4;
    bar(r, cx - 6, cy - 8, bw, 16, c, s);
    bar(r, cx + 2, cy - 8, bw, 16, c, s);
}

void next(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    tri(r, cx - 8, cy - 7, cx - 8, cy + 7, cx + 1, cy, c, s.filled, s.thick);
    if (g_set == 0) round_tips(r, cx - 8, cy - 7, cx - 8, cy + 7, cx + 1, cy, c);
    bar(r, cx + 3, cy - 7, 3, 14, c, s);
}

void prev(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    tri(r, cx + 8, cy - 7, cx + 8, cy + 7, cx - 1, cy, c, s.filled, s.thick);
    if (g_set == 0) round_tips(r, cx + 8, cy - 7, cx + 8, cy + 7, cx - 1, cy, c);
    bar(r, cx - 6, cy - 7, 3, 14, c, s);
}

void list(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 11);
    const int t = s.thick + (s.filled ? 1 : 0);
    for (int i = -1; i <= 1; ++i) {
        const int y = cy + i * 6;
        if (s.round > 0) fill_round_rect(r, cx - 8, y - t / 2, 16, t, 1, c);
        else fill_rect(r, cx - 8, y - t / 2, 16, t, c);
    }
}

void menu(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    // Cog: 6 rounded teeth around a ringed hub.
    const int tr = s.pointed ? 3 : 2;
    for (int k = 0; k < 6; ++k) {
        const float t = k * PI / 3.0f;
        fill_circle(r, cx + (int)(std::cos(t) * 9), cy + (int)(std::sin(t) * 9), tr, c);
    }
    fill_circle(r, cx, cy, 7, c);
    fill_circle(r, cx, cy, 4, BG);
    fill_circle(r, cx, cy, 2, c);
}

void repeat(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    glow(r, cx, cy, 12);
    fill_circle(r, cx, cy, 8, c);
    fill_circle(r, cx, cy, 5, BG);
    tri(r, cx + 4, cy - 10, cx + 10, cy - 6, cx + 4, cy - 2, c, true, 1);
    if (mode == 2 && f) draw_text(r, f, "1", cx, cy - 7, c, Align::Center);
}

void shuffle(Framebuffer& r, int cx, int cy, Color c) {
    const Style& s = S();
    glow(r, cx, cy, 12);
    const int t = s.thick < 1 ? 1 : s.thick;
    const int yT = cy - 5, yB = cy + 5;
    const int xl = cx - 9, xa = cx - 4, xb = cx + 4, xr = cx + 7;
    // Two arrows: flat left tail -> single cross -> flat right tail, heads right.
    thick_line(r, xl, yT, xa, yT, c, t);  thick_line(r, xa, yT, xb, yB, c, t);  thick_line(r, xb, yB, xr, yB, c, t);
    thick_line(r, xl, yB, xa, yB, c, t);  thick_line(r, xa, yB, xb, yT, c, t);  thick_line(r, xb, yT, xr, yT, c, t);
    fill_triangle(r, xr - 2, yT - 4, xr - 2, yT + 4, xr + 4, yT, c);
    fill_triangle(r, xr - 2, yB - 4, xr - 2, yB + 4, xr + 4, yB, c);
}

void repeat_sm(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    fill_circle(r, cx, cy, 5, c);
    fill_circle(r, cx, cy, 3, BG);
    fill_triangle(r, cx + 2, cy - 6, cx + 6, cy - 3, cx + 2, cy, c);
    if (mode == 2 && f) draw_text(r, f, "1", cx, cy - 4, c, Align::Center);
}

void shuffle_sm(Framebuffer& r, int cx, int cy, Color c) {
    const int yT = cy - 3, yB = cy + 3;
    const int xl = cx - 6, xa = cx - 2, xb = cx + 2, xr = cx + 5;
    draw_line(r, xl, yT, xa, yT, c); draw_line(r, xa, yT, xb, yB, c); draw_line(r, xb, yB, xr, yB, c);
    draw_line(r, xl, yB, xa, yB, c); draw_line(r, xa, yB, xb, yT, c); draw_line(r, xb, yT, xr, yT, c);
    fill_triangle(r, xr - 1, yT - 2, xr - 1, yT + 2, xr + 3, yT, c);
    fill_triangle(r, xr - 1, yB - 2, xr - 1, yB + 2, xr + 3, yB, c);
}

} // namespace icons
