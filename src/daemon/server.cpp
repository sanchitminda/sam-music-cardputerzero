#include "daemon/server.hpp"
#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <cerrno>
#include <csignal>
#include <cstdio>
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
            (1UL << (SW_HEADPHONE_INSERT % (8 * sizeof(unsigned long)))))
            player_.start_mic();
    }
}

void Server::on_jack() {
    struct input_event ev;
    while (::read(jack_fd_, &ev, sizeof(ev)) == (ssize_t)sizeof(ev)) {
        if (ev.type != EV_SW || ev.code != SW_HEADPHONE_INSERT) continue;
        if (ev.value == 0) {
            // Unplugged: pause and stop listening to the mic.
            player_.pause();
            player_.stop_mic();
            push_state(true);
        } else {
            // Plugged in: start watching the headset button.
            player_.start_mic();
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
        for (size_t i = client_start; i < pfds.size(); ++i) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
                on_readable(pfds[i].fd);
        }

        player_.tick();
        push_state(false);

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
    else if (cmd == "FOLDERS")  { send_folders(fd); return; }
    else if (cmd == "ADDFOLDER"){ if (line.size() > 10) add_folder(line.substr(10)); return; }
    else if (cmd == "DELFOLDER"){ if (line.size() > 10) del_folder(line.substr(10)); return; }
    else if (cmd == "HELLO")    { send_tracks(fd); send_folders(fd); }
    push_state(true);
}

void Server::send_to(int fd, const std::string& msg) {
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
