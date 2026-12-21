#pragma once
#include <map>
#include <string>
#include <vector>

// Daemon-owned settings, persisted to ~/.config/SaM-Music/daemon.conf.
// All values are integers (toggles are 0/1); unknown keys are rejected.
class DaemonConfig {
public:
    struct Key { const char* name; int def; int min; int max; };
    static const std::vector<Key>& keys();

    void load();
    void save() const;
    int get(const std::string& key) const;
    bool set(const std::string& key, int value);   // clamps; false if unknown key

private:
    std::map<std::string, int> values_;
};

// Last playback session, persisted to ~/.local/state/SaM-Music/session.
struct Session {
    std::string source = "local";   // which source `track` belongs to
    std::string track;          // track key (local path / stream URL)
    long pos_ms = 0;
    std::string queue_kind = "all";
    std::string queue_name;
    int shuffle = 0;
    int repeat = 0;             // 0 off, 1 all, 2 one
    int volume = 70;
    std::vector<std::string> upnext;   // Up next, as track keys

    bool load();
    void save() const;
};
