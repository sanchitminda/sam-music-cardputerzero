#include "daemon/server.hpp"
#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <cerrno>
#include <chrono>
#include <csignal>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <dirent.h>
#include <fcntl.h>
#include <filesystem>
#include <linux/input.h>
#include <poll.h>
#include <sstream>
#include <sys/ioctl.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <unistd.h>

namespace {
volatile std::sig_atomic_t g_stop = 0;
void on_signal(int) { g_stop = 1; }

std::string sanitize(std::string s) {
    for (char& c : s)
        if (c == '\n' || c == '\r' || c == '\t') c = ' ';
    return s;
}

const char* play_str(Player::Play p) {
    switch (p) {
        case Player::Play::Playing: return "playing";
        case Player::Play::Paused:  return "paused";
        default:                    return "stopped";
    }
}
const char* repeat_str(Player::Repeat r) {
    switch (r) {
        case Player::Repeat::All: return "all";
        case Player::Repeat::One: return "one";
        default:                  return "off";
    }
}
void set_nonblocking(int fd) {
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
}

long long mono_ms() {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        std::chrono::steady_clock::now().time_since_epoch()).count();
}

bool library_differs(const std::vector<Track>& a, const std::vector<Track>& b) {
    if (a.size() != b.size()) return true;
    for (size_t i = 0; i < a.size(); ++i)
        if (a[i].path != b[i].path) return true;
    return false;
}
} // namespace

Server::~Server() {
    if (scan_thread_.joinable()) scan_thread_.join();
    if (wake_pipe_[0] != -1) ::close(wake_pipe_[0]);
    if (wake_pipe_[1] != -1) ::close(wake_pipe_[1]);
    if (jack_fd_ != -1) ::close(jack_fd_);
    if (kbd_fd_ != -1) ::close(kbd_fd_);
    for (int fd : clients_) ::close(fd);
    if (listen_fd_ != -1) ::close(listen_fd_);
    if (!socket_path_.empty()) ::unlink(socket_path_.c_str());
}

void Server::open_jack() {
    jack_fd_ = ::open("/dev/input/by-path/platform-sound-event", O_RDONLY | O_NONBLOCK);
    if (jack_fd_ < 0) {
        DIR* d = ::opendir("/dev/input");
        if (d) {
            struct dirent* e;
            while ((e = ::readdir(d)) != nullptr) {
                if (std::strncmp(e->d_name, "event", 5) != 0) continue;
                std::string p = std::string("/dev/input/") + e->d_name;
                int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK);
                if (fd < 0) continue;
                char name[256] = {0};
                if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 && std::strstr(name, "Headphone")) {
                    jack_fd_ = fd; break;
                }
                ::close(fd);
            }
            ::closedir(d);
        }
    }
    if (jack_fd_ < 0) return;
    // If a headset is already plugged in, begin button monitoring.
    unsigned long sw[ (SW_MAX / (8 * sizeof(unsigned long))) + 1 ] = {0};
    if (ioctl(jack_fd_, EVIOCGSW(sizeof(sw)), sw) >= 0) {
        if (sw[SW_HEADPHONE_INSERT / (8 * sizeof(unsigned long))] &
            (1UL << (SW_HEADPHONE_INSERT % (8 * sizeof(unsigned long))))) {
            jack_present_ = true;
            player_.start_mic();
        }
    }
}

void Server::on_jack() {
    // The jack-detect switch on this codec can bounce (spurious insert->remove
    // pairs). Debounce: an insert is only "confirmed" after it persists ~500ms
    // (done in run()); a remove only pauses if we had a confirmed insertion.
    struct input_event ev;
    while (::read(jack_fd_, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type != EV_SW || ev.code != SW_HEADPHONE_INSERT) continue;
        if (ev.value == 1) {
            jack_edge_ms_ = mono_ms();     // candidate insert; confirmed later
        } else {
            jack_edge_ms_ = 0;             // cancel any unconfirmed insert (bounce)
            if (jack_present_) {           // real unplug after a sustained insert
                jack_present_ = false;
                player_.pause();
                player_.stop_mic();
                push_state(true);
            }
        }
    }
}

