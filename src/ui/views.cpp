#include "ui/views.hpp"
#include "ui/icons.hpp"
#include "ui/qr_github.h"
#include "ui/settings_pages.hpp"
#include "ui/theme.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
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

// Left-aligned text that character-scrolls when it is wider than `w` (safe:
// always stays within [x, x+w], no pixel clipping needed).
void draw_marquee(const RenderCtx& ctx, FontFace* f, const std::string& s,
                  int x, int y, int w, Color col) {
    if (text_width(f, s) <= w || s.empty()) {
        draw_text(ctx.fb, f, fit_text(f, s, w), x, y, col, Align::Left);
        return;
    }
    const int n = (int)s.size();
    int start = 0;
    if (ctx.anim_level > 0) {
        const uint32_t step = 350, hold = 1600;
        const uint32_t cycle = ctx.anim_ms % (uint32_t)(n * step + hold * 2);
        if (cycle > hold) start = (int)((cycle - hold) / step);
        if (start > n - 1) start = n - 1;
    }
    draw_text(ctx.fb, f, fit_text(f, s.substr(start), w), x, y, col, Align::Left);
}

// ---- settings controls --------------------------------------------------
// A pill on/off switch whose right edge sits at `rxEdge`, centred on `cy`.
void draw_switch(Framebuffer& r, int rxEdge, int cy, bool on) {
    const int w = 24, h = 12;
    const int x = rxEdge - w, y = cy - h / 2;
    fill_round_rect(r, x, y, w, h, h / 2, on ? ACCENT : SURFACE2);
    const int kr = h / 2 - 1;
    const int kx = on ? (x + w - kr - 2) : (x + kr + 2);
    fill_circle(r, kx, cy, kr, on ? BG : MUTED);
}

void arrow_left(Framebuffer& r, int x, int cy, Color c) {
    fill_triangle(r, x + 4, cy - 4, x + 4, cy + 4, x, cy, c);
}
void arrow_right(Framebuffer& r, int x, int cy, Color c) {
    fill_triangle(r, x - 4, cy - 4, x - 4, cy + 4, x, cy, c);
}

// Value flanked by ‹ › arrows, right edge at `rxEdge`.
void draw_value_arrows(Framebuffer& r, FontFace* f, const std::string& val,
                       int rxEdge, int y, int cy, bool sel) {
    const Color ac = sel ? ACCENT : MUTED;
    arrow_right(r, rxEdge, cy, ac);
    const int vx = rxEdge - 9;
    draw_text(r, f, val, vx, y, ACCENT, Align::Right);
    const int lx = vx - text_width(f, val) - 5;
    arrow_left(r, lx - 4, cy, ac);
}


void draw_progress(const RenderCtx& ctx, int bx, int by, int bw, int bh) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const bool playing = (m.play == Model::Play::Playing);
    fill_round_rect(r, bx, by, bw, bh, bh / 2, TRACKBG);
    double frac = m.dur_ms > 0 ? (double)m.pos_ms / (double)m.dur_ms : 0.0;
    if (frac < 0) frac = 0; if (frac > 1) frac = 1;
    const int fw = (int)(bw * frac);
    if (fw > 0) fill_round_rect(r, bx, by, fw, bh, bh / 2, ACCENT);

    if (ctx.anim_level >= 2 && playing && fw > 6) {
        const int sx = bx + (int)((ctx.anim_ms / 6) % (uint32_t)fw);
        Color sh = ACCENT2; sh.a = 0x99;
        fill_rect(r, sx, by, 3, bh, sh);
    }
    int pr = 5;
    if (ctx.anim_level > 0 && playing) {
        pr = 5 + (int)(1.5f * (1.0f + std::sin(ctx.anim_ms / 160.0f)));
        Color glow = ACCENT; glow.a = 0x66;
        fill_circle(r, bx + fw, by + bh / 2, pr + 3, glow);
    }
    fill_circle(r, bx + fw, by + bh / 2, pr, TEXT);
}

// ---- soft-key bar -------------------------------------------------------
struct SoftKey { const char* kind; Color color; int repeat_mode; };

void draw_key_icon(const RenderCtx& ctx, const std::string& kind, int cx, int cy,
                   Color c, int rep) {
    Framebuffer& r = ctx.fb;
    if (kind == "play")         icons::play(r, cx, cy, c);
    else if (kind == "pause")   icons::pause(r, cx, cy, c);
    else if (kind == "next")    icons::next(r, cx, cy, c);
    else if (kind == "prev")    icons::prev(r, cx, cy, c);
    else if (kind == "list")    icons::list(r, cx, cy, c);
    else if (kind == "repeat")  icons::repeat(r, ctx.fonts.small, cx, cy, c, rep);
    else if (kind == "shuffle") icons::shuffle(r, cx, cy, c);
    else if (kind == "menu")    icons::menu(r, cx, cy, c);
}

