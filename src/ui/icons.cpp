#include "ui/icons.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>

using namespace ui;

// Player-button icons in 5 styles. Each style has its own glyph treatment AND
// its own "button" frame, and the play/pause button is always the most
// prominent one. Everything is drawn with the anti-aliased primitives.
//
//   0 Soft      rounded filled glyphs; play/pause in a filled accent disc
//   1 Modern    crisp filled glyphs inside thin outline circles
//   2 Techno    angular glyphs inside neon hexagons, with a glow
//   3 Soothing  thin line-art glyphs, no frames (play/pause: thin ring)
//   4 Sharp     bold glyphs on square tiles; play/pause tile is filled

namespace {

constexpr float PI = 3.14159265f;
int g_set = 0;

enum Set { SOFT = 0, MODERN, TECHNO, SOOTHING, SHARP };

// ---- drawing helpers -------------------------------------------------------

void line_t(Framebuffer& r, float x0, float y0, float x1, float y1, Color c, int t) {
    // Thick line as parallel anti-aliased lines.
    const float dx = x1 - x0, dy = y1 - y0;
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 0.01f) { fill_circle(r, (int)x0, (int)y0, t / 2, c); return; }
    const float nx = -dy / len, ny = dx / len;
    for (int i = 0; i < t; ++i) {
        const float o = i - (t - 1) / 2.0f;
        draw_line(r, (int)std::lround(x0 + nx * o), (int)std::lround(y0 + ny * o),
                     (int)std::lround(x1 + nx * o), (int)std::lround(y1 + ny * o), c);
    }
}

// Arc from angle a0 to a1 (radians, clockwise on screen) as a polyline.
void arc(Framebuffer& r, int cx, int cy, float rad, float a0, float a1, Color c, int t) {
    const int steps = std::max(8, (int)(std::fabs(a1 - a0) * rad / 2.0f));
    float px = cx + std::cos(a0) * rad, py = cy + std::sin(a0) * rad;
    for (int i = 1; i <= steps; ++i) {
        const float a = a0 + (a1 - a0) * i / steps;
        const float x = cx + std::cos(a) * rad, y = cy + std::sin(a) * rad;
        line_t(r, px, py, x, y, c, t);
        px = x; py = y;
    }
}

void ring(Framebuffer& r, int cx, int cy, float rad, Color c, int t) { arc(r, cx, cy, rad, 0, 2 * PI, c, t); }

void hexagon(Framebuffer& r, int cx, int cy, float rad, Color c, int t) {
    for (int k = 0; k < 6; ++k) {
        const float a0 = PI / 6 + k * PI / 3, a1 = a0 + PI / 3;
        line_t(r, cx + std::cos(a0) * rad, cy + std::sin(a0) * rad,
                  cx + std::cos(a1) * rad, cy + std::sin(a1) * rad, c, t);
    }
}

void triangle_outline(Framebuffer& r, float x1, float y1, float x2, float y2, float x3, float y3,
                      Color c, int t) {
    line_t(r, x1, y1, x2, y2, c, t);
    line_t(r, x2, y2, x3, y3, c, t);
    line_t(r, x3, y3, x1, y1, c, t);
}

void rect_outline(Framebuffer& r, int x, int y, int w, int h, Color c, int t) {
    line_t(r, x, y, x + w, y, c, t);
    line_t(r, x + w, y, x + w, y + h, c, t);
    line_t(r, x + w, y + h, x, y + h, c, t);
    line_t(r, x, y + h, x, y, c, t);
}

Color with_alpha(Color c, uint8_t a) { c.a = (uint8_t)(c.a * a / 255); return c; }

// ---- button frames ---------------------------------------------------------

// Draws the set's frame for a button; returns the colour to draw the glyph in.
// A translucent `c` means the drop-shadow pass: only the silhouette is drawn.
Color frame(Framebuffer& r, int cx, int cy, Color c, bool primary) {
    const bool shadow = c.a < 255;
    switch (g_set) {
        case SOFT:
            if (primary) { fill_circle(r, cx, cy, 13, c); return shadow ? c : BG; }
            return c;
        case MODERN:
            ring(r, cx, cy, primary ? 13.0f : 12.0f, primary ? c : with_alpha(c, 0x90), primary ? 2 : 1);
            return c;
        case TECHNO:
            if (!shadow) fill_circle(r, cx, cy, 12, with_alpha(ACCENT2, primary ? 0x40 : 0x22));
            hexagon(r, cx, cy, 13.0f, shadow ? c : (primary ? ACCENT2 : with_alpha(ACCENT2, 0xb0)), 1);
            return c;
        case SOOTHING:
            if (primary) ring(r, cx, cy, 13.0f, with_alpha(c, 0xa0), 1);
            return c;
        default:  // SHARP
            if (primary) { fill_round_rect(r, cx - 13, cy - 12, 26, 24, 3, c); return shadow ? c : BG; }
            fill_round_rect(r, cx - 12, cy - 11, 24, 22, 3, shadow ? c : SURFACE2);
            return c;
    }
}