void Server::open_kbd() {
    // Open the keyboard read-only (shared, no grab) so media keys work globally —
    // fn+Q = KEY_PLAYPAUSE on this keyboard, plus NEXT/PREVIOUSSONG on neighbors.
    kbd_fd_ = ::open("/dev/input/by-path/platform-3f804000.i2c-event", O_RDONLY | O_NONBLOCK);
    if (kbd_fd_ >= 0) return;
    DIR* d = ::opendir("/dev/input");
    if (!d) return;
    struct dirent* e;
    while ((e = ::readdir(d)) != nullptr) {
        if (std::strncmp(e->d_name, "event", 5) != 0) continue;
        std::string p = std::string("/dev/input/") + e->d_name;
        int fd = ::open(p.c_str(), O_RDONLY | O_NONBLOCK);
        if (fd < 0) continue;
        char name[256] = {0};
        if (ioctl(fd, EVIOCGNAME(sizeof(name) - 1), name) >= 0 &&
            (std::strstr(name, "tca8418") || std::strstr(name, "TCA8418") ||
             std::strstr(name, "keypad")  || std::strstr(name, "Keyboard"))) {
            kbd_fd_ = fd; break;
        }
        ::close(fd);
    }
    ::closedir(d);
}

void Server::on_kbd() {
    struct input_event ev;
    while (::read(kbd_fd_, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type != EV_KEY || ev.value != 1) continue;  // key presses only
        switch (ev.code) {
            case KEY_PLAYPAUSE:    player_.toggle(); push_state(true); break;
            case KEY_NEXTSONG:     player_.next();   push_state(true); break;
            case KEY_PREVIOUSSONG: player_.prev();   push_state(true); break;
            default: break;
        }
    }
}

bool Server::start(const std::string& socket_path) {
    socket_path_ = socket_path;

    int probe = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (probe != -1) {
        sockaddr_un a{};
        a.sun_family = AF_UNIX;
        std::strncpy(a.sun_path, socket_path.c_str(), sizeof(a.sun_path) - 1);
        if (::connect(probe, (sockaddr*)&a, sizeof(a)) == 0) {
            ::close(probe);
            std::fprintf(stderr, "musicd: another instance is already running\n");
            return false;
        }
        ::close(probe);
    }
    ::unlink(socket_path.c_str());

    listen_fd_ = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (listen_fd_ == -1) { std::perror("socket"); return false; }
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    std::strncpy(addr.sun_path, socket_path.c_str(), sizeof(addr.sun_path) - 1);
    if (::bind(listen_fd_, (sockaddr*)&addr, sizeof(addr)) == -1) { std::perror("bind"); return false; }
    if (::listen(listen_fd_, 4) == -1) { std::perror("listen"); return false; }
    set_nonblocking(listen_fd_);

    if (::pipe(wake_pipe_) == 0) set_nonblocking(wake_pipe_[0]);
    open_jack();
    open_kbd();

    if (!player_.init()) {
        std::fprintf(stderr, "musicd: audio engine init failed\n");
        return false;
    }

    // Load the folder list (default to the single music dir on first run).
    {
        FILE* ff = std::fopen(proto::folders_file().c_str(), "r");
        if (ff) {
            char buf[4096];
            while (std::fgets(buf, sizeof(buf), ff)) {
                std::string s(buf);
                while (!s.empty() && (s.back() == '\n' || s.back() == '\r')) s.pop_back();
                if (!s.empty()) folders_.push_back(s);
            }
            std::fclose(ff);
        }
    }
    if (folders_.empty()) folders_.push_back(music_dir_);

    // Fast path: load the cached library instantly. Only do a blocking scan when
    // there is no cache yet (first run). Either way we refresh in the background.
    std::vector<Track> cached;
    if (load_cache(proto::cache_path(), cached) && !cached.empty()) {
        player_.set_library(std::move(cached));
    } else {
        std::vector<Track> v = scan_folders(folders_);
        save_cache(proto::cache_path(), v);
        player_.set_library(std::move(v));
    }
    start_scan();
    return true;
}

