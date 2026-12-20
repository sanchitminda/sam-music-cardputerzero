#include "ui/views.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>

using namespace ui;

namespace {

constexpr float PI = 3.14159265f;

// Persistent motion state (one centerpiece visible at a time).
float    g_angle = 0.0f;   // rotation (radians)
float    g_speed = 0.0f;   // eased angular speed (0..1)
float    g_beat  = 0.0f;   // smoothed visualizer level (0..1)
uint32_t g_last  = 0;

void update_motion(const RenderCtx& ctx, bool playing) {
    const uint32_t now = ctx.anim_ms;
    float dt = g_last ? (now - g_last) / 1000.0f : 0.0f;
    if (dt > 0.2f) dt = 0.2f;   // clamp after a long pause between frames
    g_last = now;
    if (ctx.anim_level <= 0) { g_speed = 0.0f; g_beat = 0.0f; return; }

    const float target = playing ? 1.0f : 0.0f;
    g_speed += (target - g_speed) * std::min(1.0f, dt * 2.5f);  // ease in/out
    g_angle += g_speed * dt * PI;                               // ~0.5 rev/s
    if (g_angle > 2 * PI) g_angle = std::fmod(g_angle, 2 * PI);

    float lvl = 0.0f;
    for (int v : ctx.model.viz) lvl = std::max(lvl, (float)v);
    lvl /= 100.0f;
    g_beat += (lvl - g_beat) * std::min(1.0f, dt * 6.0f);
}

void ring(Framebuffer& r, int cx, int cy, int rad, Color c, int steps = 60) {
    if (rad <= 0) return;
    for (int i = 0; i < steps; ++i) {
        const float t = (float)i / steps * 2 * PI;
        r.put_pixel(cx + (int)(std::cos(t) * rad), cy + (int)(std::sin(t) * rad), c);
    }
}

// A translucent light wedge sweeping out from the centre (sense of rotation).
void shine(Framebuffer& r, int cx, int cy, int R, float a, Color c, uint8_t alpha) {
    Color g = c; g.a = alpha;
    const float w = 0.18f;
    const int x1 = cx + (int)(std::cos(a) * R);
    const int y1 = cy + (int)(std::sin(a) * R);
    const int x2 = cx + (int)(std::cos(a + w) * R);
    const int y2 = cy + (int)(std::sin(a + w) * R);
    fill_triangle(r, cx, cy, x1, y1, x2, y2, g);
}

void viz_bars(Framebuffer& r, const RenderCtx& ctx, int cx, int cy, int R) {
    const int n = 7;
    const int bw = (2 * R) / n;
    const int x0 = cx - (bw * n) / 2;
    const int base = cy + R;
    for (int i = 0; i < n; ++i) {
        float h;
        if ((int)ctx.model.viz.size() > i)
            h = ctx.model.viz[i] / 100.0f;
        else  // no data: gentle animated wave
            h = 0.5f + 0.4f * std::sin(ctx.anim_ms / 200.0f + i * 0.8f);
        if (ctx.anim_level <= 0) h = 0.4f;
        int bh = (int)(h * 2 * R);
        if (bh < 2) bh = 2;
        fill_round_rect(r, x0 + i * bw + 1, base - bh, bw - 2, bh, 2, ACCENT);
    }
}

} // namespace

