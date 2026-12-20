#pragma once
// Tiny dependency-free HTTP/1.1 server embedded in the daemon. Kept deliberately
// small (plain POSIX sockets, no heavy headers) so it compiles light on the
// low-RAM device. Runs on its own thread; it never touches the Player directly.
// Instead it reads a published snapshot and queues text commands that the main
// loop drains and applies, so all playback state stays single-threaded.

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

// Thread-safe bridge between the HTTP thread and the daemon main loop.
struct WebShared {
    struct Entry {
        std::string title;
        std::string artist;
        std::string path;
        long dur_ms = 0;
    };

    std::mutex mtx;
    std::vector<Entry> tracks;        // published library snapshot (with paths)
    std::string state_json;           // current playback state, JSON object body
    std::string cover_path;           // current track cover image file ("" = none)
    std::vector<std::string> cmds;    // commands queued for the main loop

    void publish_tracks(std::vector<Entry> t) {
        std::lock_guard<std::mutex> lk(mtx);
        tracks = std::move(t);
    }
    void publish_state(std::string s, std::string cover) {
        std::lock_guard<std::mutex> lk(mtx);
        state_json = std::move(s);
        cover_path = std::move(cover);
    }
    void push_cmd(std::string c) {
        std::lock_guard<std::mutex> lk(mtx);
        cmds.push_back(std::move(c));
    }
    std::vector<std::string> drain() {
        std::lock_guard<std::mutex> lk(mtx);
        std::vector<std::string> v;
        v.swap(cmds);
        return v;
    }
};

class WebServer {
public:
    WebServer(WebShared* shared, int port, std::string upload_dir)
        : shared_(shared), port_(port), upload_dir_(std::move(upload_dir)) {}
    ~WebServer();

    bool start();
    void stop();
    bool running() const { return running_.load(); }
    int port() const { return port_; }

    // Best-guess LAN IPv4 address of this host ("" if none found).
    static std::string local_ip();

private:
    void loop();
    void handle(int cfd);

    WebShared* shared_;
    int port_;
    std::string upload_dir_;
    int listen_fd_ = -1;
    std::thread thread_;
    std::atomic<bool> running_{false};
    std::atomic<bool> stop_{false};
};