void Server::save_folders() {
    const char* h = std::getenv("HOME");
    std::string cfg = std::string(h ? h : ".") + "/.config";
    ::mkdir(cfg.c_str(), 0755);
    ::mkdir((cfg + "/SaM-Music").c_str(), 0755);
    FILE* f = std::fopen(proto::folders_file().c_str(), "w");
    if (!f) return;
    for (const std::string& d : folders_) std::fprintf(f, "%s\n", d.c_str());
    std::fclose(f);
}

void Server::add_folder(const std::string& path) {
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) return;
    if (std::find(folders_.begin(), folders_.end(), path) != folders_.end()) return;
    folders_.push_back(path);
    save_folders();
    broadcast_folders();
    start_scan();
}

void Server::del_folder(const std::string& path) {
    auto it = std::find(folders_.begin(), folders_.end(), path);
    if (it == folders_.end()) return;
    folders_.erase(it);
    save_folders();
    broadcast_folders();
    start_scan();
}

void Server::send_folders(int fd) {
    std::ostringstream os;
    os << "FOLDERS_BEGIN " << folders_.size() << '\n';
    for (size_t i = 0; i < folders_.size(); ++i)
        os << "FOLDER " << i << '\t' << sanitize(folders_[i]) << '\n';
    os << "FOLDERS_END\n";
    send_to(fd, os.str());
}

void Server::broadcast_folders() {
    std::ostringstream os;
    os << "FOLDERS_BEGIN " << folders_.size() << '\n';
    for (size_t i = 0; i < folders_.size(); ++i)
        os << "FOLDER " << i << '\t' << sanitize(folders_[i]) << '\n';
    os << "FOLDERS_END\n";
    broadcast(os.str());
}

static constexpr int kWebPort = 8080;

void Server::web_set(bool on) {
    if (on == web_enabled_) return;
    if (on) {
        std::string updir = folders_.empty() ? music_dir_ : folders_.front();
        web_ = std::make_unique<WebServer>(&web_shared_, kWebPort, updir);
        if (!web_->start()) { web_.reset(); web_enabled_ = false; broadcast_web_url(); return; }
        web_enabled_ = true;
        publish_web_tracks();
        publish_web_state();
        std::string ip = WebServer::local_ip();
        web_url_ = ip.empty() ? std::string("")
                              : "http://" + ip + ":" + std::to_string(kWebPort);
    } else {
        if (web_) { web_->stop(); web_.reset(); }
        web_enabled_ = false;
        web_url_.clear();
    }
    broadcast_web_url();
}

void Server::broadcast_web_url() {
    if (web_enabled_ && !web_url_.empty()) broadcast("WEBURL " + web_url_ + "\n");
    else if (web_enabled_)                 broadcast("WEBURL on\n");
    else                                   broadcast("WEBURL off\n");
}

void Server::publish_web_tracks() {
    if (!web_enabled_) return;
    const auto& lib = player_.library();
    std::vector<WebShared::Entry> out;
    out.reserve(lib.size());
    for (const auto& t : lib) {
        WebShared::Entry e;
        e.title  = t.title.empty() ? t.path : t.title;
        e.artist = t.artist;
        e.path   = t.path;
        e.dur_ms = t.duration_ms;
        out.push_back(std::move(e));
    }
    web_shared_.publish_tracks(std::move(out));
}