void draw_softbar(const RenderCtx& ctx, const SoftKey keys[5]) {
    Framebuffer& r = ctx.fb;
    fill_rect(r, 0, 136, SCREEN_W, SCREEN_H - 136, SURFACE);
    for (int i = 0; i < 5; ++i) {
        const int cx = SOFTKEY_CX[i];
        const SoftKey& k = keys[i];
        if (!k.kind) continue;
        const std::string kind = k.kind;

        // Click animation: a brief accent flash + 1px lift when this key was pressed.
        int lift = 0;
        const uint32_t dt = ctx.anim_ms - ctx.ui.press_ms;
        if (ctx.anim_level > 0 && ctx.ui.press_key == i && dt < 180) {
            const float p = 1.0f - dt / 180.0f;   // 1 -> 0
            Color hl = ACCENT; hl.a = (uint8_t)(0x66 * p);
            fill_circle(r, cx, SOFTKEY_Y, 15, hl);
            lift = (int)(2 * p);
        }
        const int cy = SOFTKEY_Y - lift;
        draw_key_icon(ctx, kind, cx + 1, cy + 2, Color{0, 0, 0, 0x60}, k.repeat_mode);  // shadow
        draw_key_icon(ctx, kind, cx, cy, k.color, k.repeat_mode);                        // icon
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

    // Shuffle / repeat shown as icons.
    if (m.repeat != 0) {
        icons::repeat_sm(r, sf, x - 6, 8, ACCENT, m.repeat);
        x -= 12 + 6;
    }
    if (m.shuffle) {
        icons::shuffle_sm(r, x - 6, 8, ACCENT);
        x -= 12 + 6;
    }
    if (m.buffering) {   // network stream connecting or refilling: small spinner
        const float a0 = (ctx.anim_ms % 900) / 900.0f * 6.2832f;
        for (int k = 0; k < 6; ++k) {
            const float a = a0 + k * 1.0472f;
            Color c = ACCENT2; c.a = (uint8_t)(0xff - k * 0x26);
            fill_circle(r, x - 7 + (int)(std::cos(a) * 4), 8 + (int)(std::sin(a) * 4), 1, c);
        }
    }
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
    draw_centerpiece(ctx, dcx, dcy, 30);

    const int tx = 88;
    const int tw = SCREEN_W - tx - 12;
    const bool viz = ctx.settings && ctx.settings->visualizer && !m.viz.empty();
    if (m.index >= 0 && !m.title.empty()) {
        draw_marquee(ctx, f.title, m.title, tx, 40, tw, TEXT);
        draw_marquee(ctx, f.subtitle, m.artist, tx, 64, tw, ACCENT);
        // Bars sit to the right of the disc (replacing the album line) so nothing overlaps.
        if (viz) draw_visualizer(r, m.viz, tx, 84, tw, 22);
        else if (!m.album.empty())
            draw_text(r, f.small, fit_text(f.small, m.album, tw), tx, 84, MUTED, Align::Left);
    } else {
        draw_text(r, f.subtitle, m.count > 0 ? "Press List to pick a song" : "No music found",
                  tx, 56, MUTED, Align::Left);
    }

    const int bx = 14, by = 112, bw = SCREEN_W - 28, bh = 6;
    draw_progress(ctx, bx, by, bw, bh);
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

// "LIBRARY - 120 songs" or "ALBUM: Abbey Road - 17 songs".
std::string list_header(const Model& m) {
    char n[32];
    const SourceItem* src = m.active_source();
    const bool radio = src && src->type == "radio";
    std::snprintf(n, sizeof(n), radio ? "%d stations" : "%d songs", m.list_size());
    if (m.queue.empty()) {
        if (radio) return std::string("INTERNET RADIO  -  ") + n;
        if (src && src->type != "local") return src->name + "  -  " + n;
        return std::string("LIBRARY  -  ") + n;
    }
    std::string kind = m.queue_kind;
    for (char& c : kind) c = (char)std::toupper((unsigned char)c);
    return kind + ": " + m.queue_name + "  -  " + n;
}

void render_library(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const Fonts& f = ctx.fonts;

    draw_text(r, f.small, fit_text(f.small, list_header(m), 200), 10, 3, MUTED, Align::Left);
    draw_status(ctx);

    const int total = m.list_size();
    const int top = 20, rowh = 19, rows = library_visible_rows();
    for (int i = 0; i < rows; ++i) {
        const int pos = ctx.ui.scroll + i;
        const int idx = m.list_at(pos);
        if (idx < 0) break;
        const int ry = top + i * rowh;
        const bool sel = (pos == ctx.ui.selected);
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

    if (total > rows) {
        const int track_h = rows * rowh;
        const int th = std::max(12, track_h * rows / total);
        const int ty = 20 + (track_h - th) * ctx.ui.scroll / std::max(1, total - rows);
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
    "#Getting around",
    "F / X        move up / down",
    "Z / C        seek -5s / +5s in the player",
    "Enter        play / choose",
    "Esc          back one screen (exit app)",
    "8            open the Menu",
    "fn+H         open this Help",
    "In Help: F/X scroll a line,",
    "  Z/C or PgUp/PgDn jump a section",
    "",
    "#Playback",
    "Space / 5    play / pause",
    "fn+Q         play/pause from any app",
    "4 / 6        previous / next song",
    "+ / -        volume up / down",
    "fn+A         mute / unmute",
    "r            repeat: off, all, one",
    "s            shuffle on / off",
    "Music keeps playing after you exit.",
    "",
    "#Song list",
    "7            show the song list",
    "             (split layout: play it)",
    "F / X        move, Enter plays",
    "The list shows only the songs of",
    "what you picked in Browse library.",
    "",
    "#Browse library",
    "Menu > Browse library, then:",
    "All songs    whole library (default)",
    "Albums       play one album",
    "Artists      play one artist",
    "Folders      play one folder",
    "Playlists    play a playlist",
    "A green dot marks the active one.",
    "",
    "#Search & Up next",
    "/            search (or Menu > Search)",
    "  type words from a title, artist",
    "  or album, Enter goes to results",
    "  Enter plays, q queues, a playlist",
    "q            add song to Up next",
    "Up next plays before the rest of",
    "the album/playlist you're in.",
    "Menu > Queue: Enter play now,",
    "  Z/C move, d remove, Clear queue",
    "",
    "#Playlists",
    "a            add song to a playlist",
    "             (or Menu > Add to playlist)",
    "  pick one, or + New playlist:",
    "  type a name, Enter saves",
    "d            remove song from the",
    "             playlist that's playing",
    "In Browse > Playlists: d twice",
    "  deletes the playlist",
    "Saved as .m3u in Music/Playlists",
    "",
    "#Sources",
    "Menu > Sources picks where music",
    "comes from; Enter switches. The",
    "active source is used next start.",
    "This device   your music folders",
    "Internet radio  live stations",
    "Navidrome / Jellyfin  your server:",
    "  + Add music server, then fill in",
    "  the address, username, password",
    "  (Shift for capitals / symbols)",
    "On a server: t test, r sync,",
    "  d twice removes it",
    "The spinner at the top right means",
    "a stream is buffering.",
    "",
    "#Settings",
    "Menu > Settings has pages:",
    "Playback     resume last song, position,",
    "             shuffle/repeat, volume and",
    "             seek steps, sleep timer,",
    "             unplug + headset button",
    "Display      layout, album art,",
    "             visualizer, appearance",
    "Library      folders, rescan",
    "Web streamer phone remote (below)",
    "",
    "#Web streamer",
    "Turn on: Menu > Settings.",
    "Open the address it shows on a",
    "phone on the same Wi-Fi to stream",
    "songs, control the player, and",
    "upload music.",
    "",
    "#Headset",
    "Unplugging pauses the music.",
    "Headset button: press once to",
    "play/pause, twice for next,",
    "three times for previous.",
    "",
    "#Tips",
    "Turn off animations and the",
    "visualizer to save battery.",
    "Credits: Menu > About.",
};
const int kHelpCount = (int)(sizeof(kHelpLines) / sizeof(kHelpLines[0]));

bool help_is_heading(int i) { return kHelpLines[i][0] == '#'; }

// Soft drop shadow behind a pop-up panel (alpha-blended, offset down-right).
void panel_shadow(Framebuffer& r, int x, int y, int w, int h, int rad) {
    Color s1 = {0, 0, 0, 0x22};
    Color s2 = {0, 0, 0, 0x3a};
    fill_round_rect(r, x - 2, y + 6, w + 6, h + 6, rad + 3, s1);
    fill_round_rect(r, x + 4, y + 5, w, h, rad, s2);
}

void render_help(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    panel_shadow(r, 10, 6, SCREEN_W - 20, SCREEN_H - 12, 8);
    fill_round_rect(r, 10, 6, SCREEN_W - 20, SCREEN_H - 12, 8, SURFACE);
    draw_text(r, f.title, "Help", 20, 9, TEXT, Align::Left);

    const int rows = help_visible_rows();
    int start = ctx.ui.help_scroll;
    if (start > kHelpCount - rows) start = kHelpCount - rows;
    if (start < 0) start = 0;

    // Current section ("Playlists 5/9") = last heading at or above the top row.
    int sections = 0, cur = 0;
    const char* cur_name = "";
    for (int i = 0; i < kHelpCount; ++i) {
        if (!help_is_heading(i)) continue;
        ++sections;
        if (i <= start || cur == 0) { cur = sections; cur_name = kHelpLines[i] + 1; }
    }
    char sec[64];
    std::snprintf(sec, sizeof(sec), "%s  %d/%d", cur_name, cur, sections);
    draw_text(r, f.small, sec, SCREEN_W - 22, 13, MUTED, Align::Right);

    const int rowh = 15;
    int y = 32;
    for (int i = 0; i < rows && start + i < kHelpCount; ++i) {
        const int li = start + i;
        if (help_is_heading(li)) {
            fill_rect(r, 18, y + 3, 3, rowh - 6, ACCENT);   // accent bar
            draw_text(r, f.list, kHelpLines[li] + 1, 26, y - 1, ACCENT, Align::Left);
            const int tw = text_width(f.list, kHelpLines[li] + 1);
            draw_line(r, 32 + tw, y + rowh / 2, SCREEN_W - 26, y + rowh / 2, SURFACE2);
        } else {
            draw_text(r, f.small, kHelpLines[li], 20, y, TEXT, Align::Left);
        }
        y += rowh;
    }

    // Scrollbar on the right edge.
    if (kHelpCount > rows) {
        const int tx = SCREEN_W - 16, ty = 32, th = rows * rowh;
        fill_round_rect(r, tx, ty, 3, th, 1, SURFACE2);
        const int bh = std::max(8, th * rows / kHelpCount);
        const int by = ty + (th - bh) * start / (kHelpCount - rows);
        fill_round_rect(r, tx, by, 3, bh, 1, ACCENT);
    }
    draw_text(r, f.small, "F/X scroll    Z/C section    Esc close",
              SCREEN_W / 2, SCREEN_H - 21, MUTED, Align::Center);
}

// Draw the baked GitHub QR (dark modules on white, with a quiet zone) at scale.
void draw_qr(Framebuffer& r, int x, int y, int scale) {
    const int N = QR_GITHUB_N, q = 2;
    const int side = (N + 2 * q) * scale;
    fill_rect(r, x, y, side, side, Color{0xff, 0xff, 0xff, 0xff});
    for (int row = 0; row < N; ++row)
        for (int col = 0; col < N; ++col)
            if (QR_GITHUB[row * N + col])
                fill_rect(r, x + (col + q) * scale, y + (row + q) * scale, scale, scale,
                          Color{0x00, 0x00, 0x00, 0xff});
}

void render_about(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    panel_shadow(r, 10, 6, SCREEN_W - 20, SCREEN_H - 12, 8);
    fill_round_rect(r, 10, 6, SCREEN_W - 20, SCREEN_H - 12, 8, SURFACE);
    draw_text(r, f.title, "About", SCREEN_W / 2, 10, TEXT, Align::Center);

    // QR to the GitHub page, right side.
    const int qscale = 3;
    const int qside = (QR_GITHUB_N + 4) * qscale;   // +4 = 2-module quiet zone each side
    const int qx = SCREEN_W - 20 - qside, qy = 34;
    draw_qr(r, qx, qy, qscale);
    draw_text(r, f.small, "scan for GitHub", qx + qside / 2, qy + qside + 3, MUTED, Align::Center);

    int tx = 24, y = 34;
    draw_text(r, f.subtitle, "SaM Music player", tx, y, TEXT, Align::Left);      y += 20;
    draw_text(r, f.list, "Version 1.0.0", tx, y, ACCENT, Align::Left);           y += 22;
    draw_text(r, f.small, "Developer", tx, y, MUTED, Align::Left);               y += 14;
    draw_text(r, f.list, "Sanchit Minda", tx, y, TEXT, Align::Left);             y += 18;
    draw_text(r, f.small, "sanchitminda@gmail.com", tx, y, ACCENT, Align::Left); y += 15;
    draw_text(r, f.small, "github.com/sanchitminda", tx, y, ACCENT, Align::Left); y += 20;
    draw_text(r, f.small, "Open to sponsors!", tx, y, GOOD, Align::Left);

    draw_text(r, f.small, "Esc close", SCREEN_W / 2, SCREEN_H - 16, MUTED, Align::Center);
}

// Shared pop-up list panel (title, scrolling rows, scrollbar, footer).
// `control(i, rxEdge, y, cy, sel)` draws each row's right-hand control.
template <typename ControlFn>
void draw_list_panel(const RenderCtx& ctx, const char* title, const char* const* labels,
                     int total, int cursor, int scroll_in, ControlFn control) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    const int px = 40, pw = SCREEN_W - 80;
    panel_shadow(r, px, 8, pw, SCREEN_H - 16, 8);
    fill_round_rect(r, px, 8, pw, SCREEN_H - 16, 8, SURFACE);
    draw_text(r, f.title, title, SCREEN_W / 2, 12, TEXT, Align::Center);

    const int vis = menu_visible_rows();
    int scroll = scroll_in;
    if (scroll > total - vis) scroll = total - vis;
    if (scroll < 0) scroll = 0;

    const int top = 32, rowh = 18;
    const int listw = pw - 10;          // leave room for a scrollbar on the right
    for (int row = 0; row < vis; ++row) {
        const int i = scroll + row;
        if (i >= total) break;
        const int y = top + row * rowh;
        const bool sel = (i == cursor);
        if (sel) fill_round_rect(r, px + 6, y - 2, listw - 12, rowh - 2, 4, SURFACE2);
        draw_text(r, f.list, labels[i], px + 14, y, sel ? TEXT : MUTED, Align::Left);
        control(i, px + listw - 14, y, y + 6, sel);
    }

    if (total > vis) {
        const int trackx = px + pw - 6, tracky = top, trackh = vis * rowh;
        fill_round_rect(r, trackx, tracky, 3, trackh, 1, SURFACE2);
        const int th = trackh * vis / total;
        const int ty = tracky + (trackh - th) * scroll / (total - vis);
        fill_round_rect(r, trackx, ty, 3, th, 1, ACCENT);
    }

    const Model& mm = ctx.model;
    if (!mm.web_url.empty())
        draw_text(r, f.small, fit_text(f.small, mm.web_url, pw - 20), SCREEN_W / 2, SCREEN_H - 20, ACCENT, Align::Center);
    else
        draw_text(r, f.small, "F/X move  Enter select  Esc back", SCREEN_W / 2, SCREEN_H - 20, MUTED, Align::Center);
}

void render_menu(const RenderCtx& ctx) {
    static const char* labels[] = {"Browse library", "Search", "Queue (Up next)", "Sources",
                                   "Add to playlist", "Settings", "Help", "About", "Close"};
    const Model& m = ctx.model;
    draw_list_panel(ctx, "Menu", labels, menu_item_count(), ctx.ui.menu_cursor,
                    ctx.ui.menu_scroll, [&](int i, int rxEdge, int y, int, bool sel) {
        if (i == 2 && !m.upnext.empty()) {   // how many songs are queued
            draw_text(ctx.fb, ctx.fonts.small, std::to_string(m.upnext.size()), rxEdge - 12, y + 1,
                      ACCENT, Align::Right);
        }
        if (i == 3) {                         // which source is active
            const SourceItem* a = m.active_source();
            if (a) draw_text(ctx.fb, ctx.fonts.small, fit_text(ctx.fonts.small, a->name, 80),
                             rxEdge - 12, y + 1, ACCENT, Align::Right);
        }
        if (i <= 3 || (i >= 5 && i <= 7))
            draw_text(ctx.fb, ctx.fonts.list, ">", rxEdge, y, sel ? ACCENT : MUTED, Align::Right);
    });
}

void render_sources(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const Model& m = ctx.model;
    draw_text(r, f.small, "SOURCES", 10, 3, MUTED, Align::Left);
    const int n = (int)m.sources.size();
    int y = 20;
    for (int i = 0; i <= n; ++i) {   // sources + "add server" row
        const bool sel = i == ctx.ui.sources_cursor;
        if (sel) fill_round_rect(r, 6, y - 2, SCREEN_W - 12, 20, 5, SURFACE2);
        if (i == n) {
            draw_text(r, f.list, "+ Add music server", 28, y, sel ? GOOD : ACCENT, Align::Left);
            break;
        }
        const SourceItem& s = m.sources[i];
        if (s.active) fill_circle(r, 16, y + 7, 4, GOOD);
        draw_text(r, f.list, fit_text(f.list, s.name, 170), 28, y, sel ? TEXT : MUTED, Align::Left);
        const char* kind = s.type == "local" ? "Local files" : s.type == "radio" ? "Radio"
                         : s.type == "subsonic" ? "Navidrome" : s.type == "jellyfin" ? "Jellyfin"
                         : s.type.c_str();
        draw_text(r, f.small, kind, SCREEN_W - 14, y + 1, MUTED, Align::Right);
        y += 21;
    }
    const bool server = ctx.ui.sources_cursor < n &&
                        (m.sources[ctx.ui.sources_cursor].type == "subsonic" ||
                         m.sources[ctx.ui.sources_cursor].type == "jellyfin");
    draw_text(r, f.small, server ? "Enter use   t test   r sync   d d remove   Esc"
                                 : "Enter use / add   Esc back",
              SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void render_srvform(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const UiState& u = ctx.ui;
    draw_text(r, f.small, "ADD MUSIC SERVER", 10, 3, MUTED, Align::Left);

    struct Row { const char* label; std::string value; const char* hint; int kind; };  // 0 text 1 toggle 2 action 3 choice
    const std::string dots(u.sf_pass.size(), '*');
    const Row rows[10] = {
        {"Type", u.sf_jellyfin ? "Jellyfin" : "Navidrome / Subsonic", "", 3},
        {"Address", u.sf_host, "music.example.com", 0},
        {"HTTPS", "", "", 1},
        {"Port", u.sf_port, "default", 0},
        {"Username", u.sf_user, "", 0},
        {"Password", dots, "", 0},
        {"Name", u.sf_name, u.sf_jellyfin ? "Jellyfin" : "Navidrome", 0},
        {"Self-signed cert", "", "", 1},
        {u.srvform_busy ? "Connecting..." : "Connect", "", "", 2},
        {"Cancel", "", "", 2},
    };
    const int rowh = 13;
    int y = 16;
    for (int i = 0; i < 10; ++i) {
        const bool sel = i == u.srvform_cursor;
        const bool editing = i == u.srvform_edit;
        if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, rowh, 3, editing ? SURFACE : SURFACE2);
        if (editing) fill_rect(r, 6, y + rowh - 3, SCREEN_W - 12, 1, ACCENT);
        const Row& row = rows[i];
        const Color lc = row.kind == 2 ? (sel ? GOOD : ACCENT) : (sel ? TEXT : MUTED);
        draw_text(r, f.small, row.label, 12, y - 1, lc, Align::Left);
        if (row.kind == 0) {
            const bool empty = row.value.empty();
            std::string v = empty ? row.hint : row.value;
            while (text_width(f.small, v) > 190 && v.size() > 1) v.erase(0, 1);   // keep the end visible
            draw_text(r, f.small, v, 116, y - 1, empty ? MUTED : TEXT, Align::Left);
            if (editing && (ctx.anim_ms / 500) % 2 == 0)
                fill_rect(r, 117 + (empty ? 0 : text_width(f.small, v)), y, 2, rowh - 4, ACCENT);
        } else if (row.kind == 1) {
            draw_switch(r, SCREEN_W - 16, y + 5, i == 2 ? u.sf_https : u.sf_insecure);
        } else if (row.kind == 3) {
            draw_value_arrows(r, f.small, row.value, SCREEN_W - 14, y - 1, y + 5, sel);
        }
        y += rowh;
    }
    const std::string status = !u.srvform_status.empty() ? u.srvform_status
        : u.srvform_edit >= 0 ? "type, Enter when done (Shift for capitals)"
                              : "F/X move   Enter edit / toggle   Esc cancel";
    draw_text(r, f.small, fit_text(f.small, status, SCREEN_W - 16), SCREEN_W / 2, SCREEN_H - 13,
              u.srvform_status.empty() ? MUTED : ACCENT2, Align::Center);
}

void render_browse_menu(const RenderCtx& ctx) {
    static const char* labels[] = {"All songs", "Albums", "Artists", "Folders", "Playlists", "Back"};
    static const char* kinds[] = {"all", "album", "artist", "folder", "playlist"};
    const Model& m = ctx.model;
    draw_list_panel(ctx, "Browse library", labels, browse_item_count(), ctx.ui.browse_cursor,
                    ctx.ui.browse_scroll, [&](int i, int rxEdge, int y, int cy, bool sel) {
        if (i <= 4 && m.queue_kind == kinds[i])  // the source the song list shows now
            fill_circle(ctx.fb, rxEdge - (i == 0 ? 3 : 14), cy, 3, GOOD);
        if (i >= 1 && i <= 4)
            draw_text(ctx.fb, ctx.fonts.list, ">", rxEdge, y, sel ? ACCENT : MUTED, Align::Right);
    });
}

void render_settings(const RenderCtx& ctx) {
    const Settings& s = *ctx.settings;
    const int page = ctx.ui.spage;
    const int n = spage_count(page);
    std::vector<SRow> rows;
    std::vector<const char*> labels;
    rows.reserve(n);
    for (int i = 0; i < n; ++i) rows.push_back(spage_row(page, i, s, ctx.model));
    for (const SRow& row : rows) labels.push_back(row.label.c_str());
    draw_list_panel(ctx, spage_title(page), labels.data(), n, ctx.ui.settings_cursor,
                    ctx.ui.settings_scroll, [&](int i, int rxEdge, int y, int cy, bool sel) {
        Framebuffer& r = ctx.fb;
        const SRow& row = rows[i];
        switch (row.ctl) {
            case SCtl::Toggle: draw_switch(r, rxEdge, cy, row.on); break;
            case SCtl::Choice: draw_value_arrows(r, ctx.fonts.list, row.value, rxEdge, y, cy, sel); break;
            case SCtl::Nav:
                draw_text(r, ctx.fonts.list, ">", rxEdge, y, sel ? ACCENT : MUTED, Align::Right); break;
            default: break;
        }
    });
}

void render_split(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Model& m = ctx.model;
    const Fonts& f = ctx.fonts;

    const std::string title = m.queue.empty() ? std::string("SaM Music") : list_header(m);
    draw_text(r, f.small, fit_text(f.small, title, 200), 8, 3, MUTED, Align::Left);
    draw_status(ctx);

    const int divx = 150;
    draw_line(r, divx, 20, divx, 132, SURFACE2);

    // Left: playlist
    const int total = m.list_size();
    const int top = 22, rowh = 16, rows = split_visible_rows();
    for (int i = 0; i < rows; ++i) {
        const int pos = ctx.ui.scroll + i;
        const int idx = m.list_at(pos);
        if (idx < 0) break;
        const int ry = top + i * rowh;
        const bool sel = (pos == ctx.ui.selected);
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
    if (total > rows) {
        const int th = std::max(10, (rows * rowh) * rows / total);
        const int ty = top + ((rows * rowh) - th) * ctx.ui.scroll / std::max(1, total - rows);
        fill_round_rect(r, divx - 4, top, 2, rows * rowh, 1, SURFACE2);
        fill_round_rect(r, divx - 4, ty, 2, th, 1, ACCENT);
    }

    // Right: now playing
    const int rx = divx + 8, rw = SCREEN_W - rx - 6;
    const int cxr = rx + rw / 2;
    draw_centerpiece(ctx, cxr, 46, 22);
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
    draw_progress(ctx, bx, by, bw, bh);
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

void render_appearance(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const Settings* s = ctx.settings;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, BG);
    draw_text(r, f.title, "Appearance", SCREEN_W / 2, 8, TEXT, Align::Center);

    int cC = s ? s->theme : 0; if (cC < 0 || cC >= THEME_COUNT) cC = 0;
    int iC = s ? (s->icon_set % 5 + 5) % 5 : 0;
    int nC = s ? (s->now_playing % 5 + 5) % 5 : 0;
    int aC = s ? (s->animations % 3 + 3) % 3 : 0;
    const char* labels[4] = {"Color scheme", "Icon set", "Now playing", "Animations"};
    const char* vals[4]   = {THEMES[cC].name, ICONSET_NAMES[iC], NOWPLAYING_NAMES[nC], ANIM_NAMES[aC]};

    int y = 32;
    for (int i = 0; i < 4; ++i) {
        const bool sel = (i == ctx.ui.appearance_cursor);
        if (sel) fill_round_rect(r, 20, y - 2, SCREEN_W - 40, 18, 4, SURFACE2);
        draw_text(r, f.list, labels[i], 32, y, sel ? TEXT : MUTED, Align::Left);
        draw_value_arrows(r, f.list, vals[i], SCREEN_W - 28, y, y + 6, sel);
        y += 20;
    }

    // Live preview: palette swatches + sample icons in the chosen set.
    const int py = 122;
    draw_text(r, f.small, "Preview", 32, py - 16, MUTED, Align::Left);
    Color sw[5] = {BG, SURFACE, ACCENT, ACCENT2, TEXT};
    for (int i = 0; i < 5; ++i) fill_round_rect(r, 32 + i * 18, py, 14, 14, 3, sw[i]);
    const int ix = 146, iy = py + 7;
    icons::play(r, ix, iy, ACCENT);
    icons::pause(r, ix + 30, iy, TEXT);
    icons::next(r, ix + 60, iy, TEXT);
    icons::shuffle(r, ix + 90, iy, ACCENT);
    icons::menu(r, ix + 120, iy, TEXT);

    draw_text(r, f.small, "F/X move   Z/C or Enter change   Esc back",
              SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void render_grouplist(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const auto& items = ctx.model.browse;
    std::string hdr = ctx.ui.group_kind;
    if (!hdr.empty()) hdr[0] = (char)std::toupper((unsigned char)hdr[0]);
    draw_text(r, f.small, hdr.empty() ? "BROWSE" : hdr, 10, 4, MUTED, Align::Left);

    if (items.empty()) {
        draw_text(r, f.subtitle, "(nothing here)", SCREEN_W / 2, SCREEN_H / 2, MUTED, Align::Center);
        draw_text(r, f.small, "Esc back", SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
        return;
    }
    const int rows = group_visible_rows();
    int scroll = ctx.ui.group_scroll;
    const int total = (int)items.size();
    if (scroll > total - rows) scroll = total - rows > 0 ? total - rows : 0;
    if (scroll < 0) scroll = 0;
    int y = 22;
    for (int i = 0; i < rows && scroll + i < total; ++i) {
        const int idx = scroll + i;
        const bool sel = (idx == ctx.ui.group_cursor);
        if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 18, 4, SURFACE2);
        char cnt[16];
        std::snprintf(cnt, sizeof(cnt), "%d", items[idx].count);
        const int cw = text_width(f.mono, cnt);
        draw_text(r, f.list, fit_text(f.list, items[idx].name, SCREEN_W - 24 - cw - 8),
                  12, y + 1, sel ? TEXT : MUTED, Align::Left);
        draw_text(r, f.mono, cnt, SCREEN_W - 12, y + 2, MUTED, Align::Right);
        y += 19;
    }
    if (total > rows) {
        const int trackh = rows * 19;
        const int bar = std::max(10, trackh * rows / total);
        const int by = 22 + (trackh - bar) * scroll / std::max(1, total - rows);
        fill_round_rect(r, SCREEN_W - 4, 22, 2, trackh, 1, SURFACE2);
        fill_round_rect(r, SCREEN_W - 4, by, 2, bar, 1, ACCENT);
    }
    draw_text(r, f.small,
              ctx.ui.group_kind == "playlist" ? "Enter play   d delete   Esc back"
                                              : "Enter play   Esc back",
              SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void render_plpick(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const auto& items = ctx.model.browse;
    const int track = ctx.ui.plpick_track;
    std::string song = (track >= 0 && track < (int)ctx.model.tracks.size())
                           ? ctx.model.tracks[track].title : "";
    draw_text(r, f.small, fit_text(f.small, "ADD TO PLAYLIST:  " + song, SCREEN_W - 20),
              10, 4, MUTED, Align::Left);

    const int total = (int)items.size() + 1;   // row 0 = new playlist
    const int rows = group_visible_rows();
    int scroll = ctx.ui.plpick_scroll;
    if (scroll > total - rows) scroll = total - rows;
    if (scroll < 0) scroll = 0;
    int y = 22;
    for (int i = 0; i < rows && scroll + i < total; ++i) {
        const int row = scroll + i;
        const bool sel = (row == ctx.ui.plpick_cursor);
        if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 18, 4, SURFACE2);
        if (row == 0) {
            draw_text(r, f.list, "+ New playlist", 12, y + 1, sel ? GOOD : ACCENT, Align::Left);
        } else {
            const BrowseItem& b = items[row - 1];
            char cnt[16];
            std::snprintf(cnt, sizeof(cnt), "%d", b.count);
            const int cw = text_width(f.mono, cnt);
            draw_text(r, f.list, fit_text(f.list, b.name, SCREEN_W - 24 - cw - 8),
                      12, y + 1, sel ? TEXT : MUTED, Align::Left);
            draw_text(r, f.mono, cnt, SCREEN_W - 12, y + 2, MUTED, Align::Right);
        }
        y += 19;
    }
    draw_text(r, f.small, "Enter add   Esc cancel", SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void render_plname(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, {0x0a, 0x0c, 0x12, 0xf2});
    const int px = 30, pw = SCREEN_W - 60, py = 36, ph = 92;
    panel_shadow(r, px, py, pw, ph, 8);
    fill_round_rect(r, px, py, pw, ph, 8, SURFACE);
    draw_text(r, f.title, "New playlist", SCREEN_W / 2, py + 6, TEXT, Align::Center);

    const int bx = px + 14, by = py + 36, bw = pw - 28, bh = 22;
    fill_round_rect(r, bx, by, bw, bh, 4, BG);
    const std::string& t = ctx.ui.plname_text;
    const bool empty = t.empty();
    const std::string shown = empty ? "Playlist name" : t;
    // Keep the end of long names (where the caret is) in view.
    std::string vis = shown;
    while (text_width(f.list, vis) > bw - 16 && vis.size() > 1) vis.erase(0, 1);
    draw_text(r, f.list, vis, bx + 6, by + 4, empty ? MUTED : TEXT, Align::Left);
    if ((ctx.anim_ms / 500) % 2 == 0) {   // blinking caret
        const int cx = bx + 6 + (empty ? 0 : text_width(f.list, vis)) + 1;
        fill_rect(r, cx, by + 4, 2, bh - 8, ACCENT);
    }
    draw_text(r, f.small, "type a name   Enter save   Esc cancel",
              SCREEN_W / 2, py + ph - 18, MUTED, Align::Center);
}

// One row of a song list: "title" in TEXT plus the artist dimmed after it.
void draw_song_row(const RenderCtx& ctx, int idx, int y, int w, bool sel, bool playing) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const Model& m = ctx.model;
    if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 17, 4, SURFACE2);
    if (idx < 0 || idx >= (int)m.tracks.size()) return;
    const UiTrack& t = m.tracks[idx];
    int x = 12;
    if (playing) { fill_triangle(r, 12, y + 3, 12, y + 12, 18, y + 7, ACCENT); x = 22; }
    const std::string title = fit_text(f.list, t.title, w - (x - 12));
    draw_text(r, f.list, title, x, y, playing ? ACCENT : TEXT, Align::Left);
    const int tw = text_width(f.list, title);
    if (!t.artist.empty() && x + tw + 30 < w)
        draw_text(r, f.small, fit_text(f.small, t.artist, w - (x + tw + 8)),
                  x + tw + 8, y + 1, MUTED, Align::Left);
}

void render_search(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const UiState& u = ctx.ui;
    const Model& m = ctx.model;
    draw_text(r, f.small, "SEARCH", 10, 3, MUTED, Align::Left);

    // Query box.
    const int bx = 8, by = 18, bw = SCREEN_W - 16, bh = 20;
    fill_round_rect(r, bx, by, bw, bh, 4, u.search_typing ? SURFACE2 : SURFACE);
    const bool empty = u.search_text.empty();
    std::string vis = empty ? "Song, artist or album" : u.search_text;
    while (text_width(f.list, vis) > bw - 16 && vis.size() > 1) vis.erase(0, 1);
    draw_text(r, f.list, vis, bx + 6, by + 3, empty ? MUTED : TEXT, Align::Left);
    if (u.search_typing && (ctx.anim_ms / 500) % 2 == 0) {
        const int cx = bx + 6 + (empty ? 0 : text_width(f.list, vis)) + 1;
        fill_rect(r, cx, by + 4, 2, bh - 8, ACCENT);
    }

    // Results.
    const int rows = search_visible_rows(), total = (int)m.search.size();
    int scroll = u.search_scroll;
    if (scroll > total - rows) scroll = total - rows;
    if (scroll < 0) scroll = 0;
    int y = 44;
    if (total == 0 && !empty)
        draw_text(r, f.small, "No songs found", SCREEN_W / 2, 70, MUTED, Align::Center);
    for (int i = 0; i < rows && scroll + i < total; ++i) {
        const int pos = scroll + i;
        draw_song_row(ctx, m.search[pos], y, SCREEN_W - 24,
                      !u.search_typing && pos == u.search_cursor, m.search[pos] == m.index);
        y += 18;
    }
    if (total > 0) {
        char n[24];
        std::snprintf(n, sizeof(n), "%d%s", total, total >= 100 ? "+" : "");
        draw_text(r, f.small, n, SCREEN_W - 10, 3, MUTED, Align::Right);
    }
    draw_text(r, f.small,
              u.search_typing ? "type   Enter to pick a result   Esc back"
                              : "Enter play   q queue   a playlist   Esc edit",
              SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void render_queue(const RenderCtx& ctx) {
    Framebuffer& r = ctx.fb;
    const Fonts& f = ctx.fonts;
    const UiState& u = ctx.ui;
    const Model& m = ctx.model;
    draw_text(r, f.small, "QUEUE", 10, 3, MUTED, Align::Left);

    // Now playing line.
    std::string now = (m.index >= 0 && m.index < (int)m.tracks.size()) ? m.tracks[m.index].title : "-";
    draw_text(r, f.small, "Now:", 10, 17, MUTED, Align::Left);
    draw_text(r, f.small, fit_text(f.small, now, SCREEN_W - 50), 42, 17, ACCENT, Align::Left);

    const int n = (int)m.upnext.size();
    const int total = n > 0 ? n + 1 : 0;   // + "Clear queue"
    if (n == 0) {
        draw_text(r, f.list, "Up next is empty", SCREEN_W / 2, 62, MUTED, Align::Center);
        draw_text(r, f.small, "Press q on a song to add it here", SCREEN_W / 2, 82, MUTED, Align::Center);
    }
    const int rows = queue_visible_rows();
    int scroll = u.queue_scroll;
    if (scroll > total - rows) scroll = total - rows;
    if (scroll < 0) scroll = 0;
    int y = 34;
    for (int i = 0; i < rows && scroll + i < total; ++i) {
        const int pos = scroll + i;
        const bool sel = pos == u.queue_cursor;
        if (pos < n) {
            char num[8];
            std::snprintf(num, sizeof(num), "%d", pos + 1);
            draw_song_row(ctx, m.upnext[pos], y, SCREEN_W - 40, sel, false);
            draw_text(r, f.mono, num, SCREEN_W - 12, y + 1, MUTED, Align::Right);
        } else {
            if (sel) fill_round_rect(r, 6, y - 1, SCREEN_W - 12, 17, 4, SURFACE2);
            draw_text(r, f.list, "Clear queue", 12, y, sel ? ACCENT2 : MUTED, Align::Left);
        }
        y += 18;
    }
    const std::string then = m.queue.empty() ? std::string("Then: all songs")
                                             : "Then: " + m.queue_kind + " " + m.queue_name;
    draw_text(r, f.small, fit_text(f.small, then, SCREEN_W - 20), 10, SCREEN_H - 30, MUTED, Align::Left);
    draw_text(r, f.small, "Enter play   Z/C move   d remove   Esc back",
              SCREEN_W / 2, SCREEN_H - 14, MUTED, Align::Center);
}

void draw_toast(const RenderCtx& ctx) {
    const uint32_t dt = ctx.anim_ms - ctx.ui.toast_ms;
    if (ctx.ui.toast.empty() || dt > 1800) return;
    Framebuffer& r = ctx.fb;
    FontFace* fs = ctx.fonts.small;
    const std::string t = fit_text(fs, ctx.ui.toast, SCREEN_W - 40);
    const int w = text_width(fs, t) + 20, h = 18;
    const int x = (SCREEN_W - w) / 2, y = 112;
    fill_round_rect(r, x + 2, y + 3, w, h, 6, Color{0, 0, 0, 0x50});
    fill_round_rect(r, x, y, w, h, 6, SURFACE2);
    draw_text(r, fs, t, SCREEN_W / 2, y + 3, TEXT, Align::Center);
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
int menu_item_count() { return 9; }
int browse_item_count() { return 6; }
int menu_visible_rows() { return 6; }
int help_line_count() { return kHelpCount; }
int help_visible_rows() { return 7; }

int help_section_jump(int from, int dir) {
    const int max_start = std::max(0, kHelpCount - help_visible_rows());
    from = std::clamp(from, 0, max_start);
    int target = from;
    if (dir > 0) {
        for (int i = from + 1; i < kHelpCount; ++i)
            if (help_is_heading(i)) { target = i; break; }
        if (target == from) target = max_start;          // no later section: go to end
    } else {
        target = 0;
        for (int i = from - 1; i >= 0; --i)
            if (help_is_heading(i)) { target = i; break; }
    }
    return std::min(target, max_start);
}
int folders_visible_rows() { return 6; }
int browser_visible_rows() { return 7; }
int group_visible_rows() { return 7; }
int search_visible_rows() { return 5; }
int queue_visible_rows() { return 5; }
int srvform_row_count() { return 10; }

void render(const RenderCtx& ctx) {
    fill_rect(ctx.fb, 0, 0, SCREEN_W, SCREEN_H, BG);
    if (ctx.ui.browser) render_browser(ctx);
    else if (ctx.ui.plpick) render_plpick(ctx);
    else if (ctx.ui.search) render_search(ctx);
    else if (ctx.ui.queue) render_queue(ctx);
    else if (ctx.ui.srvform) render_srvform(ctx);
    else if (ctx.ui.sources) render_sources(ctx);
    else if (ctx.ui.grouplist) render_grouplist(ctx);
    else if (ctx.ui.appearance) render_appearance(ctx);
    else if (ctx.ui.folders) render_folders(ctx);
    else {
        const bool split = ctx.settings && ctx.settings->split_screen;
        if (split) render_split(ctx);
        else if (ctx.ui.view == View::Library) render_library(ctx);
        else render_now_playing(ctx);

        if (ctx.ui.menu) render_menu(ctx);
        else if (ctx.ui.browse_open) render_browse_menu(ctx);
        else if (ctx.ui.settings_open) render_settings(ctx);
        else if (ctx.ui.about) render_about(ctx);
        else if (ctx.ui.help) render_help(ctx);
    }
    if (ctx.ui.plname) render_plname(ctx);
    draw_toast(ctx);

    // Screen-change fade-in veil (Full animations only).
    if (ctx.settings && ctx.settings->animations >= 2) {
        const uint32_t dt = ctx.anim_ms - ctx.ui.transition_ms;
        if (dt < 180) {
            Color v = BG; v.a = (uint8_t)(0xB0 * (180 - dt) / 180);
            fill_rect(ctx.fb, 0, 0, SCREEN_W, SCREEN_H, v);
        }
    }
}

void draw_splash(Framebuffer& r, Fonts& f, uint32_t ms) {
    fill_rect(r, 0, 0, SCREEN_W, SCREEN_H, BG);
    const int cx = SCREEN_W / 2, cy = SCREEN_H / 2 - 8;
    const float a = ms / 900.0f * 2 * 3.14159265f;
    // Orbiting spinner dots that fade around the ring.
    for (int i = 0; i < 12; ++i) {
        const float t = (float)i / 12 * 2 * 3.14159265f;
        const int x = cx + (int)(std::cos(t) * 26);
        const int y = cy + (int)(std::sin(t) * 26);
        float ph = std::fmod((t - a) / (2 * 3.14159265f) + 2.0f, 1.0f);
        Color c = ACCENT; c.a = (uint8_t)(0x28 + (int)(0xd0 * (1.0f - ph)));
        fill_circle(r, x, y, 3, c);
    }
    // Simple eighth-note mark in the middle.
    fill_circle(r, cx - 3, cy + 5, 4, ACCENT);
    fill_rect(r, cx + 1, cy - 9, 2, 14, ACCENT);
    fill_triangle(r, cx + 3, cy - 9, cx + 9, cy - 6, cx + 3, cy - 2, ACCENT);

    draw_text(r, f.title, "SaM Music", cx, cy + 34, TEXT, Align::Center);
    const int nd = (ms / 400) % 4;
    draw_text(r, f.small, std::string("Loading") + std::string(nd, '.'),
              cx, cy + 56, MUTED, Align::Center);
}

