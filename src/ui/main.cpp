#include "ui/client.hpp"
#include "ui/draw.hpp"
#include "ui/icons.hpp"
#include "ui/input.hpp"
#include "ui/settings.hpp"
#include "ui/theme.hpp"
#include "ui/views.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <cstdlib>
#include <filesystem>
#include <linux/input.h>
#include <poll.h>
#include <string>
#include <unistd.h>

namespace {

void clamp_selection(const Model& m, UiState& ui, int rows) {
    const int n = m.list_size();
    if (n == 0) { ui.selected = 0; ui.scroll = 0; return; }
    ui.selected = std::clamp(ui.selected, 0, n - 1);
    if (ui.selected < ui.scroll) ui.scroll = ui.selected;
    if (ui.selected >= ui.scroll + rows) ui.scroll = ui.selected - rows + 1;
    ui.scroll = std::clamp(ui.scroll, 0, std::max(0, n - rows));
}

// Character for a key in text-entry mode (lowercase; 0 = not a text key).
// Note this keyboard sends KEY_HELP for the H key.
char key_char(int code) {
    static const struct { int code; char ch; } map[] = {
        {KEY_Q,'q'},{KEY_W,'w'},{KEY_E,'e'},{KEY_R,'r'},{KEY_T,'t'},{KEY_Y,'y'},{KEY_U,'u'},
        {KEY_I,'i'},{KEY_O,'o'},{KEY_P,'p'},{KEY_A,'a'},{KEY_S,'s'},{KEY_D,'d'},{KEY_F,'f'},
        {KEY_G,'g'},{KEY_H,'h'},{KEY_HELP,'h'},{KEY_J,'j'},{KEY_K,'k'},{KEY_L,'l'},{KEY_Z,'z'},
        {KEY_X,'x'},{KEY_C,'c'},{KEY_V,'v'},{KEY_B,'b'},{KEY_N,'n'},{KEY_M,'m'},
        {KEY_1,'1'},{KEY_2,'2'},{KEY_3,'3'},{KEY_4,'4'},{KEY_5,'5'},{KEY_6,'6'},{KEY_7,'7'},
        {KEY_8,'8'},{KEY_9,'9'},{KEY_0,'0'},{KEY_SPACE,' '},{KEY_MINUS,'-'},{KEY_DOT,'.'},
    };
    for (const auto& e : map) if (e.code == code) return e.ch;
    return 0;
}

void load_browser(UiState& ui, const std::string& path) {
    ui.browser_path = path;
    ui.browser_entries.clear();
    ui.browser_cursor = 0;
    ui.browser_scroll = 0;
    std::error_code ec;
    std::filesystem::directory_iterator it(
        path, std::filesystem::directory_options::skip_permission_denied, ec), end;
    std::vector<std::string> dirs;
    for (; it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        std::error_code e2;
        if (it->is_directory(e2)) {
            std::string name = it->path().filename().string();
            if (!name.empty() && name[0] != '.') dirs.push_back(name);
        }
    }
    std::sort(dirs.begin(), dirs.end());
    ui.browser_entries = std::move(dirs);
}

void clamp_cursor(int& cursor, int& scroll, int total, int rows) {
    if (total <= 0) { cursor = 0; scroll = 0; return; }
    cursor = std::clamp(cursor, 0, total - 1);
    if (cursor < scroll) scroll = cursor;
    if (cursor >= scroll + rows) scroll = cursor - rows + 1;
    scroll = std::clamp(scroll, 0, std::max(0, total - rows));
}

void draw_frame(Framebuffer& fb, Fonts& fonts, const Model& m, const UiState& ui,
                const Settings& st, const Cover& cover, uint32_t anim_ms, int anim_level) {
    RenderCtx ctx{fb, fonts, m, ui, &st, &cover, anim_ms, anim_level};
    render(ctx);
    fb.present();
}

}  // namespace

