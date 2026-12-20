#pragma once
#include "ui/draw.hpp"

// Icon glyphs drawn in one of 5 selectable styles (soft/modern/techno/
// soothing/sharp). The active style is a global set via icons::set(); all
// views call these dispatchers so switching the icon set restyles everything.
namespace icons {

void set(int idx);   // 0-4
int  get();

// Soft-key sized (centered in a ~22px box).
void play(Framebuffer&, int cx, int cy, Color c);
void pause(Framebuffer&, int cx, int cy, Color c);
void next(Framebuffer&, int cx, int cy, Color c);
void prev(Framebuffer&, int cx, int cy, Color c);
void list(Framebuffer&, int cx, int cy, Color c);
void menu(Framebuffer&, int cx, int cy, Color c);
void repeat(Framebuffer&, FontFace* f, int cx, int cy, Color c, int mode);
void shuffle(Framebuffer&, int cx, int cy, Color c);

// Compact status-bar sized (~11px tall).
void repeat_sm(Framebuffer&, FontFace* f, int cx, int cy, Color c, int mode);
void shuffle_sm(Framebuffer&, int cx, int cy, Color c);

} // namespace icons
