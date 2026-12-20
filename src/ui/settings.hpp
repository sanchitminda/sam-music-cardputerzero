#pragma once
#include <string>

// User-toggleable options, persisted to ~/.config/SaM-Music/settings.
struct Settings {
    bool split_screen = true;   // playlist + now-playing side by side
    bool show_art = true;       // draw embedded cover art
    bool visualizer = false;    // FFT bars (off by default to save battery)
    bool web_streamer = false;  // HTTP streamer / NAS (off by default)
    int  theme = 0;             // index into ui::THEMES (color scheme)
    int  icon_set = 0;          // 0-4: soft/modern/techno/soothing/sharp
    int  now_playing = 0;       // 0-4: vinyl/CD/cassette/speaker/equalizer
    int  animations = 1;        // 0 off, 1 subtle, 2 full

    void load();
    void save() const;

    static std::string dir();
    static std::string path();
};
