#pragma once
#include "ui/client.hpp"
#include "ui/settings.hpp"

#include <functional>
#include <string>

// Settings is a small tree of pages. Each page is a list of rows; this module
// knows what every row shows and what activating it does, so the view and the
// key handler stay in sync.
enum SPage { SP_ROOT = 0, SP_PLAYBACK, SP_DISPLAY, SP_LIBRARY, SP_STREAMING };

enum class SCtl { None, Toggle, Choice, Nav };   // right-hand control of a row
struct SRow {
    std::string label;
    SCtl ctl = SCtl::None;
    bool on = false;          // Toggle state
    std::string value;        // Choice text
};

int spage_count(int page);
const char* spage_title(int page);
SRow spage_row(int page, int i, const Settings& s, const Model& m);
// Row in the root page that opens `page` (for returning to it).
int spage_root_row(int page);

enum class SAct { None, OpenPage, Appearance, Folders, Rescan, Back };
struct SResult { SAct act = SAct::None; int page = 0; };
// `dir` is +1 for Enter/right and -1 for left. Daemon settings are changed by
// sending commands through `send`; UI settings are changed in `s`.
SResult spage_activate(int page, int i, int dir, Settings& s, const Model& m,
                       const std::function<void(const std::string&)>& send);
