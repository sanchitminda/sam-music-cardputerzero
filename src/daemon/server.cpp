#include "daemon/server.hpp"
#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <cctype>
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
            if (config_.get("headset_button")) player_.start_mic();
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
                if (config_.get("pause_on_unplug")) player_.pause();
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
    config_.load();
    open_jack();
    open_kbd();

    if (!player_.init()) {
        std::fprintf(stderr, "musicd: audio engine init failed\n");
        return false;
    }
    apply_config();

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

    store_.load();
    local_ = std::make_shared<LocalSource>();
    local_->set_folders(folders_);
    radio_ = std::make_shared<RadioSource>();
    radio_->set_stations(store_.stations);
    for (const ServerDef& d : store_.servers) {
        if (d.type == "subsonic") servers_.push_back(std::make_shared<SubsonicSource>(d));
        else if (d.type == "jellyfin") servers_.push_back(std::make_shared<JellyfinSource>(d));
    }
    apply_config();                       // stream quality now that servers exist
    active_ = find_source(store_.active);
    if (!active_) active_ = local_;
    player_.set_resolver([this](const Track& t) { return active_->open_url(t); });

    load_active_library();
    restore_session();
    // Local files and radio always refresh; a server only if "Sync on start" is on
    // (or there is no cached song list yet).
    const bool remote = active_->type() != "local" && active_->type() != "radio";
    if (!remote || config_.get("sync_on_start") || player_.library().empty()) start_scan();
    return true;
}

std::shared_ptr<Source> Server::find_source(const std::string& id) const {
    if (id == "local") return local_;
    if (id == "radio") return radio_;
    for (const auto& s : servers_) if (s->id() == id) return s;
    return nullptr;
}

void Server::load_active_library() {
    // Fast path: the cached song list. Without a cache, local files and radio
    // load quickly enough to do now; a server is left to the background scan.
    std::vector<Track> v;
    const std::string cf = active_->cache_file();
    if (!cf.empty() && load_cache(cf, v) && !v.empty()) {
        player_.set_library(std::move(v));
        return;
    }
    const std::string t = active_->type();
    if (t == "local" || t == "radio") {
        std::string err;
        active_->load_library(v, err);
        if (!cf.empty()) save_cache(cf, v);
    }
    player_.set_library(std::move(v));
}

void Server::use_source(const std::string& id) {
    std::shared_ptr<Source> s = find_source(id);
    if (!s || s == active_) return;
    save_session();
    active_ = s;
    store_.active = id;
    store_.save();
    player_.set_library({});            // stops whatever was playing
    queue_kind_ = "all";
    queue_name_.clear();
    load_active_library();
    restore_session(false);             // only resumes if the last session was on this source
    for (int fd : clients_) send_tracks(fd);
    sync_queue(true);
    push_state(true);
    send_sources(-1);
    start_scan();
}

void Server::send_sources(int fd) {
    std::vector<std::shared_ptr<Source>> all = {local_, radio_};
    for (const auto& s : servers_) all.push_back(s);
    std::ostringstream os;
    os << "SOURCES_BEGIN " << all.size() << '\n';
    for (const auto& s : all)
        os << "SOURCE " << s->id() << '\t' << s->type() << '\t' << sanitize(s->name()) << '\t'
           << (s == active_ ? 1 : 0) << '\n';
    os << "SOURCES_END\n";
    if (fd < 0) broadcast(os.str());
    else send_to(fd, os.str());
}

void Server::add_server(int fd, const std::string& args) {
    // type \t name \t url \t user \t password \t insecure
    std::vector<std::string> f;
    size_t start = 0, tab;
    while ((tab = args.find('\t', start)) != std::string::npos) { f.push_back(args.substr(start, tab - start)); start = tab + 1; }
    f.push_back(args.substr(start));
    if (f.size() < 5) { send_to(fd, "SRVRESULT error missing fields\n"); return; }
    std::string url = f[2];
    if (url.rfind("http://", 0) != 0 && url.rfind("https://", 0) != 0) url = "https://" + url;
    const bool insecure = f.size() > 5 && f[5] == "1";

    ServerDef d;
    std::shared_ptr<Source> src;
    std::string err;
    if (f[0] == "subsonic") {
        d = SubsonicSource::make_def(f[1], url, f[3], f[4], insecure);
        src = std::make_shared<SubsonicSource>(d);
        if (!src->ping(err)) { send_to(fd, "SRVRESULT error " + sanitize(err) + "\n"); return; }
    } else if (f[0] == "jellyfin") {
        if (!JellyfinSource::login(f[1], url, f[3], f[4], insecure, d, err)) {
            send_to(fd, "SRVRESULT error " + sanitize(err) + "\n");
            return;
        }
        src = std::make_shared<JellyfinSource>(d);
    } else {
        send_to(fd, "SRVRESULT error unsupported server type\n");
        return;
    }

    src->set_max_kbps(config_.get("stream_quality"));
    servers_.push_back(src);
    store_.servers.push_back(d);
    store_.save();
    send_sources(-1);
    send_to(fd, "SRVRESULT ok " + d.id + "\n");
}