void Server::publish_web_state() {
    if (!web_enabled_) return;
    Player::Snapshot s = player_.snapshot();
    const Track* t = player_.current();
    std::ostringstream js;
    auto esc = [](const std::string& in) {
        std::string o;
        for (char c : in) {
            if (c == '"' || c == '\\') { o.push_back('\\'); o.push_back(c); }
            else if (c == '\n' || c == '\r' || c == '\t') o.push_back(' ');
            else o.push_back(c);
        }
        return o;
    };
    js << "{\"state\":\"" << play_str(s.play) << "\",\"index\":" << s.index
       << ",\"count\":" << s.count << ",\"pos\":" << s.pos_ms << ",\"dur\":" << s.dur_ms
       << ",\"volume\":" << s.volume << ",\"muted\":" << (s.muted ? 1 : 0)
       << ",\"repeat\":\"" << repeat_str(s.repeat) << "\",\"shuffle\":" << (s.shuffle ? 1 : 0)
       << ",\"title\":\"" << (t ? esc(t->title) : "") << "\""
       << ",\"artist\":\"" << (t ? esc(t->artist) : "") << "\""
       << ",\"album\":\"" << (t ? esc(t->album) : "") << "\"}";
    web_shared_.publish_state(js.str(), proto::cover_path());
}

void Server::drain_web_cmds() {
    if (!web_enabled_) return;
    std::vector<std::string> cmds = web_shared_.drain();
    for (const std::string& line : cmds) handle_line(-1, line);
}

void Server::send_browse(int fd, const std::string& kind) {
    browse_groups_.clear();
    std::vector<std::string> names;
    std::vector<int> counts;

    if (kind == "playlist") {
        std::vector<std::string> pls = find_playlists(folders_);
        for (const std::string& p : pls) {
            std::vector<int> idx = resolve_playlist(p, player_.library());
            if (idx.empty()) continue;
            std::string name = std::filesystem::path(p).stem().string();
            names.push_back(name);
            counts.push_back((int)idx.size());
            browse_groups_.push_back(std::move(idx));
        }
    } else {
        GroupKind gk = kind == "artist" ? GroupKind::Artist
                     : kind == "folder" ? GroupKind::Folder
                                        : GroupKind::Album;
        std::vector<Group> groups = group_tracks(player_.library(), gk);
        for (Group& g : groups) {
            names.push_back(g.name);
            counts.push_back((int)g.indices.size());
            browse_groups_.push_back(std::move(g.indices));
        }
    }

    std::ostringstream os;
    os << "BROWSE_BEGIN " << kind << ' ' << names.size() << '\n';
    for (size_t i = 0; i < names.size(); ++i)
        os << "BROWSE " << i << '\t' << sanitize(names[i]) << '\t' << counts[i] << '\n';
    os << "BROWSE_END\n";
    send_to(fd, os.str());
    browse_names_ = std::move(names);
    browse_kind_ = kind;
}

void Server::play_group(int id) {
    if (id < 0 || id >= (int)browse_groups_.size()) return;
    player_.play_queue(browse_groups_[id]);
    queue_kind_ = browse_kind_;
    queue_name_ = id < (int)browse_names_.size() ? browse_names_[id] : "";
    sync_queue(true);
    publish_web_tracks();
}

void Server::send_queue(int fd) {
    std::ostringstream os;
    os << "QUEUE " << queue_kind_ << '\t' << sanitize(queue_name_) << '\t';
    const std::vector<int>& q = player_.queue();
    for (size_t i = 0; i < q.size(); ++i) os << (i ? " " : "") << q[i];
    os << '\n';
    if (fd < 0) broadcast(os.str());
    else send_to(fd, os.str());
}

void Server::sync_queue(bool force) {
    const std::vector<int>& q = player_.queue();
    if (!force && q == last_queue_) return;
    if (q.empty()) { queue_kind_ = "all"; queue_name_.clear(); }
    last_queue_ = q;
    send_queue(-1);
}

