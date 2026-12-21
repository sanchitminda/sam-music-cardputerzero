#include "ui/client.hpp"
#include "ui/draw.hpp"
#include "ui/icons.hpp"
#include "ui/input.hpp"
#include "ui/settings.hpp"
#include "ui/settings_pages.hpp"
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

// Character for a key in text-entry mode (0 = not a text key). `shift` gives
// capitals and the shifted symbols (US layout). This keyboard sends KEY_HELP for H.
char key_char(int code, bool shift) {
    static const struct { int code; char ch; char sh; } map[] = {
        {KEY_Q,'q','Q'},{KEY_W,'w','W'},{KEY_E,'e','E'},{KEY_R,'r','R'},{KEY_T,'t','T'},
        {KEY_Y,'y','Y'},{KEY_U,'u','U'},{KEY_I,'i','I'},{KEY_O,'o','O'},{KEY_P,'p','P'},
        {KEY_A,'a','A'},{KEY_S,'s','S'},{KEY_D,'d','D'},{KEY_F,'f','F'},{KEY_G,'g','G'},
        {KEY_H,'h','H'},{KEY_HELP,'h','H'},{KEY_J,'j','J'},{KEY_K,'k','K'},{KEY_L,'l','L'},
        {KEY_Z,'z','Z'},{KEY_X,'x','X'},{KEY_C,'c','C'},{KEY_V,'v','V'},{KEY_B,'b','B'},
        {KEY_N,'n','N'},{KEY_M,'m','M'},
        {KEY_1,'1','!'},{KEY_2,'2','@'},{KEY_3,'3','#'},{KEY_4,'4','$'},{KEY_5,'5','%'},
        {KEY_6,'6','^'},{KEY_7,'7','&'},{KEY_8,'8','*'},{KEY_9,'9','('},{KEY_0,'0',')'},
        {KEY_SPACE,' ',' '},{KEY_MINUS,'-','_'},{KEY_EQUAL,'=','+'},{KEY_DOT,'.','>'},
        {KEY_COMMA,',','<'},{KEY_SLASH,'/','?'},{KEY_SEMICOLON,';',':'},
        {KEY_APOSTROPHE,'\'','"'},{KEY_LEFTBRACE,'[','{'},{KEY_RIGHTBRACE,']','}'},
        {KEY_BACKSLASH,'\\','|'},{KEY_GRAVE,'`','~'},
    };
    for (const auto& e : map) if (e.code == code) return shift ? e.sh : e.ch;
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
    int last_error_seq = 0;
    int last_srv_seq = 0;

    while (running) {
        const uint32_t t = now_ms();
        const int anim_level = settings.animations;
        const bool transitioning = anim_level >= 2 && (t - uistate.transition_ms) < 200;
        const bool clicking = anim_level > 0 && (t - uistate.press_ms) < 200;
        // A confirmation message (so it disappears on time) or the name caret.
        const bool overlay = uistate.plname || (uistate.search && uistate.search_typing) ||
                             uistate.srvform_edit >= 0 || model.buffering ||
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
            auto open_settings = [&](int page, int cursor) {
                uistate.settings_open = true; uistate.spage = page; uistate.settings_cursor = cursor;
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
            auto open_search = [&]() {   // keeps the last query so it's quick to refine
                uistate.search = true; uistate.search_typing = true;
                uistate.search_cursor = 0; uistate.search_scroll = 0;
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
                const char ch = key_char(code, kbd.shift());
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

            // --- Search: typing the query (raw keys), then picking a result ---
            if (uistate.search) {
                std::string& t = uistate.search_text;
                if (uistate.search_typing) {
                    if (code == KEY_ESC) { uistate.search = false; continue; }
                    if (code == KEY_ENTER || code == KEY_KPENTER) {
                        if (!model.search.empty()) {
                            uistate.search_typing = false;
                            uistate.search_cursor = 0; uistate.search_scroll = 0;
                        }
                        continue;
                    }
                    bool changed = false;
                    if (code == KEY_BACKSPACE) { if (!t.empty()) { t.pop_back(); changed = true; } }
                    else {
                        const char ch = key_char(code, kbd.shift());
                        if (ch && t.size() < 40 && !(ch == ' ' && t.empty())) { t.push_back(ch); changed = true; }
                    }
                    if (changed) {
                        if (t.empty()) model.search.clear();
                        else client.send("SEARCH " + t);
                    }
                    continue;
                }
                const int total = (int)model.search.size();
                if (up)   { uistate.search_cursor--; clamp_cursor(uistate.search_cursor, uistate.search_scroll, total, search_visible_rows()); continue; }
                if (down) { uistate.search_cursor++; clamp_cursor(uistate.search_cursor, uistate.search_scroll, total, search_visible_rows()); continue; }
                if (code == KEY_ESC) { uistate.search_typing = true; continue; }
                if (total == 0 || uistate.search_cursor >= total) continue;
                const int idx = model.search[uistate.search_cursor];
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE) {
                    client.send("PLAYINDEX " + std::to_string(idx));
                    uistate.search = false;
                    if (!settings.split_screen) uistate.view = View::NowPlaying;
                } else if (code == KEY_Q) {
                    client.send("UPNEXT add " + std::to_string(idx));
                    show_toast("Added to Up next");
                } else if (code == KEY_A) {
                    open_plpick(idx);
                }
                continue;
            }

            // --- Queue (Up next) ---
            if (uistate.queue) {
                const int n = (int)model.upnext.size();
                const int total = n > 0 ? n + 1 : 0;   // + "Clear queue"
                int& c = uistate.queue_cursor;
                if (up)   { c--; clamp_cursor(c, uistate.queue_scroll, total, queue_visible_rows()); continue; }
                if (down) { c++; clamp_cursor(c, uistate.queue_scroll, total, queue_visible_rows()); continue; }
                if (code == KEY_ESC) { uistate.queue = false; open_menu(2); continue; }
                if (total == 0) continue;
                clamp_cursor(c, uistate.queue_scroll, total, queue_visible_rows());
                const bool enter = code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE;
                if (c < n) {
                    if (left && c > 0) {
                        client.send("UPNEXT move " + std::to_string(c) + " " + std::to_string(c - 1)); c--;
                    } else if (right && c < n - 1) {
                        client.send("UPNEXT move " + std::to_string(c) + " " + std::to_string(c + 1)); c++;
                    } else if (code == KEY_D) {
                        client.send("UPNEXT remove " + std::to_string(c));
                    } else if (enter) {
                        client.send("UPNEXT jump " + std::to_string(c));
                        uistate.queue = false;
                        if (!settings.split_screen) uistate.view = View::NowPlaying;
                    }
                    clamp_cursor(c, uistate.queue_scroll, total, queue_visible_rows());
                } else if (enter) {
                    client.send("UPNEXT clear");
                    c = 0; uistate.queue_scroll = 0;
                    show_toast("Queue cleared");
                }
                continue;
            }

            // --- Add-server form ---
            if (uistate.srvform) {
                std::string* fields[10] = {nullptr, &uistate.sf_host, nullptr, &uistate.sf_port, &uistate.sf_user,
                                           &uistate.sf_pass, &uistate.sf_name, nullptr, nullptr, nullptr};
                int& c = uistate.srvform_cursor;
                if (uistate.srvform_edit >= 0) {          // typing into a field
                    std::string& t = *fields[uistate.srvform_edit];
                    if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_ESC) uistate.srvform_edit = -1;
                    else if (code == KEY_BACKSPACE) { if (!t.empty()) t.pop_back(); }
                    else {
                        const char ch = key_char(code, kbd.shift());
                        const bool digits_only = uistate.srvform_edit == 3;
                        if (ch && t.size() < 120 && (!digits_only || (ch >= '0' && ch <= '9'))) t.push_back(ch);
                    }
                    continue;
                }
                if (uistate.srvform_busy) continue;       // waiting for the server check
                const int n = srvform_row_count();
                if (up)   { c = (c + n - 1) % n; continue; }
                if (down) { c = (c + 1) % n; continue; }
                if (code == KEY_ESC) { uistate.srvform = false; continue; }
                if (code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE || left || right) {
                    uistate.srvform_status.clear();
                    if (fields[c]) uistate.srvform_edit = c;
                    else if (c == 0) uistate.sf_jellyfin = !uistate.sf_jellyfin;
                    else if (c == 2) uistate.sf_https = !uistate.sf_https;
                    else if (c == 7) uistate.sf_insecure = !uistate.sf_insecure;
                    else if (c == 9) uistate.srvform = false;
                    else if (c == 8) {
                        if (uistate.sf_host.empty() || uistate.sf_user.empty()) {
                            uistate.srvform_status = "Enter the address and username first";
                            continue;
                        }
                        std::string url = uistate.sf_host;
                        if (url.find("://") == std::string::npos)
                            url = (uistate.sf_https ? "https://" : "http://") + url;
                        if (!uistate.sf_port.empty()) {
                            const size_t slash = url.find('/', url.find("://") + 3);
                            url.insert(slash == std::string::npos ? url.size() : slash, ":" + uistate.sf_port);
                        }
                        client.send(std::string("SRVADD ") + (uistate.sf_jellyfin ? "jellyfin" : "subsonic") + "\t" +
                                    uistate.sf_name + "\t" + url + "\t" + uistate.sf_user +
                                    "\t" + uistate.sf_pass + "\t" + (uistate.sf_insecure ? "1" : "0"));
                        uistate.srvform_busy = true;
                        uistate.srvform_status = "Connecting to the server...";
                    }
                }
                continue;
            }

            // --- Sources ---
            if (uistate.sources) {
                const int n = (int)model.sources.size();
                const int total = n + 1;                   // + "Add Navidrome server"
                int& c = uistate.sources_cursor;
                const bool armed = uistate.pending_remove >= 0;
                if (code != KEY_D) uistate.pending_remove = -1;
                if (up)   { c = (c + total - 1) % total; continue; }
                if (down) { c = (c + 1) % total; continue; }
                if (code == KEY_ESC) { uistate.sources = false; open_menu(3); continue; }
                const bool enter = code == KEY_ENTER || code == KEY_KPENTER || code == KEY_SPACE;
                if (c == n) {                              // add a server
                    if (enter) {
                        uistate.srvform = true; uistate.srvform_cursor = 0; uistate.srvform_edit = -1;
                        uistate.sf_host.clear(); uistate.sf_port.clear(); uistate.sf_user.clear();
                        uistate.sf_pass.clear(); uistate.sf_name.clear();
                        uistate.sf_https = true; uistate.sf_insecure = false; uistate.sf_jellyfin = false;
                        uistate.srvform_busy = false; uistate.srvform_status.clear();
                    }
                    continue;
                }
                if (c >= n) continue;
                const SourceItem& s = model.sources[c];
                const bool server = s.type == "subsonic" || s.type == "jellyfin";
                if (enter && !s.active) {
                    client.send("SOURCE use " + s.id);
                    show_toast("Using " + s.name);
                    uistate.selected = 0; uistate.scroll = 0;
                } else if (server && code == KEY_T) {
                    client.send("SRVTEST " + s.id);
                    show_toast("Checking " + s.name + "...");
                } else if (code == KEY_R && s.active) {
                    client.send("RESCAN");
                    show_toast("Syncing " + s.name);
                } else if (server && code == KEY_D) {
                    if (armed && uistate.pending_remove == c) {
                        client.send("SRVREMOVE " + s.id);
                        show_toast("Removed " + s.name);
                        uistate.pending_remove = -1;
                        c = 0;
                    } else {
                        uistate.pending_remove = c;
                        show_toast("Press d again to remove " + s.name);
                    }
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
                    else if (c == 1) open_search();
                    else if (c == 2) { uistate.queue = true; uistate.queue_cursor = 0; uistate.queue_scroll = 0; }
                    else if (c == 3) {
                        uistate.sources = true; uistate.sources_cursor = 0;
                        client.send("SOURCES");
                    }
                    else if (c == 4) open_plpick(target_track());
                    else if (c == 5) open_settings(SP_ROOT, 0);
                    else if (c == 6) { uistate.help = true; uistate.help_scroll = 0; }
                    else if (c == 7) uistate.about = true;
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

            // --- Settings pages ---
            if (uistate.settings_open) {
                const int n = spage_count(uistate.spage);
                // Back: a sub-page returns to its row in Settings, Settings returns to Menu.
                auto go_back = [&]() {
                    if (uistate.spage != SP_ROOT) open_settings(SP_ROOT, spage_root_row(uistate.spage));
                    else { uistate.settings_open = false; open_menu(5); }
                };
                if (up)   { uistate.settings_cursor = (uistate.settings_cursor + n - 1) % n; follow(uistate.settings_cursor, uistate.settings_scroll); continue; }
                if (down) { uistate.settings_cursor = (uistate.settings_cursor + 1) % n; follow(uistate.settings_cursor, uistate.settings_scroll); continue; }
                if (code == KEY_ESC) { settings.save(); go_back(); continue; }
                if (activate) {
                    const SResult res = spage_activate(uistate.spage, uistate.settings_cursor,
                                                       left ? -1 : 1, settings, model,
                                                       [&](const std::string& c) { client.send(c); });
                    settings.save();
                    switch (res.act) {
                        case SAct::OpenPage: open_settings(res.page, 0); break;
                        case SAct::Appearance: uistate.settings_open = false; uistate.appearance = true;
                                               uistate.appearance_cursor = 0; break;
                        case SAct::Folders: uistate.settings_open = false; uistate.folders = true;
                                            uistate.folders_cursor = 0; client.send("FOLDERS"); break;
                        case SAct::Rescan: show_toast("Rescanning library"); break;
                        case SAct::Back: go_back(); break;
                        default: break;
                    }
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
                    open_settings(SP_DISPLAY, 3);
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
                if (code == KEY_ESC) { uistate.about = false; open_menu(7); }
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
                if (code == KEY_ESC) { uistate.folders = false; open_settings(SP_LIBRARY, 0); continue; }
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
            const std::string seek = std::to_string(model.cfg("seek_step", 5));
            const std::string vol = std::to_string(model.cfg("volume_step", 5));
            if (settings.split_screen) {
                if (left)  { client.send("SEEKREL -" + seek); continue; }
                if (right) { client.send("SEEKREL " + seek);  continue; }
            } else if (uistate.view == View::Library) {
                if (left)  { uistate.selected -= active_rows(); clamp_selection(model, uistate, active_rows()); continue; }
                if (right) { uistate.selected += active_rows(); clamp_selection(model, uistate, active_rows()); continue; }
            } else {  // full-screen now playing
                if (left)  { client.send("SEEKREL -" + seek); continue; }
                if (right) { client.send("SEEKREL " + seek);  continue; }
                if (up)    { client.send("VOLREL " + vol);    continue; }
                if (down)  { client.send("VOLREL -" + vol);   continue; }
            }

            switch (code) {
                case KEY_VOLUMEUP: case KEY_EQUAL: case KEY_KPPLUS: client.send("VOLREL " + vol); break;
                case KEY_VOLUMEDOWN: case KEY_MINUS: case KEY_KPMINUS: client.send("VOLREL -" + vol); break;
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
                case KEY_SLASH: open_search(); break;
                case KEY_Q: {
                    const int idx = target_track();
                    if (idx >= 0) {
                        client.send("UPNEXT add " + std::to_string(idx));
                        show_toast("Added to Up next");
                    }
                    break;
                }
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
                if (model.error_seq != last_error_seq) {   // show daemon errors as a toast
                    last_error_seq = model.error_seq;
                    uistate.toast = model.last_error;
                    uistate.toast_ms = now_ms();
                }
                if (model.srv_seq != last_srv_seq) {       // reply to add / test server
                    last_srv_seq = model.srv_seq;
                    if (uistate.srvform && uistate.srvform_busy) {
                        uistate.srvform_busy = false;
                        if (model.srv_ok) {
                            uistate.srvform = false;
                            client.send("SOURCE use " + model.srv_msg);   // start using it
                            uistate.toast = "Connected - loading songs";
                            uistate.selected = 0; uistate.scroll = 0;
                        } else {
                            uistate.srvform_status = "Failed: " + model.srv_msg;
                        }
                    } else {
                        uistate.toast = model.srv_ok ? "Server is reachable" : "Failed: " + model.srv_msg;
                    }
                    uistate.toast_ms = now_ms();
                }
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
                        : uistate.search ? 12 : uistate.queue ? 13 : uistate.sources ? 14
                        : uistate.srvform ? 15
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