void Server::remove_server(const std::string& id) {
    auto it = std::find_if(servers_.begin(), servers_.end(),
                           [&](const auto& s) { return s->id() == id; });
    if (it == servers_.end()) return;
    if (*it == active_) use_source("local");
    std::remove((*it)->cache_file().c_str());
    servers_.erase(it);
    store_.servers.erase(std::remove_if(store_.servers.begin(), store_.servers.end(),
                                        [&](const ServerDef& d) { return d.id == id; }),
                         store_.servers.end());
    store_.save();
    send_sources(-1);
}

void Server::save_stations() {
    store_.stations = radio_->stations();
    store_.save();
    if (active_ == radio_) start_scan();
}

void Server::apply_config() {
    player_.set_prev_restart(config_.get("prev_restart"));
    player_.set_buffer_ms(config_.get("stream_buffer") * 1000);
    for (const auto& s : servers_) s->set_max_kbps(config_.get("stream_quality"));
    if (!config_.get("headset_button")) player_.stop_mic();
    else if (jack_present_) player_.start_mic();
}

void Server::set_config(const std::string& key, int value) {
    if (!config_.set(key, value)) return;
    config_.save();
    apply_config();
    broadcast("CONFIG " + key + " " + std::to_string(config_.get(key)) + "\n");
}

void Server::send_config(int fd) {
    std::ostringstream os;
    for (const DaemonConfig::Key& k : DaemonConfig::keys())
        os << "CONFIG " << k.name << ' ' << config_.get(k.name) << '\n';
    const long long left = sleep_end_ms_ ? (sleep_end_ms_ - mono_ms()) / 1000 : 0;
    os << "SLEEP " << (left > 0 ? left : 0) << '\n';
    send_to(fd, os.str());
}

std::vector<int> Server::queue_indices(const std::string& kind, const std::string& name) const {
    const auto& lib = player_.library();
    if (kind == "playlist") {
        for (Group& g : active_->playlists(lib))
            if (g.name == name) return g.indices;
        return {};
    }
    const GroupKind gk = kind == "artist" ? GroupKind::Artist
                       : kind == "folder" ? GroupKind::Folder : GroupKind::Album;
    for (Group& g : group_tracks(lib, gk))
        if (g.name == name) return g.indices;
    return {};
}

void Server::sync_upnext(bool force) {
    const std::vector<int>& u = player_.upnext();
    if (!force && u == last_upnext_) return;
    last_upnext_ = u;
    std::ostringstream os;
    os << "UPNEXT";
    for (int i : u) os << ' ' << i;
    os << '\n';
    broadcast(os.str());
}

void Server::send_search(int fd, const std::string& query) {
    // Every word must appear (case-insensitive) in the title, artist or album.
    auto lower = [](std::string s) {
        for (char& c : s) c = (char)std::tolower((unsigned char)c);
        return s;
    };
    std::vector<std::string> words;
    {
        std::istringstream is(lower(query));
        std::string w;
        while (is >> w) words.push_back(w);
    }
    std::ostringstream body;
    int n = 0;
    if (!words.empty()) {
        const auto& lib = player_.library();
        for (int i = 0; i < (int)lib.size() && n < 100; ++i) {
            const std::string hay = lower(lib[i].title + ' ' + lib[i].artist + ' ' + lib[i].album);
            bool all = true;
            for (const std::string& w : words)
                if (hay.find(w) == std::string::npos) { all = false; break; }
            if (all) { body << "SEARCH " << i << '\n'; ++n; }
        }
    }
    send_to(fd, "SEARCH_BEGIN " + std::to_string(n) + "\n" + body.str() + "SEARCH_END\n");
}