void Server::playlist_edit(const std::string& args, bool add) {
    const size_t tab = args.find('\t');
    if (tab == std::string::npos) return;
    const int idx = std::atoi(args.substr(0, tab).c_str());
    const std::string name = args.substr(tab + 1);
    const auto& lib = player_.library();
    if (idx < 0 || idx >= (int)lib.size()) return;
    const std::string path = playlist_path_for(folders_, name);
    if (path.empty()) return;
    if (add) playlist_append(path, lib[idx].path);
    else     playlist_remove(path, lib[idx].path);

    // Keep an active queue of this playlist in step with the file.
    const std::string stem = std::filesystem::path(path).stem().string();
    if (queue_kind_ == "playlist" && queue_name_ == stem) {
        player_.set_queue(resolve_playlist(path, lib));
        sync_queue(true);
    }
}

void Server::playlist_delete(const std::string& name) {
    const std::string path = playlist_path_for(folders_, name);
    std::error_code ec;
    if (path.empty() || !std::filesystem::exists(path, ec)) return;
    std::filesystem::remove(path, ec);
    if (queue_kind_ == "playlist" && queue_name_ == name) {
        player_.set_queue({});
        sync_queue(true);
    }
}

void Server::start_scan() {
    if (scan_running_.exchange(true)) return;  // already scanning
    if (scan_thread_.joinable()) scan_thread_.join();
    scan_ready_ = false;
    const std::vector<std::string> dirs = folders_;
    scan_thread_ = std::thread([this, dirs]() {
        std::vector<Track> v = scan_folders(dirs);
        { std::lock_guard<std::mutex> lk(scan_mutex_); scan_result_ = std::move(v); }
        scan_ready_ = true;
        if (wake_pipe_[1] != -1) { char c = 'x'; (void)!::write(wake_pipe_[1], &c, 1); }
    });
}

void Server::apply_scan_result() {
    if (!scan_ready_) return;
    if (scan_thread_.joinable()) scan_thread_.join();
    std::vector<Track> result;
    { std::lock_guard<std::mutex> lk(scan_mutex_); result.swap(scan_result_); }
    scan_ready_ = false;
    scan_running_ = false;

    if (!library_differs(player_.library(), result)) return;  // nothing changed
    player_.set_library(std::move(result));
    save_cache(proto::cache_path(), player_.library());
    publish_web_tracks();
    for (int fd : clients_) send_tracks(fd);
    push_state(true);
}

void Server::run() {
    std::signal(SIGINT, on_signal);
    std::signal(SIGTERM, on_signal);
    std::signal(SIGPIPE, SIG_IGN);

    while (!g_stop) {
        std::vector<pollfd> pfds;
        pfds.push_back({listen_fd_, POLLIN, 0});
        pfds.push_back({wake_pipe_[0], POLLIN, 0});
        int jack_idx = -1;
        if (jack_fd_ >= 0) { jack_idx = (int)pfds.size(); pfds.push_back({jack_fd_, POLLIN, 0}); }
        int kbd_idx = -1;
        if (kbd_fd_ >= 0) { kbd_idx = (int)pfds.size(); pfds.push_back({kbd_fd_, POLLIN, 0}); }
        const size_t client_start = pfds.size();
        for (int fd : clients_) pfds.push_back({fd, POLLIN, 0});

        int n = ::poll(pfds.data(), pfds.size(), viz_enabled_ ? 60 : 200);
        if (n < 0) { if (errno == EINTR) continue; break; }

        if (pfds[0].revents & POLLIN) accept_client();
        if (pfds[1].revents & POLLIN) {
            char buf[64];
            while (::read(wake_pipe_[0], buf, sizeof(buf)) > 0) {}
            apply_scan_result();
        }
        if (jack_idx >= 0 && (pfds[jack_idx].revents & POLLIN)) on_jack();
        if (kbd_idx >= 0 && (pfds[kbd_idx].revents & POLLIN)) on_kbd();

        // Confirm a headphone insertion only once it has persisted (~500ms),
        // so a bouncing jack-detect can't start the mic or trigger a pause.
        if (!jack_present_ && jack_edge_ms_ != 0 && mono_ms() - jack_edge_ms_ > 500) {
            jack_present_ = true;
            jack_edge_ms_ = 0;
            player_.start_mic();
        }
        for (size_t i = client_start; i < pfds.size(); ++i) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
                on_readable(pfds[i].fd);
        }

        drain_web_cmds();        // apply any HTTP-originated playback commands
        player_.tick();
        sync_queue(false);       // e.g. a pick outside the queue or a rescan cleared it
        push_state(false);
        publish_web_state();     // refresh the snapshot the HTTP thread serves

        switch (player_.poll_button()) {  // headset button gestures
            case 1: player_.toggle(); push_state(true); break;  // single = play/pause
            case 2: player_.next();   push_state(true); break;  // double = next
            case 3: player_.prev();   push_state(true); break;  // triple = previous
            default: break;
        }

        if (viz_enabled_ && !clients_.empty() &&
            player_.snapshot().play == Player::Play::Playing) {
            std::vector<int> bands;
            player_.compute_bands(bands, 24);
            std::ostringstream os;
            os << "VIZ";
            for (int v : bands) os << ' ' << v;
            os << '\n';
            broadcast(os.str());
        }
    }
}

