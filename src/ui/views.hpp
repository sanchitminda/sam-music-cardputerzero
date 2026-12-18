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
    bool menu = false;             // settings menu
    int menu_cursor = 0;

    bool folders = false;          // library-folders screen
    int folders_cursor = 0;

    bool browser = false;          // folder picker
    std::string browser_path;
    std::vector<std::string> browser_entries;  // sub-directory names
    int browser_cursor = 0;
    int browser_scroll = 0;
};

struct RenderCtx {
    Framebuffer& fb;
    Fonts& fonts;
    const Model& model;
    const UiState& ui;
    const Settings* settings = nullptr;
    const Cover* cover = nullptr;
};

int library_visible_rows();
int split_visible_rows();
int menu_item_count();
int help_line_count();
int help_visible_rows();
int folders_visible_rows();
int browser_visible_rows();

void render(const RenderCtx& ctx);