// ---- glyphs (centred at cx,cy, ~16 px tall) -------------------------------

void g_play(Framebuffer& r, int cx, int cy, Color c) {
    const float x = cx - 4, w = 11, h = 7;  // optical centring: shift left
    switch (g_set) {
        case SOFT:
            fill_triangle(r, (int)x, cy - (int)h, (int)x, cy + (int)h, (int)(x + w), cy, c);
            fill_circle(r, (int)x + 1, cy - (int)h + 2, 2, c);        // rounded corners
            fill_circle(r, (int)x + 1, cy + (int)h - 2, 2, c);
            fill_circle(r, (int)(x + w) - 2, cy, 2, c);
            break;
        case SOOTHING:
            triangle_outline(r, x, cy - h, x, cy + h, x + w, cy, c, 1);
            break;
        case TECHNO:   // notched, angular
            fill_triangle(r, (int)x, cy - (int)h, (int)x, cy + (int)h, (int)(x + w), cy, c);
            if (c.a == 255) fill_triangle(r, (int)x - 1, cy - 2, (int)x - 1, cy + 2, (int)x + 2, cy, BG);
            break;
        case SHARP:
            fill_triangle(r, (int)x - 1, cy - (int)h - 1, (int)x - 1, cy + (int)h + 1, (int)(x + w) + 2, cy, c);
            break;
        default:
            fill_triangle(r, (int)x, cy - (int)h, (int)x, cy + (int)h, (int)(x + w), cy, c);
    }
}

void g_pause(Framebuffer& r, int cx, int cy, Color c) {
    const int bw = g_set == SHARP ? 5 : g_set == SOOTHING ? 4 : 4, bh = 14, gap = 3;
    const int x1 = cx - gap - bw + 1, x2 = cx + gap - 1, y = cy - bh / 2;
    if (g_set == SOOTHING) {
        rect_outline(r, x1, y, bw - 1, bh, c, 1);
        rect_outline(r, x2, y, bw - 1, bh, c, 1);
        return;
    }
    const int rr = g_set == SOFT ? 2 : g_set == MODERN ? 1 : 0;
    fill_round_rect(r, x1, y, bw, bh, rr, c);
    fill_round_rect(r, x2, y, bw, bh, rr, c);
}

// Skip glyph: triangle + bar, mirrored for previous.
void g_skip(Framebuffer& r, int cx, int cy, Color c, int dir) {
    const float tw = 8, th = 6;
    const float tx = cx - dir * 4;                     // triangle base x
    const float tip = tx + dir * tw;
    const int barx = (int)tip + (dir > 0 ? 0 : -2);
    switch (g_set) {
        case SOOTHING:
            triangle_outline(r, tx, cy - th, tx, cy + th, tip, cy, c, 1);
            line_t(r, tip + dir * 1.5f, cy - th, tip + dir * 1.5f, cy + th, c, 1);
            return;
        case SOFT:
            fill_triangle(r, (int)tx, cy - (int)th, (int)tx, cy + (int)th, (int)tip, cy, c);
            fill_circle(r, (int)tx, cy - (int)th + 1, 1, c);
            fill_circle(r, (int)tx, cy + (int)th - 1, 1, c);
            fill_round_rect(r, barx, cy - (int)th, 3, (int)th * 2, 1, c);
            return;
        case TECHNO:   // double chevron
            fill_triangle(r, (int)tx - dir * 2, cy - (int)th, (int)tx - dir * 2, cy + (int)th, (int)tip - dir * 3, cy, c);
            fill_triangle(r, (int)tx + dir * 2, cy - (int)th, (int)tx + dir * 2, cy + (int)th, (int)tip + dir, cy, c);
            fill_rect(r, barx + dir, cy - (int)th, 2, (int)th * 2, c);
            return;
        default:
            fill_triangle(r, (int)tx, cy - (int)th, (int)tx, cy + (int)th, (int)tip, cy, c);
            fill_rect(r, barx, cy - (int)th, g_set == SHARP ? 3 : 2, (int)th * 2, c);
    }
}

void g_list(Framebuffer& r, int cx, int cy, Color c) {
    for (int i = -1; i <= 1; ++i) {
        const int y = cy + i * 5;
        if (g_set == SOOTHING) {
            fill_circle(r, cx - 6, y, 1, c);
            line_t(r, cx - 2, y, cx + 7, y, c, 1);
        } else {
            const int t = g_set == SHARP ? 3 : 2;
            if (g_set == SOFT) fill_circle(r, cx - 6, y, 2, c);
            else fill_rect(r, cx - 7, y - t / 2, t, t, c);
            fill_round_rect(r, cx - 2, y - t / 2, 10, t, g_set == SOFT ? 1 : 0, c);
        }
    }
}

