#include "ui/settings.hpp"

#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <sys/stat.h>

std::string Settings::dir() {
    const char* h = std::getenv("HOME");
    return std::string(h ? h : ".") + "/.config/SaM-Music";
}

std::string Settings::path() { return dir() + "/settings"; }

void Settings::load() {
    FILE* f = std::fopen(path().c_str(), "r");
    if (!f) return;
    char line[256];
    while (std::fgets(line, sizeof(line), f)) {
        char* eq = std::strchr(line, '=');
        if (!eq) continue;
        *eq = '\0';
        const char* key = line;
        int val = std::atoi(eq + 1);
        if (std::strcmp(key, "split_screen") == 0) split_screen = val != 0;
        else if (std::strcmp(key, "show_art") == 0) show_art = val != 0;
        else if (std::strcmp(key, "visualizer") == 0) visualizer = val != 0;
        else if (std::strcmp(key, "web_streamer") == 0) web_streamer = val != 0;
        else if (std::strcmp(key, "theme") == 0) theme = val;
        else if (std::strcmp(key, "icon_set") == 0) icon_set = val;
        else if (std::strcmp(key, "now_playing") == 0) now_playing = val;
        else if (std::strcmp(key, "animations") == 0) animations = val;
    }
    std::fclose(f);
}

void Settings::save() const {
    const char* h = std::getenv("HOME");
    std::string config = std::string(h ? h : ".") + "/.config";
    ::mkdir(config.c_str(), 0755);
    ::mkdir(dir().c_str(), 0755);
    FILE* f = std::fopen(path().c_str(), "w");
    if (!f) return;
    std::fprintf(f, "split_screen=%d\n", split_screen ? 1 : 0);
    std::fprintf(f, "show_art=%d\n", show_art ? 1 : 0);
    std::fprintf(f, "visualizer=%d\n", visualizer ? 1 : 0);
    std::fprintf(f, "web_streamer=%d\n", web_streamer ? 1 : 0);
    std::fprintf(f, "theme=%d\n", theme);
    std::fprintf(f, "icon_set=%d\n", icon_set);
    std::fprintf(f, "now_playing=%d\n", now_playing);
    std::fprintf(f, "animations=%d\n", animations);
    std::fclose(f);
}
