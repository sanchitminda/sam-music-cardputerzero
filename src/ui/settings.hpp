#pragma once
#include <string>

// User-toggleable options, persisted to ~/.config/SaM-Music/settings.
struct Settings {
    bool split_screen = true;   // playlist + now-playing side by side
    bool show_art = true;       // draw embedded cover art
    bool visualizer = false;    // FFT bars (off by default to save battery)
    int  theme = 0;             // index into ui::THEMES

    void load();
    void save() const;

    static std::string dir();
    static std::string path();
};