int main(int, char**) {
    Framebuffer fb;
    if (!fb.open()) return 1;

    Fonts fonts;
    fonts.load();

    Settings settings;
    settings.load();
    ui::apply_theme(settings.theme);
    icons::set(settings.icon_set);

    Keyboard kbd;
    kbd.open();

    Client client;

    // Animated splash while the daemon starts up / we connect.
    {
        const int splash_level = settings.animations;  // Off = still shows, just static
        const auto s0 = std::chrono::steady_clock::now();
        client.reconnect();          // try an already-running daemon first
        bool spawned = false;
        for (;;) {
            const uint32_t el = (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
                std::chrono::steady_clock::now() - s0).count();
            draw_splash(fb, fonts, splash_level > 0 ? el : 0);
            fb.present();
            if (client.ok()) break;
            if (!spawned && el > 250) { client.spawn(); spawned = true; }
            if (el > 8000) break;    // give up waiting; the main loop keeps retrying
            ::usleep(33 * 1000);
            client.reconnect();
        }
    }

    Model model;
    UiState uistate;
    Cover cover;
    bool running = true;
    bool dirty = true;
    int reconnect_cooldown = 0;

    auto active_rows = [&]() {
        return settings.split_screen ? split_visible_rows() : library_visible_rows();
    };
    auto cycle_repeat = [&]() {
        const char* next = model.repeat == 0 ? "all" : model.repeat == 1 ? "one" : "off";
        client.send(std::string("REPEAT ") + next);
    };
    auto send_viz = [&]() { client.send(settings.visualizer ? "VIZ on" : "VIZ off"); };
    auto send_web = [&]() { client.send(settings.web_streamer ? "WEB on" : "WEB off"); };
    client.send("HELLO");  // pull current tracks/folders/state
    send_viz();  // tell the daemon our initial visualizer state
    send_web();  // and the web streamer state

    const auto t_start = std::chrono::steady_clock::now();
    auto now_ms = [&]() -> uint32_t {
        return (uint32_t)std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now() - t_start).count();
    };
    uint32_t last_anim_draw = 0;
    int last_screen = -1;
    std::string last_queue_sig;

    while (running) {
        const uint32_t t = now_ms();
        const int anim_level = settings.animations;
        const bool transitioning = anim_level >= 2 && (t - uistate.transition_ms) < 200;
        const bool clicking = anim_level > 0 && (t - uistate.press_ms) < 200;
        // A confirmation message (so it disappears on time) or the name caret.
        const bool overlay = uistate.plname ||
                             (!uistate.toast.empty() && (t - uistate.toast_ms) < 1900);
        const bool animating = overlay || (anim_level > 0 &&
            (model.play == Model::Play::Playing || transitioning || clicking));
        const int frame_ms = anim_level >= 2 ? 33 : 66;
        if (kbd.fd() >= 0) {
            struct pollfd pfd{kbd.fd(), POLLIN, 0};
            ::poll(&pfd, 1, animating ? frame_ms : 60);
        } else {
            ::usleep((animating ? frame_ms : 60) * 1000);
        }

        int code;
        while ((code = kbd.next_key()) >= 0) {
            dirty = true;
            // Soft-key click animation (keys 4-8 map to the 5 soft-key slots).
            if      (code == KEY_4) { uistate.press_key = 0; uistate.press_ms = now_ms(); }
            else if (code == KEY_5 || code == KEY_SPACE) { uistate.press_key = 1; uistate.press_ms = now_ms(); }
            else if (code == KEY_6) { uistate.press_key = 2; uistate.press_ms = now_ms(); }
            else if (code == KEY_7) { uistate.press_key = 3; uistate.press_ms = now_ms(); }
            else if (code == KEY_8) { uistate.press_key = 4; uistate.press_ms = now_ms(); }
            const bool up    = (code == KEY_UP || code == KEY_F);
            const bool down  = (code == KEY_DOWN || code == KEY_X);
            const bool left  = (code == KEY_LEFT || code == KEY_Z);
            const bool right = (code == KEY_RIGHT || code == KEY_C);

            auto follow = [](int cursor, int& scroll) {
                const int vis = menu_visible_rows();
                if (cursor < scroll) scroll = cursor;
                else if (cursor >= scroll + vis) scroll = cursor - vis + 1;
            };
            auto open_menu = [&](int cursor) {
                uistate.menu = true; uistate.menu_cursor = cursor;
                uistate.menu_scroll = 0; follow(cursor, uistate.menu_scroll);
            };
            auto open_settings = [&](int cursor) {
                uistate.settings_open = true; uistate.settings_cursor = cursor;
                uistate.settings_scroll = 0; follow(cursor, uistate.settings_scroll);
            };
            auto open_browse = [&](int cursor) {
                uistate.browse_open = true; uistate.browse_cursor = cursor;
                uistate.browse_scroll = 0; follow(cursor, uistate.browse_scroll);
            };
            const bool activate = code == KEY_ENTER || code == KEY_KPENTER || code == KEY_8 ||
                                  code == KEY_SPACE || left || right;
            auto show_toast = [&](const std::string& t) { uistate.toast = t; uistate.toast_ms = now_ms(); };
            // Song the playlist actions apply to: the highlighted row in a song
            // list, otherwise the one playing.
            auto target_track = [&]() -> int {
                const bool listing = settings.split_screen || uistate.view == View::Library;
                return listing ? model.list_at(uistate.selected) : model.index;
            };
            auto open_plpick = [&](int track) {
                if (track < 0) { show_toast("No song selected"); return; }
                model.browse.clear();
                client.send("BROWSE playlist");
                uistate.plpick = true; uistate.plpick_track = track;
                uistate.plpick_cursor = 0; uistate.plpick_scroll = 0;
            };
            auto add_to_playlist = [&](const std::string& name) {
                client.send("PLADD " + std::to_string(uistate.plpick_track) + "\t" + name);
                show_toast("Added to " + name);
            };

            // --- New-playlist name entry (raw keys: letters type, not navigate) ---
            if (uistate.plname) {
                std::string& t = uistate.plname_text;
                if (code == KEY_ESC) { uistate.plname = false; continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER) {
                    while (!t.empty() && t.back() == ' ') t.pop_back();
                    add_to_playlist(t.empty() ? std::string("Playlist") : t);
                    uistate.plname = false;
                    continue;
                }
                if (code == KEY_BACKSPACE) { if (!t.empty()) t.pop_back(); continue; }
                const char ch = key_char(code);
                if (ch && t.size() < 40 && !(ch == ' ' && t.empty())) t.push_back(ch);
                continue;
            }

            // --- Add-to-playlist picker ---
            if (uistate.plpick) {
                const int total = (int)model.browse.size() + 1;   // row 0 = new playlist
                if (up)   { uistate.plpick_cursor--; clamp_cursor(uistate.plpick_cursor, uistate.plpick_scroll, total, group_visible_rows()); continue; }
                if (down) { uistate.plpick_cursor++; clamp_cursor(uistate.plpick_cursor, uistate.plpick_scroll, total, group_visible_rows()); continue; }
                if (code == KEY_ESC) { uistate.plpick = false; continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE) {
                    uistate.plpick = false;
                    if (uistate.plpick_cursor == 0) { uistate.plname = true; uistate.plname_text.clear(); }
                    else add_to_playlist(model.browse[uistate.plpick_cursor - 1].name);
                }
                continue;
            }

            // --- Main menu (key 8) ---
            if (uistate.menu) {
                const int n = menu_item_count();
                if (up)   { uistate.menu_cursor = (uistate.menu_cursor + n - 1) % n; follow(uistate.menu_cursor, uistate.menu_scroll); continue; }
                if (down) { uistate.menu_cursor = (uistate.menu_cursor + 1) % n; follow(uistate.menu_cursor, uistate.menu_scroll); continue; }
                if (code == KEY_ESC) { uistate.menu = false; continue; }
                if (activate) {
                    const int c = uistate.menu_cursor;
                    uistate.menu = false;
                    if (c == 0) open_browse(0);
                    else if (c == 1) open_plpick(target_track());
                    else if (c == 2) open_settings(0);
                    else if (c == 3) { uistate.help = true; uistate.help_scroll = 0; }
                    else if (c == 4) uistate.about = true;
                }
                continue;
            }

            // --- Browse library submenu ---
            if (uistate.browse_open) {
                const int n = browse_item_count();
                if (up)   { uistate.browse_cursor = (uistate.browse_cursor + n - 1) % n; follow(uistate.browse_cursor, uistate.browse_scroll); continue; }
                if (down) { uistate.browse_cursor = (uistate.browse_cursor + 1) % n; follow(uistate.browse_cursor, uistate.browse_scroll); continue; }
                if (code == KEY_ESC) { uistate.browse_open = false; open_menu(0); continue; }
                if (activate) {
                    static const char* kinds[4] = {"album", "artist", "folder", "playlist"};
                    const int c = uistate.browse_cursor;
                    uistate.browse_open = false;
                    if (c == 0) client.send("ALLSONGS");
                    else if (c <= 4) {
                        uistate.group_kind = kinds[c - 1];
                        model.browse.clear();
                        client.send("BROWSE " + uistate.group_kind);
                        uistate.grouplist = true; uistate.group_cursor = 0; uistate.group_scroll = 0;
                        uistate.pending_delete = -1;
                    } else open_menu(0);   // Back
                }
                continue;
            }

            // --- Settings submenu ---
            if (uistate.settings_open) {
                const int n = settings_item_count();
                if (up)   { uistate.settings_cursor = (uistate.settings_cursor + n - 1) % n; follow(uistate.settings_cursor, uistate.settings_scroll); continue; }
                if (down) { uistate.settings_cursor = (uistate.settings_cursor + 1) % n; follow(uistate.settings_cursor, uistate.settings_scroll); continue; }
                if (code == KEY_ESC) { uistate.settings_open = false; settings.save(); open_menu(2); continue; }
                if (activate) {
                    switch (uistate.settings_cursor) {
                        case 0: settings.split_screen = !settings.split_screen; break;
                        case 1: settings.show_art = !settings.show_art; break;
                        case 2: settings.visualizer = !settings.visualizer; send_viz(); break;
                        case 3: uistate.settings_open = false; uistate.appearance = true;
                                uistate.appearance_cursor = 0; break;
                        case 4: settings.web_streamer = !settings.web_streamer;
                                client.send(settings.web_streamer ? "WEB on" : "WEB off"); break;
                        case 5: uistate.settings_open = false; uistate.folders = true;
                                uistate.folders_cursor = 0; client.send("FOLDERS"); break;
                        case 6: client.send("RESCAN"); break;
                        case 7: uistate.settings_open = false; open_menu(2); break;
                    }
                    settings.save();
                    clamp_selection(model, uistate, active_rows());
                }
                continue;
            }

            // --- Appearance screen (color scheme / icons / now-playing / animations) ---
            if (uistate.appearance) {
                if (up)   { uistate.appearance_cursor = (uistate.appearance_cursor + 4 - 1) % 4; continue; }
                if (down) { uistate.appearance_cursor = (uistate.appearance_cursor + 1) % 4; continue; }
                if (code == KEY_ESC) {
                    uistate.appearance = false; settings.save();
                    open_settings(3);
                    continue;
                }
                int dir = 0;
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE || right) dir = 1;
                else if (left) dir = -1;
                if (dir != 0) {
                    switch (uistate.appearance_cursor) {
                        case 0: settings.theme = (settings.theme + dir + ui::THEME_COUNT) % ui::THEME_COUNT;
                                ui::apply_theme(settings.theme); break;
                        case 1: settings.icon_set = (settings.icon_set + dir + 5) % 5;
                                icons::set(settings.icon_set); break;
                        case 2: settings.now_playing = (settings.now_playing + dir + 5) % 5; break;
                        case 3: settings.animations = (settings.animations + dir + 3) % 3; break;
                    }
                    settings.save();
                }
                continue;
            }

            // --- Browse: group list (play album/artist/folder/playlist) ---
            if (uistate.grouplist) {
                const int total = (int)model.browse.size();
                const bool armed = uistate.pending_delete >= 0;
                if (code != KEY_D) uistate.pending_delete = -1;   // any other key disarms
                if (up)   { uistate.group_cursor--; clamp_cursor(uistate.group_cursor, uistate.group_scroll, total, group_visible_rows()); continue; }
                if (down) { uistate.group_cursor++; clamp_cursor(uistate.group_cursor, uistate.group_scroll, total, group_visible_rows()); continue; }
                if (code == KEY_ESC) {
                    static const char* kinds[4] = {"album", "artist", "folder", "playlist"};
                    int back = 1;
                    for (int k = 0; k < 4; ++k) if (uistate.group_kind == kinds[k]) back = k + 1;
                    uistate.grouplist = false; open_browse(back);
                    continue;
                }
                if (code == KEY_D && uistate.group_kind == "playlist" && total > 0) {
                    const std::string name = model.browse[uistate.group_cursor].name;
                    if (armed && uistate.pending_delete == uistate.group_cursor) {
                        client.send("PLDELETE " + name);
                        show_toast("Deleted " + name);
                        uistate.pending_delete = -1;
                        model.browse.clear();
                        client.send("BROWSE playlist");
                        uistate.group_cursor = 0; uistate.group_scroll = 0;
                    } else {
                        uistate.pending_delete = uistate.group_cursor;
                        show_toast("Press d again to delete " + name);
                    }
                    continue;
                }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE) {
                    if (total > 0) client.send("PLAYGROUP " + std::to_string(uistate.group_cursor));
                    uistate.grouplist = false;
                    if (!settings.split_screen) uistate.view = View::NowPlaying;
                }
                continue;
            }

            // --- Help popup ---
            if (uistate.help) {
                if (up)   { if (uistate.help_scroll > 0) uistate.help_scroll--; continue; }
                if (down) { if (uistate.help_scroll < help_line_count() - help_visible_rows()) uistate.help_scroll++; continue; }
                if (left || code == KEY_PAGEUP)    { uistate.help_scroll = help_section_jump(uistate.help_scroll, -1); continue; }
                if (right || code == KEY_PAGEDOWN) { uistate.help_scroll = help_section_jump(uistate.help_scroll, +1); continue; }
                if (code == KEY_HELP || code == KEY_ESC) { uistate.help = false; continue; }
                continue;
            }

            // --- About screen ---
            if (uistate.about) {
                if (code == KEY_ESC) { uistate.about = false; open_menu(4); }
                continue;
            }

            // --- Folder browser ---
            if (uistate.browser) {
                const int total = (int)uistate.browser_entries.size() + 2;  // up, add, dirs
                if (up)   { uistate.browser_cursor--; clamp_cursor(uistate.browser_cursor, uistate.browser_scroll, total, browser_visible_rows()); continue; }
                if (down) { uistate.browser_cursor++; clamp_cursor(uistate.browser_cursor, uistate.browser_scroll, total, browser_visible_rows()); continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_8) {
                    const int c = uistate.browser_cursor;
                    if (c == 0) {  // up
                        std::filesystem::path p(uistate.browser_path);
                        std::string parent = p.parent_path().string();
                        load_browser(uistate, parent.empty() ? "/" : parent);
                    } else if (c == 1) {  // add this folder
                        client.send("ADDFOLDER " + uistate.browser_path);
                        uistate.browser = false; uistate.folders = true; uistate.folders_cursor = 0;
                    } else {  // descend
                        std::filesystem::path p(uistate.browser_path);
                        p /= uistate.browser_entries[c - 2];
                        load_browser(uistate, p.string());
                    }
                    continue;
                }
                if (code == KEY_ESC) { uistate.browser = false; uistate.folders = true; continue; }
                continue;
            }

            // --- Library folders screen ---
            if (uistate.folders) {
                const int total = (int)model.folders.size() + 1;  // folders + add-row
                if (up)   { uistate.folders_cursor--; if (uistate.folders_cursor < 0) uistate.folders_cursor = 0; continue; }
                if (down) { uistate.folders_cursor++; if (uistate.folders_cursor >= total) uistate.folders_cursor = total - 1; continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_8) {
                    const char* home = std::getenv("HOME");
                    std::string start = (home ? home : "/");
                    if (uistate.folders_cursor < (int)model.folders.size())
                        start = model.folders[uistate.folders_cursor];
                    uistate.folders = false; uistate.browser = true;
                    load_browser(uistate, start);
                    continue;
                }
                if ((code == KEY_D || code == KEY_BACKSPACE) &&
                    uistate.folders_cursor < (int)model.folders.size()) {
                    client.send("DELFOLDER " + model.folders[uistate.folders_cursor]);
                    continue;
                }
                if (code == KEY_ESC) { uistate.folders = false; open_settings(5); continue; }
                continue;
            }

            // --- Normal playback / navigation ---
            if (code == KEY_8 || code == KEY_B) { open_menu(0); continue; }
            if (code == KEY_HELP) { uistate.help = true; uistate.help_scroll = 0; continue; }

            const bool in_list = settings.split_screen || uistate.view == View::Library;
            if (in_list) {
                if (up)   { uistate.selected--; clamp_selection(model, uistate, active_rows()); continue; }
                if (down) { uistate.selected++; clamp_selection(model, uistate, active_rows()); continue; }
            }
            if (settings.split_screen) {
                if (left)  { client.send("SEEKREL -5"); continue; }
                if (right) { client.send("SEEKREL 5");  continue; }
            } else if (uistate.view == View::Library) {
                if (left)  { uistate.selected -= active_rows(); clamp_selection(model, uistate, active_rows()); continue; }
                if (right) { uistate.selected += active_rows(); clamp_selection(model, uistate, active_rows()); continue; }
            } else {  // full-screen now playing
                if (left)  { client.send("SEEKREL -5"); continue; }
                if (right) { client.send("SEEKREL 5");  continue; }
                if (up)    { client.send("VOLREL 5");   continue; }
                if (down)  { client.send("VOLREL -5");  continue; }
            }

            switch (code) {
                case KEY_VOLUMEUP: case KEY_EQUAL: case KEY_KPPLUS: client.send("VOLREL 5"); break;
                case KEY_VOLUMEDOWN: case KEY_MINUS: case KEY_KPMINUS: client.send("VOLREL -5"); break;
                case KEY_ESC:
                    running = false;  // split/now-playing: exit; library handled below
                    if (!settings.split_screen && uistate.view == View::Library) {
                        uistate.view = View::NowPlaying; running = true;
                    }
                    break;
                // Media keys (KEY_PLAYPAUSE/NEXTSONG/PREVIOUSSONG, i.e. fn+Q and
                // neighbors) are handled globally by the daemon so they work from
                // any screen; don't also handle them here or they'd toggle twice.
                case KEY_SPACE: case KEY_5: client.send("TOGGLE"); break;
                case KEY_4: client.send("PREV"); break;
                case KEY_6: client.send("NEXT"); break;
                case KEY_7:
                    if (settings.split_screen) {
                        const int idx = model.list_at(uistate.selected);
                        if (idx >= 0) client.send("PLAYINDEX " + std::to_string(idx));
                    } else {
                        uistate.view = uistate.view == View::Library ? View::NowPlaying : View::Library;
                        clamp_selection(model, uistate, active_rows());
                    }
                    break;
                case KEY_ENTER: case KEY_KPENTER:
                    if (in_list) {
                        const int idx = model.list_at(uistate.selected);
                        if (idx >= 0) client.send("PLAYINDEX " + std::to_string(idx));
                    }
                    break;
                case KEY_A: open_plpick(target_track()); break;
                case KEY_D:
                    if (model.queue_kind == "playlist") {
                        const int idx = target_track();
                        if (idx >= 0) {
                            client.send("PLREM " + std::to_string(idx) + "\t" + model.queue_name);
                            show_toast("Removed from " + model.queue_name);
                        }
                    }
                    break;
                case KEY_R: cycle_repeat(); break;
                case KEY_S: client.send(model.shuffle ? "SHUFFLE off" : "SHUFFLE on"); break;
                case KEY_MUTE: client.send("MUTETOGGLE"); break;
                default: break;
            }
        }

        if (client.ok()) {
            if (client.poll(model)) {
                // New queue (picked an album, All songs, ...): put the cursor on
                // the playing song if it's listed, else the top.
                const std::string sig = model.queue_kind + '\t' + model.queue_name + '\t' +
                                        std::to_string(model.queue.size());
                if (sig != last_queue_sig) {
                    last_queue_sig = sig;
                    uistate.selected = 0; uistate.scroll = 0;
                    for (int p = 0; p < model.list_size(); ++p)
                        if (model.list_at(p) == model.index) { uistate.selected = p; break; }
                }
                clamp_selection(model, uistate, active_rows());
                dirty = true;
            }
        } else if (--reconnect_cooldown <= 0) {
            reconnect_cooldown = 16;
            if (client.reconnect()) { client.send("HELLO"); send_viz(); dirty = true; }
        }

        const int want_box = settings.split_screen ? 44 : 60;
        if (model.art_path != cover.path || want_box != cover.box) {
            load_cover(cover, model.art_path, want_box);
            dirty = true;
        }

        const int sid = uistate.browser ? 5 : uistate.appearance ? 4 : uistate.folders ? 3
                        : uistate.menu ? 2 : uistate.help ? 6
                        : uistate.settings_open ? 7 : uistate.grouplist ? 8 : uistate.about ? 9
                        : uistate.plpick ? 10 : uistate.browse_open ? 11
                        : (uistate.view == View::Library ? 1 : 0);
        if (sid != last_screen) { last_screen = sid; uistate.transition_ms = t; dirty = true; }

        if (animating && (t - last_anim_draw) >= (uint32_t)frame_ms) dirty = true;

        if (dirty) {
            draw_frame(fb, fonts, model, uistate, settings, cover, t, anim_level);
            last_anim_draw = t;
            dirty = false;
        }
    }

    text_cache_clear();
    fonts.unload();
    fb.close();
    return 0;
}
