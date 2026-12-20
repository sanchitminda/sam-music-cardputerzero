#pragma once
#include "ui/art.hpp"
#include "ui/client.hpp"
#include "ui/draw.hpp"
#include "ui/settings.hpp"

#include <string>
#include <vector>

enum class View { NowPlaying, Library };

struct UiState {
    View view = View::NowPlaying;  // used when split-screen is off
    int selected = 0;              // cursor in the playlist
    int scroll = 0;                // first visible playlist row
    bool help = false;             // help popup
    int help_scroll = 0;
    bool about = false;            // about screen (credits + QR)
    bool menu = false;             // main menu (key 8)
    int menu_cursor = 0;
    int menu_scroll = 0;           // first visible menu row

    bool settings_open = false;    // settings pages (see ui/settings_pages.hpp)
    int spage = 0;                 // which settings page
    int settings_cursor = 0;
    int settings_scroll = 0;

    bool browse_open = false;      // browse-library submenu
    int browse_cursor = 0;
    int browse_scroll = 0;

    bool appearance = false;       // appearance (theme/icons/anim) screen
    int appearance_cursor = 0;

    bool folders = false;          // library-folders screen
    int folders_cursor = 0;

    bool browser = false;          // folder picker
    std::string browser_path;
    std::vector<std::string> browser_entries;  // sub-directory names
    int browser_cursor = 0;
    int browser_scroll = 0;

    bool grouplist = false;        // list of albums/artists/... to play
    int group_cursor = 0;
    int group_scroll = 0;
    std::string group_kind;        // album | artist | folder | playlist
    int pending_delete = -1;       // playlist row armed for deletion (press d twice)

    bool plpick = false;           // "add to playlist" picker
    int plpick_cursor = 0;
    int plpick_scroll = 0;
    int plpick_track = -1;         // library index being added
    bool plname = false;           // new-playlist name entry
    std::string plname_text;

    bool search = false;           // search screen
    bool search_typing = true;     // typing the query (else moving through results)
    std::string search_text;
    int search_cursor = 0;
    int search_scroll = 0;

    bool queue = false;            // Up next screen
    int queue_cursor = 0;
    int queue_scroll = 0;

    bool sources = false;          // music sources screen
    int sources_cursor = 0;
    int pending_remove = -1;       // server row armed for removal (press d twice)

    // Add-server form (Navidrome / Subsonic).
    bool srvform = false;
    int srvform_cursor = 0;
    int srvform_edit = -1;         // text field being typed into (-1 = none)
    std::string sf_host, sf_port, sf_user, sf_pass, sf_name;
    bool sf_jellyfin = false;      // server type: Navidrome/Subsonic or Jellyfin
    bool sf_https = true, sf_insecure = false;
    bool srvform_busy = false;     // waiting for the daemon to check the server
    std::string srvform_status;

    std::string toast;             // short confirmation message
    uint32_t toast_ms = 0;

    uint32_t transition_ms = 0;    // start time of the last screen-change fade
    int press_key = -1;            // soft-key slot (0-4) last pressed (click anim)
    uint32_t press_ms = 0;
};

struct RenderCtx {
    Framebuffer& fb;
    Fonts& fonts;
    const Model& model;
    const UiState& ui;
    const Settings* settings = nullptr;
    const Cover* cover = nullptr;
    uint32_t anim_ms = 0;   // monotonic ms since start (animation clock)
    int anim_level = 1;     // 0 off, 1 subtle, 2 full
};

// Animated now-playing centerpiece (vinyl/CD/cassette/speaker/equalizer).
void draw_centerpiece(const RenderCtx& ctx, int cx, int cy, int radius);

int library_visible_rows();
int split_visible_rows();
int menu_item_count();
int browse_item_count();
int menu_visible_rows();
int help_line_count();
int help_visible_rows();
// First line of the next (dir>0) or previous (dir<0) Help section from `from`.
int help_section_jump(int from, int dir);
int folders_visible_rows();
int browser_visible_rows();
int group_visible_rows();
int search_visible_rows();
int queue_visible_rows();
int srvform_row_count();

void render(const RenderCtx& ctx);

// Animated loading splash (shown while the daemon connects at startup).
void draw_splash(Framebuffer& fb, Fonts& fonts, uint32_t anim_ms);