void Server::restore_session(bool startup) {
    session_restored_ = true;
    Session s;
    const bool have = s.load();
    if (!config_.get("resume_session") || !have) {
        if (startup) player_.set_volume(config_.get("default_volume"));
        return;
    }
    if (startup) {
        player_.set_volume(s.volume);
        if (config_.get("resume_modes")) {
            player_.set_shuffle(s.shuffle != 0);
            player_.set_repeat(s.repeat == 1 ? Player::Repeat::All
                             : s.repeat == 2 ? Player::Repeat::One : Player::Repeat::Off);
        }
    }
    if (s.source != active_->id()) return;   // the saved song belongs to another source

    const auto& lib = player_.library();
    int idx = -1;
    for (int i = 0; i < (int)lib.size(); ++i)
        if (lib[i].path == s.track) { idx = i; break; }
    if (idx < 0) {
        // A server's songs may not have loaded yet: try again once they have.
        if (lib.empty()) pending_restore_ = true;
        return;
    }

    if (s.queue_kind != "all") {
        std::vector<int> q = queue_indices(s.queue_kind, s.queue_name);
        if (std::find(q.begin(), q.end(), idx) != q.end()) {
            player_.set_queue(q);
            queue_kind_ = s.queue_kind;
            queue_name_ = s.queue_name;
        }
    }
    player_.cue(idx, config_.get("resume_position") ? s.pos_ms : 0, config_.get("autoplay") != 0);
    for (const std::string& p : s.upnext)
        for (int i = 0; i < (int)lib.size(); ++i)
            if (lib[i].path == p) { player_.upnext_add(i); break; }
    last_queue_ = player_.queue();
}

void Server::save_session() {
    if (!session_restored_) return;   // don't overwrite the saved session before using it
    const Track* t = player_.current();
    if (!t) return;
    const Player::Snapshot snap = player_.snapshot();
    Session s;
    s.track = t->path;
    s.pos_ms = snap.pos_ms;
    s.queue_kind = queue_kind_;
    s.queue_name = queue_name_;
    s.shuffle = snap.shuffle ? 1 : 0;
    s.repeat = snap.repeat == Player::Repeat::All ? 1 : snap.repeat == Player::Repeat::One ? 2 : 0;
    s.volume = snap.volume;
    for (int i : player_.upnext())
        if (i >= 0 && i < (int)player_.library().size()) s.upnext.push_back(player_.library()[i].path);
    s.source = active_->id();
    s.save();
    last_session_save_ms_ = mono_ms();
}