void draw_centerpiece(const RenderCtx& ctx, int cx, int cy, int R) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const bool playing = (m.play == Model::Play::Playing);
    update_motion(ctx, playing);
    const float a = g_angle;
    const int vis = ctx.settings ? ((ctx.settings->now_playing % 5 + 5) % 5) : 0;

    // When album art is enabled and present, show the cover tile (with a subtle
    // rotating shine on Full) instead of a stylised visual.
    const Cover* cov = ctx.cover;
    if (ctx.settings && ctx.settings->show_art && cov && cov->w > 0) {
        fill_round_rect(r, cx - cov->w / 2 - 2, cy - cov->h / 2 - 2,
                        cov->w + 4, cov->h + 4, 6, SURFACE2);
        blit565(r, cov->px.data(), cov->w, cov->h, cx - cov->w / 2, cy - cov->h / 2);
        if (ctx.anim_level >= 2 && playing)
            shine(r, cx, cy, std::max(cov->w, cov->h) / 2, a, TEXT, 0x22);
        return;
    }

    switch (vis) {
        case 0: {  // Vinyl
            fill_circle(r, cx, cy, R, Color{0x12, 0x12, 0x17, 0xff});
            for (int gr = R - 3; gr > R * 0.5f; gr -= 3) ring(r, cx, cy, gr, SURFACE2);
            fill_circle(r, cx, cy, (int)(R * 0.46f), ACCENT);
            const int lr = (int)(R * 0.3f);          // rotating notch on the label
            r.put_pixel(cx + (int)(std::cos(a) * lr), cy + (int)(std::sin(a) * lr), TEXT);
            fill_circle(r, cx + (int)(std::cos(a) * lr), cy + (int)(std::sin(a) * lr), 2, BG);
            fill_circle(r, cx, cy, 2, BG);           // spindle hole
            if (ctx.anim_level >= 2) shine(r, cx, cy, R, a, TEXT, 0x30);
            break;
        }
        case 1: {  // CD
            fill_circle(r, cx, cy, R, SURFACE2);
            ring(r, cx, cy, R - 1, ACCENT);
            if (ctx.anim_level >= 1) {
                shine(r, cx, cy, R, a, ACCENT, 0x55);
                shine(r, cx, cy, R, a + PI, ACCENT2, 0x44);
            }
            fill_circle(r, cx, cy, (int)(R * 0.28f), BG);
            ring(r, cx, cy, (int)(R * 0.28f), ACCENT);
            break;
        }
        case 2: {  // Cassette
            const int bw = 2 * R, bh = (int)(1.4f * R);
            fill_round_rect(r, cx - R, cy - bh / 2, bw, bh, 4, SURFACE2);
            fill_rect(r, cx - R + 3, cy - bh / 2 + 3, bw - 6, 5, ACCENT2);
            const int hx = (int)(R * 0.45f), hr = (int)(R * 0.3f);
            for (int side = -1; side <= 1; side += 2) {
                const int hcx = cx + side * hx;
                fill_circle(r, hcx, cy + 2, hr, BG);
                ring(r, hcx, cy + 2, hr, MUTED);
                for (int k = 0; k < 3; ++k) {
                    const float sa = a + k * (2 * PI / 3);
                    draw_line(r, hcx, cy + 2,
                              hcx + (int)(std::cos(sa) * (hr - 2)),
                              cy + 2 + (int)(std::sin(sa) * (hr - 2)), ACCENT);
                }
            }
            break;
        }
        case 3: {  // Speaker (pulses with the beat)
            const float pulse = 0.72f + 0.26f * (ctx.anim_level > 0 ? g_beat : 0.3f);
            fill_circle(r, cx, cy, R, SURFACE2);
            ring(r, cx, cy, R - 1, MUTED);
            fill_circle(r, cx, cy, (int)(R * pulse), ACCENT);
            fill_circle(r, cx, cy, (int)(R * pulse * 0.6f), SURFACE);
            fill_circle(r, cx, cy, (int)(R * 0.18f), ACCENT2);
            break;
        }
        default: {  // Equalizer
            viz_bars(r, ctx, cx, cy, R);
            break;
        }
    }

    // Beat-reactive accent ring around the piece (Full only, while playing).
    if (ctx.anim_level >= 2 && playing && vis != 4) {
        Color g = ACCENT; g.a = (uint8_t)(0x30 + (int)(0x90 * g_beat));
        ring(r, cx, cy, R + 2, g);
        ring(r, cx, cy, R + 3, g);
    }
}