void Server::accept_client() {
    for (;;) {
        int fd = ::accept(listen_fd_, nullptr, nullptr);
        if (fd == -1) break;
        set_nonblocking(fd);
        clients_.push_back(fd);
        inbuf_[fd];
        send_tracks(fd);
        send_folders(fd);
        send_queue(fd);
        send_to(fd, web_enabled_ && !web_url_.empty() ? "WEBURL " + web_url_ + "\n"
                    : web_enabled_ ? std::string("WEBURL on\n") : std::string("WEBURL off\n"));
        push_state(true);
    }
}

void Server::drop_client(int fd) {
    ::close(fd);
    clients_.erase(std::remove(clients_.begin(), clients_.end(), fd), clients_.end());
    inbuf_.erase(fd);
}

void Server::on_readable(int fd) {
    char buf[4096];
    for (;;) {
        ssize_t r = ::recv(fd, buf, sizeof(buf), 0);
        if (r > 0) { inbuf_[fd].append(buf, (size_t)r); continue; }
        if (r == 0) { drop_client(fd); return; }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        drop_client(fd);
        return;
    }
    std::string& b = inbuf_[fd];
    size_t nl;
    while ((nl = b.find('\n')) != std::string::npos) {
        std::string line = b.substr(0, nl);
        b.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) handle_line(fd, line);
    }
}

