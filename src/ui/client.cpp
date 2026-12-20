#include "ui/client.hpp"
#include "protocol.h"

#include <cerrno>
#include <chrono>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <sstream>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/un.h>
#include <sys/wait.h>
#include <unistd.h>

Client::~Client() {
    if (fd_ != -1) ::close(fd_);
}

bool Client::try_connect() {
    int fd = ::socket(AF_UNIX, SOCK_STREAM, 0);
    if (fd == -1) return false;
    sockaddr_un addr{};
    addr.sun_family = AF_UNIX;
    const std::string path = proto::socket_path();
    std::strncpy(addr.sun_path, path.c_str(), sizeof(addr.sun_path) - 1);
    if (::connect(fd, (sockaddr*)&addr, sizeof(addr)) != 0) {
        ::close(fd);
        return false;
    }
    int fl = fcntl(fd, F_GETFL, 0);
    if (fl != -1) fcntl(fd, F_SETFL, fl | O_NONBLOCK);
    fd_ = fd;
    return true;
}

void Client::spawn_daemon() {
    // Prefer the daemon that sits next to this binary; else rely on PATH.
    char exe[4096];
    ssize_t n = ::readlink("/proc/self/exe", exe, sizeof(exe) - 1);
    std::string daemon_path = "sam-musicd";
    bool have_path = false;
    if (n > 0) {
        exe[n] = '\0';
        std::string s(exe);
        const size_t slash = s.find_last_of('/');
        if (slash != std::string::npos) {
            std::string cand = s.substr(0, slash + 1) + "sam-musicd";
            struct stat st;
            if (::stat(cand.c_str(), &st) == 0) { daemon_path = cand; have_path = true; }
        }
    }

    pid_t pid = ::fork();
    if (pid == 0) {
        if (have_path) ::execl(daemon_path.c_str(), "sam-musicd", "--daemon", (char*)nullptr);
        ::execlp("sam-musicd", "sam-musicd", "--daemon", (char*)nullptr);
        _exit(127);
    }
    // The daemon double-forks, so our direct child exits almost immediately.
    // Reap it to avoid leaving a zombie; the real daemon reparents to init.
    if (pid > 0) ::waitpid(pid, nullptr, 0);
}

bool Client::connect_or_spawn() {
    if (try_connect()) return true;
    spawn_daemon();
    for (int i = 0; i < 40; ++i) {   // ~4s of retries
        ::usleep(100 * 1000);
        if (try_connect()) return true;
    }
    return false;
}

void Client::send(const std::string& cmd) {
    if (fd_ == -1) return;
    std::string line = cmd + "\n";
    size_t off = 0;
    while (off < line.size()) {
        ssize_t w = ::send(fd_, line.data() + off, line.size() - off, MSG_NOSIGNAL);
        if (w > 0) { off += (size_t)w; continue; }
        if (w == -1 && (errno == EAGAIN || errno == EWOULDBLOCK)) continue;
        ::close(fd_);
        fd_ = -1;
        return;
    }
}

static std::vector<std::string> split_tabs(const std::string& s) {
    std::vector<std::string> out;
    size_t start = 0, tab;
    while ((tab = s.find('\t', start)) != std::string::npos) {
        out.push_back(s.substr(start, tab - start));
        start = tab + 1;
    }
    out.push_back(s.substr(start));
    return out;
}

