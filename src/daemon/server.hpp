#pragma once
#include "daemon/player.hpp"

#include <atomic>
#include <mutex>
#include <string>
#include <thread>
#include <unordered_map>
#include <vector>

class Server {
public:
    explicit Server(std::string music_dir) : music_dir_(std::move(music_dir)) {}
    ~Server();

    bool start(const std::string& socket_path);
    void run(); // blocks until SIGINT/SIGTERM

private:
    void accept_client();
    void drop_client(int fd);
    void on_readable(int fd);
    void handle_line(int fd, const std::string& line);

    void send_to(int fd, const std::string& msg);
    void broadcast(const std::string& msg);
    void push_state(bool force);
    void send_tracks(int fd);

    void start_scan();          // kick off a background library scan
    void apply_scan_result();   // (main thread) adopt a finished scan

    void open_jack();           // open the headphone-insert switch device
    void on_jack();             // pause playback when headphones are unplugged

    void send_folders(int fd);
    void broadcast_folders();
    void save_folders();
    void add_folder(const std::string& path);
    void del_folder(const std::string& path);

    std::string music_dir_;
    std::vector<std::string> folders_;   // library roots to scan
    int listen_fd_ = -1;
    std::string socket_path_;

    Player player_;
    std::vector<int> clients_;
    std::unordered_map<int, std::string> inbuf_;

    std::string last_state_;
    int last_index_ = -2;
    bool viz_enabled_ = false;   // stream FFT bands to clients
    int jack_fd_ = -1;           // headphone-insert switch device

    // Background scanning.
    std::thread scan_thread_;
    std::mutex scan_mutex_;
    std::vector<Track> scan_result_;
    std::atomic<bool> scan_ready_{false};
    std::atomic<bool> scan_running_{false};
    int wake_pipe_[2] = {-1, -1};
};