void Server::save_folders() {
    if (local_) local_->set_folders(folders_);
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
    web_shared_.publish_state(js.str(), cover_file_);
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
        for (Group& g : active_->playlists(player_.library())) {
            names.push_back(g.name);
            counts.push_back((int)g.indices.size());
            browse_groups_.push_back(std::move(g.indices));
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
    if (add) active_->pl_add(name, lib[idx]);
    else     active_->pl_remove(name, lib[idx]);

    // Keep an active queue of this playlist in step.
    if (queue_kind_ == "playlist" && queue_name_ == name) {
        player_.set_queue(queue_indices("playlist", name));
        sync_queue(true);
    }
}

void Server::playlist_delete(const std::string& name) {
    if (!active_->pl_delete(name)) return;
    if (queue_kind_ == "playlist" && queue_name_ == name) {
        player_.set_queue({});
        sync_queue(true);
    }
}

void Server::start_scan() {
    if (scan_running_.exchange(true)) return;  // already scanning
    if (scan_thread_.joinable()) scan_thread_.join();
    scan_ready_ = false;
    std::shared_ptr<Source> src = active_;
    scan_source_ = src->id();
    scan_thread_ = std::thread([this, src]() {
        std::vector<Track> v;
        std::string err;
        const bool ok = src->load_library(v, err);
        {
            std::lock_guard<std::mutex> lk(scan_mutex_);
            scan_result_ = std::move(v);
            scan_error_ = ok ? "" : (err.empty() ? "could not load library" : err);
        }
        scan_ready_ = true;
        if (wake_pipe_[1] != -1) { char c = 'x'; (void)!::write(wake_pipe_[1], &c, 1); }
    });
}

void Server::apply_scan_result() {
    if (!scan_ready_) return;
    if (scan_thread_.joinable()) scan_thread_.join();
    std::vector<Track> result;
    std::string err;
    {
        std::lock_guard<std::mutex> lk(scan_mutex_);
        result.swap(scan_result_);
        err = scan_error_;
    }
    scan_ready_ = false;
    scan_running_ = false;

    if (scan_source_ != active_->id()) { start_scan(); return; }   // switched source meanwhile
    if (!err.empty()) { broadcast("ERROR " + sanitize(err) + "\n"); return; }
    if (!library_differs(player_.library(), result)) return;  // nothing changed
    player_.set_library(std::move(result));
    const std::string cf = active_->cache_file();
    if (!cf.empty()) save_cache(cf, player_.library());
    if (pending_restore_) { pending_restore_ = false; restore_session(false); }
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
            apply_cover_result();
        }
        if (jack_idx >= 0 && (pfds[jack_idx].revents & POLLIN)) on_jack();
        if (kbd_idx >= 0 && (pfds[kbd_idx].revents & POLLIN)) on_kbd();

        // Confirm a headphone insertion only once it has persisted (~500ms),
        // so a bouncing jack-detect can't start the mic or trigger a pause.
        if (!jack_present_ && jack_edge_ms_ != 0 && mono_ms() - jack_edge_ms_ > 500) {
            jack_present_ = true;
            jack_edge_ms_ = 0;
            if (config_.get("headset_button")) player_.start_mic();
        }
        for (size_t i = client_start; i < pfds.size(); ++i) {
            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR))
                on_readable(pfds[i].fd);
        }

        drain_web_cmds();        // apply any HTTP-originated playback commands
        player_.tick();
        {
            const std::string e = player_.take_error();
            if (!e.empty()) broadcast("ERROR " + sanitize(e) + "\n");
        }
        sync_queue(false);       // e.g. a pick outside the queue or a rescan cleared it
        sync_upnext(false);
        push_state(false);
        publish_web_state();     // refresh the snapshot the HTTP thread serves

        const int gesture = player_.poll_button();
        if (config_.get("headset_button")) {
            switch (gesture) {  // headset button gestures
                case 1: player_.toggle(); push_state(true); break;  // single = play/pause
                case 2: player_.next();   push_state(true); break;  // double = next
                case 3: player_.prev();   push_state(true); break;  // triple = previous
                default: break;
            }
        }

        const long long now = mono_ms();
        if (sleep_end_ms_ && now >= sleep_end_ms_) {   // sleep timer ran out
            sleep_end_ms_ = 0;
            player_.pause();
            push_state(true);
            broadcast("SLEEP 0\n");
        }

        // Save the session when the song or play state changes, and every 30 s.
        {
            const Player::Snapshot snap = player_.snapshot();

            // Report a play to the server after half the song (or 4 minutes).
            if (snap.index != scrobble_index_) { scrobble_index_ = snap.index; scrobbled_ = false; }
            if (!scrobbled_ && snap.play == Player::Play::Playing && snap.dur_ms > 30000 &&
                snap.pos_ms >= std::min(snap.dur_ms / 2, 240000L)) {
                scrobbled_ = true;
                const Track* t = player_.current();
                if (t && config_.get("scrobble")) active_->scrobble(*t);
            }
            const std::string sig = std::to_string(snap.index) + ':' + std::to_string((int)snap.play) +
                                    ':' + std::to_string(player_.upnext().size());
            const bool playing = snap.play == Player::Play::Playing;
            if (sig != last_session_sig_ || (playing && now - last_session_save_ms_ > 30000)) {
                last_session_sig_ = sig;
                save_session();
            }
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
    save_session();   // exiting (SIGTERM / SIGINT): remember where we were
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
        send_config(fd);
        last_upnext_.clear(); sync_upnext(true);
        send_sources(fd);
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
    else if (cmd == "HELLO")    { send_tracks(fd); send_folders(fd); send_queue(fd); send_config(fd); sync_upnext(true); send_sources(fd); }
    else if (cmd == "SOURCES")  { send_sources(fd); return; }
    else if (cmd == "SRVADD")   { add_server(fd, line.size() > 7 ? line.substr(7) : ""); return; }
    else if (cmd == "SRVREMOVE"){ std::string id; is >> id; remove_server(id); return; }
    else if (cmd == "SRVTEST")  {
        std::string id, err; is >> id;
        for (const auto& s : servers_)
            if (s->id() == id) {
                send_to(fd, s->ping(err) ? "SRVRESULT ok " + id + "\n" : "SRVRESULT error " + sanitize(err) + "\n");
                return;
            }
        send_to(fd, "SRVRESULT error unknown server\n");
        return;
    }
    else if (cmd == "SOURCE")   { std::string op, id; is >> op >> id; if (op == "use") use_source(id); return; }
    else if (cmd == "STATION")  {
        std::string op; is >> op;
        std::vector<Station> st = radio_->stations();
        if (op == "add") {
            const size_t sp = line.find(' ', 8);   // after "STATION add"
            const std::string rest = sp == std::string::npos ? "" : line.substr(sp + 1);
            const size_t tab = rest.find('\t');
            if (tab == std::string::npos) return;
            Station s{rest.substr(0, tab), rest.substr(tab + 1)};
            if (s.name.empty() || (s.url.rfind("http://", 0) != 0 && s.url.rfind("https://", 0) != 0)) {
                send_to(fd, "ERROR Station address must start with http:// or https://\n");
                return;
            }
            st.push_back(std::move(s));
        } else if (op == "remove") {
            int i = -1; is >> i;
            if (i < 0 || i >= (int)st.size()) return;
            st.erase(st.begin() + i);
        } else {
            return;
        }
        radio_->set_stations(std::move(st));
        save_stations();
        return;
    }
    else if (cmd == "SEARCH")   { send_search(fd, line.size() > 7 ? line.substr(7) : ""); return; }
    else if (cmd == "UPNEXT")   {
        std::string op; is >> op;
        int a = -1, b = -1; is >> a >> b;
        if      (op == "add")    player_.upnext_add(a);
        else if (op == "next")   player_.upnext_play_next(a);
        else if (op == "remove") player_.upnext_remove(a);
        else if (op == "move")   player_.upnext_move(a, b);
        else if (op == "jump")   player_.upnext_jump(a);
        else if (op == "clear")  player_.upnext_clear();
        sync_upnext(false);
    }
    else if (cmd == "CONFIG")   { send_config(fd); return; }
    else if (cmd == "SET")      { std::string k; int v; if (is >> k >> v) set_config(k, v); return; }
    else if (cmd == "SLEEP")    {
        int minutes = 0; is >> minutes;
        sleep_end_ms_ = minutes > 0 ? mono_ms() + (long long)minutes * 60000 : 0;
        broadcast("SLEEP " + std::to_string(minutes > 0 ? minutes * 60 : 0) + "\n");
        return;
    }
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
       << ' ' << repeat_str(s.repeat) << ' ' << (s.shuffle ? 1 : 0)
       << ' ' << (s.buffering ? 1 : 0) << '\n';
    std::string state = os.str();

    // Song info. For radio the station's "now playing" title replaces it.
    const Track* t = player_.current();
    std::string meta = "META \t\t\n";
    if (t) {
        if (!s.stream_title.empty())
            meta = "META " + sanitize(s.stream_title) + '\t' + sanitize(t->title) + "\tInternet radio\n";
        else
            meta = "META " + sanitize(t->title) + '\t' + sanitize(t->artist) + '\t'
                   + sanitize(t->album) + '\n';
    }
    if (force || meta != last_meta_) { last_meta_ = meta; broadcast(meta); }

    if (!force && state == last_state_) return;
    last_state_ = state;
    broadcast(state);

    if (s.index != last_index_) {
        last_index_ = s.index;
        update_cover(t);
    } else if (force) {
        broadcast(last_art_);   // e.g. a new client: repeat the current cover, don't refetch
    }
}