void Client::apply_line(const std::string& line, Model& model) {
    const size_t sp = line.find(' ');
    const std::string verb = line.substr(0, sp);
    const std::string rest = (sp == std::string::npos) ? "" : line.substr(sp + 1);

    if (verb == "STATE") {
        std::istringstream is(rest);
        std::string state, repeat;
        int idx, count, vol, mute, shuffle;
        long pos, dur;
        if (is >> state >> idx >> count >> pos >> dur >> vol >> mute >> repeat >> shuffle) {
            model.play = state == "playing" ? Model::Play::Playing
                       : state == "paused"  ? Model::Play::Paused
                                            : Model::Play::Stopped;
            model.index = idx;
            model.count = count;
            model.pos_ms = pos;
            model.dur_ms = dur;
            model.volume = vol;
            model.muted = mute != 0;
            model.repeat = repeat == "all" ? 1 : repeat == "one" ? 2 : 0;
            model.shuffle = shuffle != 0;
            int buffering = 0;
            model.buffering = (is >> buffering) && buffering != 0;   // added in v2
            model.connected = true;
        }
    } else if (verb == "META") {
        auto parts = split_tabs(rest);
        model.title = parts.size() > 0 ? parts[0] : "";
        model.artist = parts.size() > 1 ? parts[1] : "";
        model.album = parts.size() > 2 ? parts[2] : "";
    } else if (verb == "ART") {
        model.art_path = rest;  // empty when the track has no embedded art
    } else if (verb == "WEBURL") {
        // "off" = disabled; "on" = enabled but IP unknown; otherwise a URL.
        model.web_url = (rest == "off") ? "" : rest;
    } else if (verb == "CONFIG") {
        std::istringstream is(rest);
        std::string key;
        int v;
        if (is >> key >> v) model.config[key] = v;
    } else if (verb == "SLEEP") {
        const long secs = std::strtol(rest.c_str(), nullptr, 10);
        const long long now = std::chrono::duration_cast<std::chrono::milliseconds>(
            std::chrono::steady_clock::now().time_since_epoch()).count();
        model.sleep_deadline_ms = secs > 0 ? now + secs * 1000LL : 0;
    } else if (verb == "ERROR") {
        model.last_error = rest;
        ++model.error_seq;
    } else if (verb == "SRVRESULT") {
        const size_t sp2 = rest.find(' ');
        model.srv_ok = rest.substr(0, sp2) == "ok";
        model.srv_msg = sp2 == std::string::npos ? "" : rest.substr(sp2 + 1);
        ++model.srv_seq;
    } else if (verb == "SOURCES_BEGIN") {
        receiving_sources_ = true;
        pending_sources_.clear();
    } else if (verb == "SOURCE") {
        if (receiving_sources_) {
            auto p = split_tabs(rest);   // id, type, name, active
            SourceItem s;
            s.id = p.size() > 0 ? p[0] : "";
            s.type = p.size() > 1 ? p[1] : "";
            s.name = p.size() > 2 ? p[2] : "";
            s.active = p.size() > 3 && p[3] == "1";
            pending_sources_.push_back(std::move(s));
        }
    } else if (verb == "SOURCES_END") {
        receiving_sources_ = false;
        model.sources = std::move(pending_sources_);
        pending_sources_.clear();
    } else if (verb == "UPNEXT") {
        model.upnext.clear();
        std::istringstream is(rest);
        int v;
        while (is >> v) model.upnext.push_back(v);
    } else if (verb == "SEARCH_BEGIN") {
        receiving_search_ = true;
        pending_search_.clear();
    } else if (verb == "SEARCH") {
        if (receiving_search_) pending_search_.push_back((int)std::strtol(rest.c_str(), nullptr, 10));
    } else if (verb == "SEARCH_END") {
        receiving_search_ = false;
        model.search = std::move(pending_search_);
        pending_search_.clear();
    } else if (verb == "QUEUE") {
        auto p = split_tabs(rest);   // kind, name, "i i i"
        model.queue_kind = p.size() > 0 && !p[0].empty() ? p[0] : "all";
        model.queue_name = p.size() > 1 ? p[1] : "";
        model.queue.clear();
        if (p.size() > 2) {
            std::istringstream is(p[2]);
            int v;
            while (is >> v) model.queue.push_back(v);
        }
    } else if (verb == "VIZ") {
        model.viz.clear();
        std::istringstream is(rest);
        int v;
        while (is >> v) model.viz.push_back(v);
    } else if (verb == "TRACKS_BEGIN") {
        receiving_tracks_ = true;
        pending_tracks_.clear();
    } else if (verb == "TRACK") {
        if (receiving_tracks_) {
            auto p = split_tabs(rest);   // index, title, artist, dur_ms
            UiTrack t;
            t.title = p.size() > 1 ? p[1] : "";
            t.artist = p.size() > 2 ? p[2] : "";
            t.dur_ms = p.size() > 3 ? std::strtol(p[3].c_str(), nullptr, 10) : 0;
            pending_tracks_.push_back(std::move(t));
        }
    } else if (verb == "TRACKS_END") {
        receiving_tracks_ = false;
        model.tracks = std::move(pending_tracks_);
        pending_tracks_.clear();
        model.connected = true;
    } else if (verb == "FOLDERS_BEGIN") {
        receiving_folders_ = true;
        pending_folders_.clear();
    } else if (verb == "FOLDER") {
        if (receiving_folders_) {
            auto p = split_tabs(rest);   // index, path
            if (p.size() > 1) pending_folders_.push_back(p[1]);
        }
    } else if (verb == "FOLDERS_END") {
        receiving_folders_ = false;
        model.folders = std::move(pending_folders_);
        pending_folders_.clear();
    } else if (verb == "BROWSE_BEGIN") {
        receiving_browse_ = true;
        pending_browse_.clear();
    } else if (verb == "BROWSE") {
        if (receiving_browse_) {
            auto p = split_tabs(rest);   // id, name, count
            BrowseItem b;
            b.name = p.size() > 1 ? p[1] : "";
            b.count = p.size() > 2 ? (int)std::strtol(p[2].c_str(), nullptr, 10) : 0;
            pending_browse_.push_back(std::move(b));
        }
    } else if (verb == "BROWSE_END") {
        receiving_browse_ = false;
        model.browse = std::move(pending_browse_);
        pending_browse_.clear();
    }
}

bool Client::poll(Model& model) {
    if (fd_ == -1) return false;
    bool changed = false;
    char buf[4096];
    for (;;) {
        ssize_t r = ::recv(fd_, buf, sizeof(buf), MSG_DONTWAIT);
        if (r > 0) { inbuf_.append(buf, (size_t)r); changed = true; continue; }
        if (r == 0) {                     // daemon gone
            ::close(fd_);
            fd_ = -1;
            model.connected = false;
            return true;
        }
        if (errno == EAGAIN || errno == EWOULDBLOCK) break;
        ::close(fd_);
        fd_ = -1;
        model.connected = false;
        return true;
    }

    size_t nl;
    while ((nl = inbuf_.find('\n')) != std::string::npos) {
        std::string line = inbuf_.substr(0, nl);
        inbuf_.erase(0, nl + 1);
        if (!line.empty() && line.back() == '\r') line.pop_back();
        if (!line.empty()) apply_line(line, model);
    }
    return changed;
}