void g_menu(Framebuffer& r, int cx, int cy, Color c) {
    // Cog: teeth + ring + hub.
    const int teeth = g_set == TECHNO ? 6 : 8;
    const float tr = g_set == SHARP ? 2.5f : 2.0f;
    for (int k = 0; k < teeth; ++k) {
        const float a = k * 2 * PI / teeth;
        if (g_set == SOOTHING)
            line_t(r, cx + std::cos(a) * 6, cy + std::sin(a) * 6, cx + std::cos(a) * 9, cy + std::sin(a) * 9, c, 1);
        else
            fill_circle(r, cx + (int)std::lround(std::cos(a) * 7.5f), cy + (int)std::lround(std::sin(a) * 7.5f), (int)tr, c);
    }
    if (g_set == SOOTHING) { ring(r, cx, cy, 5.5f, c, 1); ring(r, cx, cy, 2.0f, c, 1); return; }
    fill_circle(r, cx, cy, 6, c);
    if (c.a == 255) fill_circle(r, cx, cy, 3, BG);
}

// Loop arrow; mode 2 adds a "1".
void g_repeat(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    const int t = g_set == SOOTHING ? 1 : g_set == SHARP ? 3 : 2;
    const float rad = 6.5f;
    arc(r, cx, cy, rad, PI * 0.15f, PI * 1.85f, c, t);
    // Arrowhead at the arc end (pointing clockwise).
    const float a = PI * 1.85f;
    const float ex = cx + std::cos(a) * rad, ey = cy + std::sin(a) * rad;
    fill_triangle(r, (int)ex - 3, (int)ey - 4, (int)ex + 4, (int)ey - 1, (int)ex - 2, (int)ey + 3, c);
    if (mode == 2 && f) draw_text(r, f, "1", cx, cy - 6, c, Align::Center);
}

void g_shuffle(Framebuffer& r, int cx, int cy, Color c) {
    const int t = g_set == SOOTHING ? 1 : g_set == SHARP ? 3 : 2;
    const int yT = cy - 5, yB = cy + 5;
    const int xl = cx - 9, xa = cx - 4, xb = cx + 3, xr = cx + 6;
    line_t(r, xl, yT, xa, yT, c, t); line_t(r, xa, yT, xb, yB, c, t); line_t(r, xb, yB, xr, yB, c, t);
    line_t(r, xl, yB, xa, yB, c, t); line_t(r, xa, yB, xb, yT, c, t); line_t(r, xb, yT, xr, yT, c, t);
    fill_triangle(r, xr - 1, yT - 4, xr - 1, yT + 4, xr + 5, yT, c);
    fill_triangle(r, xr - 1, yB - 4, xr - 1, yB + 4, xr + 5, yB, c);
}

} // namespace

namespace icons {

void set(int idx) { if (idx < 0) idx = 0; if (idx > 4) idx = 4; g_set = idx; }
int  get() { return g_set; }

void play(Framebuffer& r, int cx, int cy, Color c)  { g_play(r, cx, cy, frame(r, cx, cy, c, true)); }
void pause(Framebuffer& r, int cx, int cy, Color c) { g_pause(r, cx, cy, frame(r, cx, cy, c, true)); }
void next(Framebuffer& r, int cx, int cy, Color c)  { g_skip(r, cx, cy, frame(r, cx, cy, c, false), +1); }
void prev(Framebuffer& r, int cx, int cy, Color c)  { g_skip(r, cx, cy, frame(r, cx, cy, c, false), -1); }
void list(Framebuffer& r, int cx, int cy, Color c)  { g_list(r, cx, cy, frame(r, cx, cy, c, false)); }
void menu(Framebuffer& r, int cx, int cy, Color c)  { g_menu(r, cx, cy, frame(r, cx, cy, c, false)); }
void repeat(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    g_repeat(r, f, cx, cy, frame(r, cx, cy, c, false), mode);
}
void shuffle(Framebuffer& r, int cx, int cy, Color c) { g_shuffle(r, cx, cy, frame(r, cx, cy, c, false)); }

// Status-bar sizes (~11 px), no frames.
void repeat_sm(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    arc(r, cx, cy, 4.0f, PI * 0.15f, PI * 1.85f, c, 1);
    const float a = PI * 1.85f;
    const float ex = cx + std::cos(a) * 4.0f, ey = cy + std::sin(a) * 4.0f;
    fill_triangle(r, (int)ex - 2, (int)ey - 3, (int)ex + 3, (int)ey - 1, (int)ex - 1, (int)ey + 2, c);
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
