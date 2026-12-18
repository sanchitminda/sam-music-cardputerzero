#include "ui/client.hpp"
#include "ui/draw.hpp"
#include "ui/input.hpp"
#include "ui/settings.hpp"
#include "ui/theme.hpp"
#include "ui/views.hpp"

#include <algorithm>
#include <cstdlib>
#include <filesystem>
#include <linux/input.h>
#include <poll.h>
#include <string>
#include <unistd.h>

namespace {

void clamp_selection(const Model& m, UiState& ui, int rows) {
    const int n = (int)m.tracks.size();
    if (n == 0) { ui.selected = 0; ui.scroll = 0; return; }
    ui.selected = std::clamp(ui.selected, 0, n - 1);
    if (ui.selected < ui.scroll) ui.scroll = ui.selected;
    if (ui.selected >= ui.scroll + rows) ui.scroll = ui.selected - rows + 1;
    ui.scroll = std::clamp(ui.scroll, 0, std::max(0, n - rows));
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
                const Settings& st, const Cover& cover) {
    RenderCtx ctx{fb, fonts, m, ui, &st, &cover};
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

    {
        clear(fb, ui::BG);
        if (fonts.title)
            draw_text(fb, fonts.title, "Loading music...", ui::SCREEN_W / 2,
                      ui::SCREEN_H / 2 - 10, ui::TEXT, Align::Center);
        fb.present();
    }

    Keyboard kbd;
    kbd.open();

    Client client;
    client.connect_or_spawn();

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
    client.send("HELLO");  // pull current tracks/folders/state
    send_viz();  // tell the daemon our initial visualizer state

    while (running) {
        if (kbd.fd() >= 0) {
            struct pollfd pfd{kbd.fd(), POLLIN, 0};
            ::poll(&pfd, 1, 60);
        } else {
            ::usleep(60 * 1000);
        }

        int code;
        while ((code = kbd.next_key()) >= 0) {
            dirty = true;
            const bool up    = (code == KEY_UP || code == KEY_F);
            const bool down  = (code == KEY_DOWN || code == KEY_X);
            const bool left  = (code == KEY_LEFT || code == KEY_Z);
            const bool right = (code == KEY_RIGHT || code == KEY_C);

            // --- Settings menu ---
            if (uistate.menu) {
                if (up)   { uistate.menu_cursor = (uistate.menu_cursor + menu_item_count() - 1) % menu_item_count(); continue; }
                if (down) { uistate.menu_cursor = (uistate.menu_cursor + 1) % menu_item_count(); continue; }
                if (code == KEY_ESC) { uistate.menu = false; settings.save(); continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_8 ||
                    code == KEY_SPACE || left || right) {
                    switch (uistate.menu_cursor) {
                        case 0: settings.split_screen = !settings.split_screen; settings.save(); break;
                        case 1: settings.show_art = !settings.show_art; settings.save(); break;
                        case 2: settings.visualizer = !settings.visualizer; settings.save(); send_viz(); break;
                        case 3: settings.theme = (settings.theme + 1) % ui::THEME_COUNT;
                                ui::apply_theme(settings.theme); settings.save(); break;
                        case 4: uistate.menu = false; uistate.folders = true;
                                uistate.folders_cursor = 0; client.send("FOLDERS"); break;
                        case 5: client.send("RESCAN"); uistate.menu = false; break;
                        case 6: uistate.menu = false; uistate.help = true; uistate.help_scroll = 0; break;
                        case 7: uistate.menu = false; settings.save(); break;
                    }
                    clamp_selection(model, uistate, active_rows());
                }
                continue;
            }

            // --- Help popup ---
            if (uistate.help) {
                if (up)   { if (uistate.help_scroll > 0) uistate.help_scroll--; continue; }
                if (down) { if (uistate.help_scroll < help_line_count() - help_visible_rows()) uistate.help_scroll++; continue; }
                if (code == KEY_I || code == KEY_ESC) { uistate.help = false; continue; }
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
                if (code == KEY_ESC) { uistate.folders = false; continue; }
                continue;
            }

            // --- Normal playback / navigation ---
            if (code == KEY_8) { uistate.menu = true; uistate.menu_cursor = 0; continue; }
            if (code == KEY_I) { uistate.help = true; uistate.help_scroll = 0; continue; }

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
                case KEY_SPACE: case KEY_PLAYPAUSE: case KEY_5: client.send("TOGGLE"); break;
                case KEY_4: case KEY_PREVIOUSSONG: client.send("PREV"); break;
                case KEY_6: case KEY_NEXTSONG: client.send("NEXT"); break;
                case KEY_7:
                    if (settings.split_screen) {
                        client.send("PLAYINDEX " + std::to_string(uistate.selected));
                    } else {
                        uistate.view = uistate.view == View::Library ? View::NowPlaying : View::Library;
                        clamp_selection(model, uistate, active_rows());
                    }
                    break;
                case KEY_ENTER: case KEY_KPENTER:
                    if (in_list) client.send("PLAYINDEX " + std::to_string(uistate.selected));
                    break;
                case KEY_R: cycle_repeat(); break;
                case KEY_S: client.send(model.shuffle ? "SHUFFLE off" : "SHUFFLE on"); break;
                case KEY_MUTE: client.send("MUTETOGGLE"); break;
                default: break;
            }
        }

        if (client.ok()) {
            if (client.poll(model)) { clamp_selection(model, uistate, active_rows()); dirty = true; }
        } else if (--reconnect_cooldown <= 0) {
            reconnect_cooldown = 16;
            if (client.reconnect()) { client.send("HELLO"); send_viz(); dirty = true; }
        }

        const int want_box = settings.split_screen ? 44 : 60;
        if (model.art_path != cover.path || want_box != cover.box) {
            load_cover(cover, model.art_path, want_box);
            dirty = true;
        }

        if (dirty) {
            draw_frame(fb, fonts, model, uistate, settings, cover);
            dirty = false;
        }
    }

    text_cache_clear();
    fonts.unload();
    fb.close();
    return 0;
}