void Server::announce_art(const std::string& line) {
    last_art_ = line;
    broadcast(line);
}

void Server::update_cover(const Track* t) {
    const unsigned gen = ++cover_gen_;
    if (!t) { announce_art("ART\n"); return; }
    const std::string file = proto::cover_path() + "-" + std::to_string(++cover_seq_);
    if (!active_->cover_is_remote()) {
        if (active_->fetch_cover(*t, file)) {
            if (!cover_file_.empty()) std::remove(cover_file_.c_str());
            cover_file_ = file;
            announce_art("ART " + file + "\n");
        } else {
            std::remove(file.c_str());
            announce_art("ART\n");
        }
        return;
    }
    // Server cover: show none until the download finishes, then announce it.
    announce_art("ART\n");
    std::shared_ptr<Source> src = active_;
    const Track copy = *t;
    std::thread([this, src, copy, file, gen]() {
        const bool ok = src->fetch_cover(copy, file);
        if (gen != cover_gen_.load()) { std::remove(file.c_str()); return; }   // song changed meanwhile
        {
            std::lock_guard<std::mutex> lk(cover_mu_);
            cover_done_ = true;
            cover_done_gen_ = gen;
            cover_done_ok_ = ok;
            cover_done_file_ = file;
        }
        if (wake_pipe_[1] != -1) { char c = 'c'; (void)!::write(wake_pipe_[1], &c, 1); }
    }).detach();
}

void Server::apply_cover_result() {
    bool ok;
    unsigned gen;
    std::string file;
    {
        std::lock_guard<std::mutex> lk(cover_mu_);
        if (!cover_done_) return;
        cover_done_ = false;
        ok = cover_done_ok_;
        gen = cover_done_gen_;
        file = cover_done_file_;
    }
    if (gen != cover_gen_.load() || !ok) { std::remove(file.c_str()); return; }   // stale or missing
    if (!cover_file_.empty()) std::remove(cover_file_.c_str());
    cover_file_ = file;
    announce_art("ART " + file + "\n");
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
