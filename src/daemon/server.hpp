#pragma once
#include "daemon/config.hpp"
#include "daemon/player.hpp"
#include "daemon/source.hpp"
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

    void send_config(int fd);                 // CONFIG lines (+ SLEEP state)
    void apply_config();                      // push settings into the player
    void set_config(const std::string& key, int value);
    void restore_session(bool startup = true);  // startup also restores volume/shuffle/repeat
    void save_session();
    std::vector<int> queue_indices(const std::string& kind, const std::string& name) const;
    void sync_upnext(bool force);             // broadcast UPNEXT when it changes
    void send_search(int fd, const std::string& query);

    // Sources (local library, internet radio, servers).
    std::shared_ptr<Source> find_source(const std::string& id) const;
    void load_active_library();               // cache (or a quick load) for the active source
    void use_source(const std::string& id);
    void send_sources(int fd);
    void save_stations();
    void add_server(int fd, const std::string& args);   // SRVADD
    void remove_server(const std::string& id);
    void update_cover(const Track* t);       // fetch + announce the current song's cover
    void apply_cover_result();               // main thread: a background cover download finished
    void announce_art(const std::string& line);

    std::string music_dir_;
    std::vector<std::string> folders_;   // library roots to scan
    std::vector<std::vector<int>> browse_groups_;  // indices per group from last BROWSE
    std::vector<std::string> browse_names_;        // group names from last BROWSE
    std::string browse_kind_;                      // kind of the last BROWSE
    std::string queue_kind_ = "all";               // what the active queue is
    std::string queue_name_;
    std::vector<int> last_queue_;                  // last broadcast queue
    std::vector<int> last_upnext_;                 // last broadcast Up next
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

    DaemonConfig config_;
    SourcesFile store_;
    std::shared_ptr<LocalSource> local_;
    std::shared_ptr<RadioSource> radio_;
    std::vector<std::shared_ptr<Source>> servers_;   // Navidrome / Jellyfin
    std::shared_ptr<Source> active_;
    std::string last_meta_;          // last META line sent (radio titles change mid-stream)
    bool pending_restore_ = false;   // resume once a server's song list has loaded
    int scrobble_index_ = -2;        // song being timed for a play report
    bool scrobbled_ = false;

    // Cover art: a fresh file per song (so the UI always reloads), downloaded in
    // the background for servers.
    std::string cover_file_;
    std::string last_art_ = "ART\n"; // last ART line, repeated to new clients
    unsigned cover_seq_ = 0;
    std::atomic<unsigned> cover_gen_{0};
    std::mutex cover_mu_;
    bool cover_done_ = false;        // guarded by cover_mu_
    unsigned cover_done_gen_ = 0;
    bool cover_done_ok_ = false;
    std::string cover_done_file_;
    bool session_restored_ = false;
    long long last_session_save_ms_ = 0;
    std::string last_session_sig_;   // track + play state at the last save
    long long sleep_end_ms_ = 0;     // sleep timer deadline (0 = off)

    // Web streamer / NAS (HTTP) — runs on its own thread when enabled.
    WebShared web_shared_;
    std::unique_ptr<WebServer> web_;
    bool web_enabled_ = false;
    std::string web_url_;

    // Background scanning.
    std::thread scan_thread_;
    std::mutex scan_mutex_;
    std::vector<Track> scan_result_;
    std::string scan_source_;          // which source the running scan is for
    std::string scan_error_;
    std::atomic<bool> scan_ready_{false};
    std::atomic<bool> scan_running_{false};
    int wake_pipe_[2] = {-1, -1};
};
