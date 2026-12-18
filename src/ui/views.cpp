#include "ui/views.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>

using namespace ui;

namespace {

std::string fmt_time(long ms) {
    if (ms < 0) ms = 0;
    long s = ms / 1000;
    long m = s / 60;
    s %= 60;
    char b[16];
    std::snprintf(b, sizeof(b), "%ld:%02ld", m, s);
    return b;
}

// ---- icons (drawn centered in a ~22px box) ------------------------------
void icon_play(Framebuffer& r, int cx, int cy, Color c) {
    fill_triangle(r, cx - 6, cy - 8, cx - 6, cy + 8, cx + 8, cy, c);
}
void icon_pause(Framebuffer& r, int cx, int cy, Color c) {
    fill_rect(r, cx - 6, cy - 8, 4, 16, c);
    fill_rect(r, cx + 2, cy - 8, 4, 16, c);
}
void icon_next(Framebuffer& r, int cx, int cy, Color c) {
    fill_triangle(r, cx - 8, cy - 7, cx - 8, cy + 7, cx + 1, cy, c);
    fill_rect(r, cx + 3, cy - 7, 3, 14, c);
}
void icon_prev(Framebuffer& r, int cx, int cy, Color c) {
    fill_triangle(r, cx + 8, cy - 7, cx + 8, cy + 7, cx - 1, cy, c);
    fill_rect(r, cx - 6, cy - 7, 3, 14, c);
}
void icon_list(Framebuffer& r, int cx, int cy, Color c) {
    for (int i = -1; i <= 1; ++i)
        fill_rect(r, cx - 8, cy + i * 6 - 1, 16, 2, c);
}
void icon_repeat(Framebuffer& r, FontFace* f, int cx, int cy, Color c, int mode) {
    fill_circle(r, cx, cy, 8, c);
    fill_circle(r, cx, cy, 5, BG);
    fill_triangle(r, cx + 4, cy - 10, cx + 10, cy - 6, cx + 4, cy - 2, c);
    if (mode == 2 && f) draw_text(r, f, "1", cx, cy - 7, c, Align::Center);
}
void icon_shuffle(Framebuffer& r, int cx, int cy, Color c) {
    draw_line(r, cx - 8, cy - 5, cx + 8, cy + 5, c);
    draw_line(r, cx - 8, cy + 5, cx + 8, cy - 5, c);
    fill_triangle(r, cx + 4, cy - 8, cx + 9, cy - 5, cx + 4, cy - 2, c);
    fill_triangle(r, cx + 4, cy + 8, cx + 9, cy + 5, cx + 4, cy + 2, c);
}
void icon_menu(Framebuffer& r, int cx, int cy, Color c) {
    fill_circle(r, cx, cy, 7, c);
    fill_circle(r, cx, cy, 3, BG);
    fill_rect(r, cx - 1, cy - 11, 2, 4, c);
    fill_rect(r, cx - 1, cy + 7, 2, 4, c);
    fill_rect(r, cx - 11, cy - 1, 4, 2, c);
    fill_rect(r, cx + 7, cy - 1, 4, 2, c);
}

struct SoftKey { const char* kind; Color color; int repeat_mode; };

void draw_softbar(const RenderCtx& ctx, const SoftKey keys[5]) {
    Framebuffer& r = ctx.fb;
    fill_rect(r, 0, 136, SCREEN_W, SCREEN_H - 136, SURFACE);
    for (int i = 0; i < 5; ++i) {
        const int cx = SOFTKEY_CX[i];
        const SoftKey& k = keys[i];
        if (!k.kind) continue;
        const Color c = k.color;
        const std::string kind = k.kind;
        if (kind == "play")       icon_play(r, cx, SOFTKEY_Y, c);
        else if (kind == "pause") icon_pause(r, cx, SOFTKEY_Y, c);
        else if (kind == "next")  icon_next(r, cx, SOFTKEY_Y, c);
        else if (kind == "prev")  icon_prev(r, cx, SOFTKEY_Y, c);
        else if (kind == "list")  icon_list(r, cx, SOFTKEY_Y, c);
        else if (kind == "repeat")icon_repeat(r, ctx.fonts.small, cx, SOFTKEY_Y, c, k.repeat_mode);
        else if (kind == "shuffle") icon_shuffle(r, cx, SOFTKEY_Y, c);
        else if (kind == "menu")  icon_menu(r, cx, SOFTKEY_Y, c);
        fill_rect(r, cx - 1, 166, 2, 4, MUTED);  // tick pointing to the key
    }
}

int read_sys_int(const char* path, int def) {
    FILE* f = std::fopen(path, "r");
    if (!f) return def;
    int v = def;
    if (std::fscanf(f, "%d", &v) != 1) v = def;
    std::fclose(f);
    return v;
}

bool battery_charging() {
    FILE* f = std::fopen("/sys/class/power_supply/bq27220-0/status", "r");
    if (!f) return false;
    char b[32] = {0};
    if (!std::fgets(b, sizeof(b), f)) b[0] = 0;
    std::fclose(f);
    return std::strstr(b, "Charging") || std::strstr(b, "Full");
}

void icon_battery(Framebuffer& r, int x, int y, int pct, bool chg) {
    const int bw = 18, bh = 9;
    fill_round_rect(r, x, y, bw, bh, 2, MUTED);       // body outline
    fill_round_rect(r, x + 1, y + 1, bw - 2, bh - 2, 1, BG);
    fill_rect(r, x + bw, y + 3, 2, bh - 6, MUTED);    // + terminal nub
    int p = std::clamp(pct, 0, 100);
    int fw = (bw - 4) * p / 100;
    Color c = p <= 15 ? Color{0xff, 0x5c, 0x5c, 0xff}
            : p <= 35 ? Color{0xff, 0xcc, 0x55, 0xff}
                      : GOOD;
    if (fw > 0) fill_rect(r, x + 2, y + 2, fw, bh - 4, c);
    if (chg) {
        const int cx = x + bw / 2, cy = y + bh / 2;
        fill_triangle(r, cx + 1, y + 1, cx - 2, cy + 1, cx + 1, cy, BG);
        fill_triangle(r, cx - 1, y + bh - 1, cx + 2, cy - 1, cx - 1, cy, BG);
    }
}

void draw_status(const RenderCtx& ctx) {
    const Model& m = ctx.model;
    Framebuffer& r = ctx.fb;
    FontFace* sf = ctx.fonts.small;
    int x = SCREEN_W - 4;

    // Battery (BQ27220) at the far right.
    int pct = read_sys_int("/sys/class/power_supply/bq27220-0/capacity", -1);
    if (pct >= 0) {
        icon_battery(r, x - 18, 4, pct, battery_charging());
        x -= 18 + 4;
        char bb[8];
        std::snprintf(bb, sizeof(bb), "%d", pct);
        draw_text(r, sf, bb, x, 3, MUTED, Align::Right);
        x -= text_width(sf, bb) + 10;
    }

    // Volume.
    char vol[8];
    std::snprintf(vol, sizeof(vol), "%d", m.volume);
    const std::string vs = m.muted ? "mute" : (std::string("vol ") + vol);
    draw_text(r, sf, vs, x, 3, m.muted ? ACCENT2 : MUTED, Align::Right);
    x -= text_width(sf, vs) + 10;

    // Shuffle / repeat indicators as compact letters (no icon clutter).
    if (m.repeat != 0) {
        const char* rp = m.repeat == 2 ? "R1" : "R";
        draw_text(r, sf, rp, x, 3, ACCENT, Align::Right);
        x -= text_width(sf, rp) + 6;
    }
    if (m.shuffle) { draw_text(r, sf, "S", x, 3, ACCENT, Align::Right); x -= 10; }
}

void draw_visualizer(Framebuffer& r, const std::vector<int>& b, int x, int y, int w, int h) {
    if (b.empty()) return;
    const int n = (int)b.size();
    const int gap = 1;
    const int bw = std::max(1, (w - (n - 1) * gap) / n);
    const int total = n * bw + (n - 1) * gap;
    const int sx = x + (w - total) / 2;
    for (int i = 0; i < n; ++i) {
        const int lvl = std::clamp(b[i], 0, 100);
        const int bh = std::max(1, h * lvl / 100);
        const int bx = sx + i * (bw + gap);
        fill_rect(r, bx, y + h - bh, bw, bh, i % 2 ? ACCENT : ACCENT2);
    }
}

void render_now_playing(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const Fonts& f = ctx.fonts;

    draw_text(r, f.small, "NOW PLAYING", 10, 3, MUTED, Align::Left);
    draw_status(ctx);

    const int dcx = 44, dcy = 66;
    const Cover* cov = ctx.cover;
    if (ctx.settings && ctx.settings->show_art && cov && cov->w > 0) {
        // Album art in a framed square where the disc would be.
        const int box = 60;
        const int bx = dcx - box / 2, by = dcy - box / 2;
        fill_round_rect(r, bx - 2, by - 2, box + 4, box + 4, 6, SURFACE2);
        blit565(r, cov->px.data(), cov->w, cov->h,
                dcx - cov->w / 2, dcy - cov->h / 2);
    } else {
        fill_circle(r, dcx, dcy, 30, m.play == Model::Play::Playing ? ACCENT : SURFACE2);
        fill_circle(r, dcx, dcy, 24, SURFACE);
        fill_circle(r, dcx, dcy, 7, BG);
    }

    const int tx = 88;
    const int tw = SCREEN_W - tx - 12;
    const bool viz = ctx.settings && ctx.settings->visualizer && !m.viz.empty();
    if (m.index >= 0 && !m.title.empty()) {
        draw_text(r, f.title, fit_text(f.title, m.title, tw), tx, 40, TEXT, Align::Left);
        draw_text(r, f.subtitle, fit_text(f.subtitle, m.artist, tw), tx, 64, ACCENT, Align::Left);
        // Bars sit to the right of the disc (replacing the album line) so nothing overlaps.
        if (viz) draw_visualizer(r, m.viz, tx, 84, tw, 22);
        else if (!m.album.empty())
            draw_text(r, f.small, fit_text(f.small, m.album, tw), tx, 84, MUTED, Align::Left);
    } else {
        draw_text(r, f.subtitle, m.count > 0 ? "Press List to pick a song" : "No music found",
                  tx, 56, MUTED, Align::Left);
    }

    const int bx = 14, by = 112, bw = SCREEN_W - 28, bh = 6;
    fill_round_rect(r, bx, by, bw, bh, 3, TRACKBG);
    double frac = m.dur_ms > 0 ? (double)m.pos_ms / (double)m.dur_ms : 0.0;
    if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    const int fw = (int)(bw * frac);
    if (fw > 0) fill_round_rect(r, bx, by, fw, bh, 3, ACCENT);
    fill_circle(r, bx + fw, by + bh / 2, 5, TEXT);

    draw_text(r, f.mono, fmt_time(m.pos_ms), bx, by + 10, MUTED, Align::Left);
    draw_text(r, f.mono, fmt_time(m.dur_ms), bx + bw, by + 10, MUTED, Align::Right);

    const bool playing = m.play == Model::Play::Playing;
    SoftKey keys[5] = {
        {"prev", MUTED, 0},
        {playing ? "pause" : "play", ACCENT, 0},
        {"next", MUTED, 0},
        {"list", MUTED, 0},
        {"menu", MUTED, 0},
    };
    draw_softbar(ctx, keys);
}

void render_library(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const Fonts& f = ctx.fonts;

    char hdr[48];
    std::snprintf(hdr, sizeof(hdr), "LIBRARY  -  %d songs", m.count);
    draw_text(r, f.small, hdr, 10, 3, MUTED, Align::Left);
    draw_status(ctx);

    const int top = 20, rowh = 19, rows = library_visible_rows();
    for (int i = 0; i < rows; ++i) {
        const int idx = ctx.ui.scroll + i;
        if (idx < 0 || idx >= (int)m.tracks.size()) break;
        const int ry = top + i * rowh;
        const bool sel = (idx == ctx.ui.selected);
        const bool playing = (idx == m.index);
        if (sel) fill_round_rect(r, 6, ry, SCREEN_W - 12, rowh - 2, 4, SURFACE2);

        int tx = 12;
        if (playing) {
            fill_triangle(r, 12, ry + 5, 12, ry + rowh - 7, 18, ry + (rowh - 2) / 2,
                          m.play == Model::Play::Paused ? MUTED : ACCENT);
            tx = 24;
        }
        const std::string dur = fmt_time(m.tracks[idx].dur_ms);
        const int durw = text_width(f.mono, dur);
        const int titlew = SCREEN_W - 12 - tx - durw - 10;
        const Color tcol = playing ? ACCENT : TEXT;
        draw_text(r, f.list, fit_text(f.list, m.tracks[idx].title, titlew), tx, ry + 3, tcol, Align::Left);
        draw_text(r, f.mono, dur, SCREEN_W - 12, ry + 4, MUTED, Align::Right);
    }

    if (m.count > rows) {
        const int track_h = rows * rowh;
        const int th = std::max(12, track_h * rows / m.count);
        const int ty = 20 + (track_h - th) * ctx.ui.scroll / std::max(1, m.count - rows);
        fill_round_rect(r, SCREEN_W - 4, 20, 2, track_h, 1, SURFACE2);
        fill_round_rect(r, SCREEN_W - 4, ty, 2, th, 1, ACCENT);
    }

    const bool playing = m.play == Model::Play::Playing;
    SoftKey keys[5] = {
        {"prev", MUTED, 0},
        {playing ? "pause" : "play", ACCENT, 0},
        {"next", MUTED, 0},
        {"list", ACCENT, 0},
        {"menu", MUTED, 0},
    };
    draw_softbar(ctx, keys);
}

const char* kHelpLines[] = {
    "Enter / 8   play selected song",
    "Space / 5   play / pause",
    "4 / 6       previous / next track",
    "F / X       move up / down",
    "Z / C       seek -5s / +5s",
    "+ / -       volume up / down",
    "fn+A        mute",
    "r           repeat: off / all / one",
    "s           shuffle on / off",
    "7           play selected / library",
    "8           open settings menu",
    "i           show / hide this help",
    "Esc         back, or exit the app",
    "",
    "Tips:",
    "Music keeps playing after you exit.",
    "Split-screen shows the playlist and",
    "now-playing side by side.",
    "Turn the visualizer off in the menu",
    "to save battery.",
    "Cover art is read from each song's tags.",
    "",
    "About:",
    "SaM Music player",
    "Developer: Sanchit Minda",
    "sanchitminda@gmail.com",
    "github.com/sanchitminda",
};
const int kHelpCount = (int)(sizeof(kHelpLines) / sizeof(kHelpLines[0]));

void render_help(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    fill_round_rect(r, 10, 6, SCREEN_W - 20, SCREEN_H - 12, 8, SURFACE);
    draw_text(r, f.title, "Help", SCREEN_W / 2, 10, TEXT, Align::Center);

    const int rows = help_visible_rows();
    int start = ctx.ui.help_scroll;
    if (start > kHelpCount - rows) start = kHelpCount - rows;
    if (start < 0) start = 0;
    int y = 34;
    for (int i = 0; i < rows && start + i < kHelpCount; ++i) {
        draw_text(r, f.small, kHelpLines[start + i], 20, y, MUTED, Align::Left);
        y += 18;
    }
    // scroll hint
    if (kHelpCount > rows) {
        if (start > 0) draw_text(r, f.small, "^", SCREEN_W - 18, 32, ACCENT, Align::Center);
        if (start + rows < kHelpCount) draw_text(r, f.small, "v", SCREEN_W - 18, SCREEN_H - 26, ACCENT, Align::Center);
    }
    draw_text(r, f.small, "i/Esc close   F/X scroll", SCREEN_W / 2, SCREEN_H - 22, ACCENT, Align::Center);
}

void render_menu(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const Settings* s = ctx.settings;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    const int px = 40, pw = SCREEN_W - 80;
    fill_round_rect(r, px, 8, pw, SCREEN_H - 16, 8, SURFACE);
    draw_text(r, f.title, "Settings", SCREEN_W / 2, 12, TEXT, Align::Center);

    const char* labels[] = {"Layout", "Album art", "Visualizer", "Theme",
                            "Library folders", "Rescan library", "Help", "Close"};
    int tidx = s ? s->theme : 0;
    if (tidx < 0 || tidx >= THEME_COUNT) tidx = 0;
    const char* values[8] = {
        s && s->split_screen ? "Split" : "Single",
        s && s->show_art ? "On" : "Off",
        s && s->visualizer ? "On" : "Off",
        THEMES[tidx].name,
        "", "", "", "",
    };
    int y = 32;
    for (int i = 0; i < 8; ++i) {
        const bool sel = (i == ctx.ui.menu_cursor);
        if (sel) fill_round_rect(r, px + 6, y - 2, pw - 12, 16, 4, SURFACE2);
        draw_text(r, f.list, labels[i], px + 14, y, sel ? TEXT : MUTED, Align::Left);
        if (values[i][0]) draw_text(r, f.list, values[i], px + pw - 14, y, ACCENT, Align::Right);
        y += 16;
    }
    draw_text(r, f.small, "F/X move  Enter select  Esc close", SCREEN_W / 2, SCREEN_H - 20, MUTED, Align::Center);
}

void render_split(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const Fonts& f = ctx.fonts;

    draw_text(r, f.small, "SaM Music", 8, 3, MUTED, Align::Left);
    draw_status(ctx);

    const int divx = 150;
    draw_line(r, divx, 20, divx, 132, SURFACE2);

    // Left: playlist
    const int top = 22, rowh = 16, rows = split_visible_rows();
    for (int i = 0; i < rows; ++i) {
        const int idx = ctx.ui.scroll + i;
        if (idx < 0 || idx >= (int)m.tracks.size()) break;
        const int ry = top + i * rowh;
        const bool sel = (idx == ctx.ui.selected);
        const bool playing = (idx == m.index);
        if (sel) fill_round_rect(r, 2, ry - 1, divx - 8, rowh - 1, 3, SURFACE2);
        int tx = 6;
        if (playing) {
            fill_triangle(r, 5, ry + 2, 5, ry + rowh - 5, 10, ry + (rowh - 3) / 2,
                          m.play == Model::Play::Paused ? MUTED : ACCENT);
            tx = 14;
        }
        const Color tcol = playing ? ACCENT : TEXT;
        draw_text(r, f.small, fit_text(f.small, m.tracks[idx].title, divx - tx - 8),
                  tx, ry, tcol, Align::Left);
    }
    if ((int)m.tracks.size() > rows) {
        const int th = std::max(10, (rows * rowh) * rows / (int)m.tracks.size());
        const int ty = top + ((rows * rowh) - th) * ctx.ui.scroll / std::max(1, (int)m.tracks.size() - rows);
        fill_round_rect(r, divx - 4, top, 2, rows * rowh, 1, SURFACE2);
        fill_round_rect(r, divx - 4, ty, 2, th, 1, ACCENT);
    }

    // Right: now playing
    const int rx = divx + 8, rw = SCREEN_W - rx - 6;
    const int cxr = rx + rw / 2;
    const Cover* cov = ctx.cover;
    const bool art = ctx.settings && ctx.settings->show_art && cov && cov->w > 0;
    if (art) {
        fill_round_rect(r, cxr - 24, 22, 48, 48, 4, SURFACE2);
        blit565(r, cov->px.data(), cov->w, cov->h, cxr - cov->w / 2, 46 - cov->h / 2);
    } else {
        fill_circle(r, cxr, 46, 22, m.play == Model::Play::Playing ? ACCENT : SURFACE2);
        fill_circle(r, cxr, 46, 17, SURFACE);
        fill_circle(r, cxr, 46, 5, BG);
    }
    if (m.index >= 0 && !m.title.empty()) {
        draw_text(r, f.subtitle, fit_text(f.subtitle, m.title, rw), cxr, 72, TEXT, Align::Center);
        draw_text(r, f.small, fit_text(f.small, m.artist, rw), cxr, 88, ACCENT, Align::Center);
    } else {
        draw_text(r, f.small, m.count > 0 ? "Pick a song" : "No music", cxr, 80, MUTED, Align::Center);
    }
    if (ctx.settings && ctx.settings->visualizer && !m.viz.empty())
        draw_visualizer(r, m.viz, rx, 101, rw, 12);
    // progress
    const int bx = rx, by = 116, bw = rw, bh = 5;
    fill_round_rect(r, bx, by, bw, bh, 2, TRACKBG);
    double frac = m.dur_ms > 0 ? (double)m.pos_ms / (double)m.dur_ms : 0.0;
    if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    if (bw * frac > 0) fill_round_rect(r, bx, by, (int)(bw * frac), bh, 2, ACCENT);
    draw_text(r, f.mono, fmt_time(m.pos_ms), bx, by + 8, MUTED, Align::Left);
    draw_text(r, f.mono, fmt_time(m.dur_ms), bx + bw, by + 8, MUTED, Align::Right);

    const bool playing = m.play == Model::Play::Playing;
    SoftKey keys[5] = {
        {"prev", MUTED, 0},
        {playing ? "pause" : "play", ACCENT, 0},
        {"next", MUTED, 0},
        {"play", GOOD, 0},
        {"menu", MUTED, 0},
    };
    draw_softbar(ctx, keys);
}

void render_folders(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const Model& m = ctx.model;
    draw_text(r, f.small, "LIBRARY FOLDERS", 10, 4, MUTED, Align::Left);

    const int rows = folders_visible_rows();
    const int total = (int)m.folders.size() + 1;  // folders + "add" row
    int start = ctx.ui.folders_cursor - rows + 1;
    if (start < 0) start = 0;
    if (start > total - rows) start = std::max(0, total - rows);

    int y = 24;
    for (int i = 0; i < rows && start + i < total; ++i) {
        const int idx = start + i;
        const bool sel = (idx == ctx.ui.folders_cursor);
        if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 18, 4, SURFACE2);
        if (idx < (int)m.folders.size())
            draw_text(r, f.list, fit_text(f.list, m.folders[idx], SCREEN_W - 24), 12, y + 1,
                      sel ? TEXT : MUTED, Align::Left);
        else
            draw_text(r, f.list, "+ Add folder", 12, y + 1, sel ? GOOD : ACCENT, Align::Left);
        y += 19;
    }
    draw_text(r, f.small, "Enter add/open   d remove   Esc back", SCREEN_W / 2, SCREEN_H - 16, MUTED, Align::Center);
}