void Server::handle_line(int fd, const std::string& line) {
    std::istringstream is(line);
    std::string cmd;
    is >> cmd;

    if (cmd == "TOGGLE")        player_.toggle();
    else if (cmd == "PLAY")     player_.play();
    else if (cmd == "PAUSE")    player_.pause();
    else if (cmd == "STOP")     player_.stop();
    else if (cmd == "NEXT")     player_.next();
    else if (cmd == "PREV")     player_.prev();
    else if (cmd == "MUTETOGGLE") player_.mute_toggle();
    else if (cmd == "PLAYINDEX") { int i; if (is >> i) player_.play_index(i); }
    else if (cmd == "SEEK")     { double s; if (is >> s) player_.seek_abs(s); }
    else if (cmd == "SEEKREL")  { double d; if (is >> d) player_.seek_rel(d); }
    else if (cmd == "VOL")      { int v; if (is >> v) player_.set_volume(v); }
    else if (cmd == "VOLREL")   { int d; if (is >> d) player_.volume_rel(d); }
    else if (cmd == "REPEAT")   {
        std::string m; is >> m;
        player_.set_repeat(m == "all" ? Player::Repeat::All
                           : m == "one" ? Player::Repeat::One
                           : Player::Repeat::Off);
    }
    else if (cmd == "SHUFFLE")  { std::string m; is >> m; player_.set_shuffle(m == "on"); }
    else if (cmd == "RESCAN")   { start_scan(); }
    else if (cmd == "VIZ")      { std::string m; is >> m; viz_enabled_ = (m == "on"); player_.set_visualizer(viz_enabled_); return; }
    else if (cmd == "WEB")      { std::string m; is >> m; web_set(m == "on"); return; }
    else if (cmd == "WEBURL")   { broadcast_web_url(); return; }
    else if (cmd == "BROWSE")   { std::string k; is >> k; send_browse(fd, k); return; }
    else if (cmd == "PLAYGROUP"){ int id; if (is >> id) play_group(id); }
    else if (cmd == "ALLSONGS") { player_.set_queue({}); sync_queue(true); }
    else if (cmd == "PLADD")    { if (line.size() > 6) playlist_edit(line.substr(6), true); return; }
    else if (cmd == "PLREM")    { if (line.size() > 6) playlist_edit(line.substr(6), false); return; }
    else if (cmd == "PLDELETE") { if (line.size() > 9) playlist_delete(line.substr(9)); return; }
    else if (cmd == "FOLDERS")  { send_folders(fd); return; }
    else if (cmd == "ADDFOLDER"){ if (line.size() > 10) add_folder(line.substr(10)); return; }
    else if (cmd == "DELFOLDER"){ if (line.size() > 10) del_folder(line.substr(10)); return; }
    else if (cmd == "HELLO")    { send_tracks(fd); send_folders(fd); send_queue(fd); }
    push_state(true);
}

void Server::send_to(int fd, const std::string& msg) {
    if (fd < 0) return;  // synthetic fd used for web/internal commands
    size_t off = 0;
    while (off < msg.size()) {
        ssize_t w = ::send(fd, msg.data() + off, msg.size() - off, MSG_NOSIGNAL);
        if (w > 0) { off += (size_t)w; continue; }
        if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        drop_client(fd);
        return;
    }
}

void Server::broadcast(const std::string& msg) {
    std::vector<int> snapshot = clients_;
    for (int fd : snapshot) send_to(fd, msg);
}

void Server::push_state(bool force) {
    Player::Snapshot s = player_.snapshot();
    std::ostringstream os;
    os << "STATE " << play_str(s.play) << ' ' << s.index << ' ' << s.count << ' '
       << s.pos_ms << ' ' << s.dur_ms << ' ' << s.volume << ' ' << (s.muted ? 1 : 0)
       << ' ' << repeat_str(s.repeat) << ' ' << (s.shuffle ? 1 : 0) << '\n';
    std::string state = os.str();

    if (!force && state == last_state_) return;
    last_state_ = state;
    broadcast(state);

    if (s.index != last_index_ || force) {
        last_index_ = s.index;
        const Track* t = player_.current();
        std::string meta = "META \t\t\n";
        if (t) {
            meta = "META " + sanitize(t->title) + '\t' + sanitize(t->artist) + '\t'
                   + sanitize(t->album) + '\n';
        }
        broadcast(meta);

        const std::string cover = proto::cover_path();
        const bool has = t ? extract_cover(t->path, cover) : false;
        broadcast(has ? ("ART " + cover + "\n") : std::string("ART\n"));
    }
}

void Server::send_tracks(int fd) {
    const auto& lib = player_.library();
    std::ostringstream os;
    os << "TRACKS_BEGIN " << lib.size() << '\n';
    for (size_t i = 0; i < lib.size(); ++i) {
        os << "TRACK " << i << '\t' << sanitize(lib[i].title) << '\t'
           << sanitize(lib[i].artist) << '\t' << lib[i].duration_ms << '\n';
    }
    os << "TRACKS_END\n";
    send_to(fd, os.str());
}
