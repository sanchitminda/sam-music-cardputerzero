#pragma once
#include "daemon/player.hpp"
#include "daemon/webserver.hpp"

#include <atomic>
#include <memory>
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

    void open_kbd();            // open the keyboard for global media-key control
    void on_kbd();              // toggle/next/prev on fn+Q media keys from any screen

    void send_folders(int fd);
    void broadcast_folders();
    void save_folders();
    void add_folder(const std::string& path);
    void del_folder(const std::string& path);

    void web_set(bool on);          // start/stop the HTTP streamer
    void publish_web_tracks();      // push the library snapshot to the HTTP thread
    void publish_web_state();       // push current playback state to the HTTP thread
    void drain_web_cmds();          // apply queued HTTP-originated commands
    void broadcast_web_url();       // tell UI clients the streamer URL (or "off")

    void send_browse(int fd, const std::string& kind);  // list albums/artists/folders/playlists
    void play_group(int id);        // play the id'th group from the last browse as a queue
    void sync_queue(bool force);    // broadcast QUEUE when the active queue changes
    void send_queue(int fd);
    void playlist_edit(const std::string& args, bool add);  // PLADD / PLREM
    void playlist_delete(const std::string& name);

    std::string music_dir_;
    std::vector<std::string> folders_;   // library roots to scan
    std::vector<std::vector<int>> browse_groups_;  // indices per group from last BROWSE
    std::vector<std::string> browse_names_;        // group names from last BROWSE
    std::string browse_kind_;                      // kind of the last BROWSE
    std::string queue_kind_ = "all";               // what the active queue is
    std::string queue_name_;
    std::vector<int> last_queue_;                  // last broadcast queue
    int listen_fd_ = -1;
    std::string socket_path_;

    Player player_;
    std::vector<int> clients_;
    std::unordered_map<int, std::string> inbuf_;

    std::string last_state_;
    int last_index_ = -2;
    bool viz_enabled_ = false;   // stream FFT bands to clients
    int jack_fd_ = -1;           // headphone-insert switch device
    int kbd_fd_ = -1;            // keyboard (for global fn+Q media keys)
    long long jack_edge_ms_ = 0; // time of last (unconfirmed) insert edge
    bool jack_present_ = false;  // debounced "headphones inserted" state

    // Web streamer / NAS (HTTP) — runs on its own thread when enabled.
    WebShared web_shared_;
    std::unique_ptr<WebServer> web_;
    bool web_enabled_ = false;
    std::string web_url_;

    // Background scanning.
    std::thread scan_thread_;
    std::mutex scan_mutex_;
    std::vector<Track> scan_result_;
    std::atomic<bool> scan_ready_{false};
    std::atomic<bool> scan_running_{false};
    int wake_pipe_[2] = {-1, -1};
};
