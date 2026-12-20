#pragma once
#include <string>
#include <vector>

struct UiTrack {
    std::string title;
    std::string artist;
    long dur_ms = 0;
};

struct BrowseItem {
    std::string name;
    int count = 0;
};

struct Model {
    enum class Play { Stopped, Playing, Paused };
    Play play = Play::Stopped;
    int index = -1;
    int count = 0;
    long pos_ms = 0;
    long dur_ms = 0;
    int volume = 70;
    bool muted = false;
    int repeat = 0;     // 0 off, 1 all, 2 one
    bool shuffle = false;

    std::string title;
    std::string artist;
    std::string album;
    std::string art_path;   // path to current track's cover image ("" = none)
    std::string web_url;    // web streamer URL when enabled ("" = off)

    std::vector<UiTrack> tracks;
    std::vector<std::string> folders;   // library folders
    std::vector<BrowseItem> browse;     // last BROWSE result (groups to play)
    std::vector<int> viz;               // FFT band levels 0-100
    bool connected = false;

    // Active queue: library indices shown in the song list (empty = all songs).
    std::vector<int> queue;
    std::string queue_kind = "all";     // all | album | artist | folder | playlist
    std::string queue_name;

    int list_size() const { return queue.empty() ? (int)tracks.size() : (int)queue.size(); }
    // Library index of the song at list position `pos` (-1 if out of range).
    int list_at(int pos) const {
        if (pos < 0 || pos >= list_size()) return -1;
        const int idx = queue.empty() ? pos : queue[pos];
        return idx < (int)tracks.size() ? idx : -1;
    }
};

class Client {
public:
    ~Client();

    // Connect to the daemon, spawning `sam-musicd --daemon` if needed.
    bool connect_or_spawn();
    // Re-attach to an already-running daemon after a dropped connection.
    bool reconnect() { return try_connect(); }
    // Spawn the daemon without blocking (for an animated splash loop).
    void spawn() { spawn_daemon(); }

    // Drain pending daemon messages into `model`. Returns true if anything changed.
    bool poll(Model& model);

    void send(const std::string& cmd);

    bool ok() const { return fd_ != -1; }

private:
    bool try_connect();
    void spawn_daemon();
    void apply_line(const std::string& line, Model& model);

    int fd_ = -1;
    std::string inbuf_;
    std::vector<UiTrack> pending_tracks_;
    bool receiving_tracks_ = false;
    std::vector<std::string> pending_folders_;
    bool receiving_folders_ = false;
    std::vector<BrowseItem> pending_browse_;
    bool receiving_browse_ = false;
};
