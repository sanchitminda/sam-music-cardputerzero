#pragma once
#include "ui/draw.hpp"

// Screen + layout constants (CardputerZero is exactly 320x170).
namespace ui {

constexpr int SCREEN_W = 320;
constexpr int SCREEN_H = 170;

// Soft-key hint bar: aligned to number keys 4-8 per the CardputerZero guide.
constexpr int SOFTKEY_CX[5] = {49, 105, 161, 217, 273};
constexpr int SOFTKEY_Y     = 153;
constexpr int SOFTKEY_ICON  = 22;

// A selectable colour palette.
struct Theme {
    Color bg, surface, surface2, accent, accent2, text, muted, trackbg, good;
    const char* name;
};

extern const Theme THEMES[];
extern const int THEME_COUNT;
extern Theme active;            // the currently applied theme
void apply_theme(int idx);      // sets `active` = THEMES[idx] (wraps/clamps)

// Names for the appearance screen (5 each).
extern const char* ICONSET_NAMES[5];     // soft/modern/techno/soothing/sharp
extern const char* NOWPLAYING_NAMES[5];  // vinyl/CD/cassette/speaker/equalizer
extern const char* ANIM_NAMES[3];        // off/subtle/full

// Named colours resolve to the active theme, so switching themes at runtime
// updates every view without touching call sites.
inline Color& BG       = active.bg;
inline Color& SURFACE  = active.surface;
inline Color& SURFACE2 = active.surface2;
inline Color& ACCENT   = active.accent;
inline Color& ACCENT2  = active.accent2;
inline Color& TEXT     = active.text;
inline Color& MUTED    = active.muted;
inline Color& TRACKBG  = active.trackbg;
inline Color& GOOD     = active.good;

} // namespace ui