void render_browser(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const UiState& u = ctx.ui;
    draw_text(r, f.small, fit_text(f.small, u.browser_path.empty() ? "/" : u.browser_path, SCREEN_W - 16),
              8, 4, ACCENT, Align::Left);

    const int rows = browser_visible_rows();
    const int total = (int)u.browser_entries.size() + 2;  // 0=up, 1=add, 2..=dirs
    int y = 22;
    for (int i = 0; i < rows; ++i) {
        const int idx = u.browser_scroll + i;
        if (idx >= total) break;
        const bool sel = (idx == u.browser_cursor);
        if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 17, 4, SURFACE2);
        std::string label;
        Color col = sel ? TEXT : MUTED;
        if (idx == 0) label = ".. (up)";
        else if (idx == 1) { label = "[+ Add this folder]"; col = sel ? GOOD : ACCENT; }
        else label = "/ " + u.browser_entries[idx - 2];
        draw_text(r, f.list, fit_text(f.list, label, SCREEN_W - 20), 12, y, col, Align::Left);
        y += 17;
    }
    draw_text(r, f.small, "Enter open/add   Esc cancel", SCREEN_W / 2, SCREEN_H - 16, MUTED, Align::Center);
}

}  // namespace

int library_visible_rows() { return 6; }
int split_visible_rows() { return 7; }
int menu_item_count() { return 8; }
int help_line_count() { return kHelpCount; }
int help_visible_rows() { return 6; }
int folders_visible_rows() { return 6; }
int browser_visible_rows() { return 7; }

void render(const RenderCtx& ctx) {
    fill_rect(ctx.fb, 0, 0, SCREEN_W, SCREEN_H, BG);
    if (ctx.ui.browser) { render_browser(ctx); return; }
    if (ctx.ui.folders) { render_folders(ctx); return; }

    const bool split = ctx.settings && ctx.settings->split_screen;
    if (split) render_split(ctx);
    else if (ctx.ui.view == View::Library) render_library(ctx);
    else render_now_playing(ctx);

    if (ctx.ui.menu) render_menu(ctx);
    else if (ctx.ui.help) render_help(ctx);
}

