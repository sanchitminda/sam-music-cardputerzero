#include "daemon/config.hpp"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

namespace fs = std::filesystem;

namespace {

std::string home() {
    const char* h = std::getenv("HOME");
    return h ? h : ".";
}
std::string config_path() { return home() + "/.config/SaM-Music/daemon.conf"; }
std::string session_path() {
    if (const char* s = std::getenv("XDG_STATE_HOME"))
        if (s[0]) return std::string(s) + "/SaM-Music/session";
    return home() + "/.local/state/SaM-Music/session";
}

// Read "key=value" lines.
std::map<std::string, std::string> read_kv(const std::string& path) {
    std::map<std::string, std::string> out;
    FILE* f = std::fopen(path.c_str(), "r");
    if (!f) return out;
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        const size_t eq = line.find('=');
        if (eq == std::string::npos) continue;
        out[line.substr(0, eq)] = line.substr(eq + 1);
    }
    std::fclose(f);
    return out;
}

// Write via a temp file + rename so a power cut can't leave a half-written file.
void write_kv(const std::string& path, const std::vector<std::pair<std::string, std::string>>& kv) {
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    FILE* f = std::fopen(tmp.c_str(), "w");
    if (!f) return;
    for (const auto& p : kv) std::fprintf(f, "%s=%s\n", p.first.c_str(), p.second.c_str());
    std::fclose(f);
    fs::rename(tmp, path, ec);
}

} // namespace

const std::vector<DaemonConfig::Key>& DaemonConfig::keys() {
    static const std::vector<Key> k = {
        {"resume_session",  1, 0, 1},
        {"resume_position", 1, 0, 1},
        {"resume_modes",    1, 0, 1},    // shuffle + repeat
        {"autoplay",        0, 0, 1},    // keep playing the resumed song on start
        {"default_volume", 70, 0, 100},
        {"volume_step",     5, 1, 20},
        {"seek_step",       5, 1, 60},   // seconds
        {"prev_restart",    3, 0, 30},   // seconds; 0 = Previous always skips back
        {"pause_on_unplug", 1, 0, 1},
        {"headset_button",  1, 0, 1},
        {"stream_buffer",   4, 2, 8},    // seconds of audio buffered for network streams
        {"stream_quality",  0, 0, 320},  // server streams: max kbps (0 = original)
        {"scrobble",        1, 0, 1},    // report played songs to the server
        {"sync_on_start",   1, 0, 1},    // refresh a server's song list at startup
    };
    return k;
}

void DaemonConfig::load() {
    values_.clear();
    for (const Key& k : keys()) values_[k.name] = k.def;
    for (const auto& p : read_kv(config_path())) set(p.first, std::atoi(p.second.c_str()));
}

void DaemonConfig::save() const {
    std::vector<std::pair<std::string, std::string>> kv;
    for (const auto& p : values_) kv.push_back({p.first, std::to_string(p.second)});
    write_kv(config_path(), kv);
}

int DaemonConfig::get(const std::string& key) const {
    auto it = values_.find(key);
    if (it != values_.end()) return it->second;
    for (const Key& k : keys()) if (key == k.name) return k.def;
    return 0;
}

bool DaemonConfig::set(const std::string& key, int value) {
    for (const Key& k : keys()) {
        if (key != k.name) continue;
        values_[key] = std::clamp(value, k.min, k.max);
        return true;
    }
    return false;
}

bool Session::load() {
    const auto kv = read_kv(session_path());
    if (kv.empty()) return false;
    auto str = [&](const char* k) { auto it = kv.find(k); return it == kv.end() ? std::string() : it->second; };
    auto num = [&](const char* k, long d) { auto it = kv.find(k); return it == kv.end() ? d : std::atol(it->second.c_str()); };
    track = str("track");
    source = str("source");
    if (source.empty()) source = "local";   // sessions saved before sources existed
    pos_ms = num("pos_ms", 0);
    queue_kind = str("queue_kind");
    if (queue_kind.empty()) queue_kind = "all";
    queue_name = str("queue_name");
    shuffle = (int)num("shuffle", 0);
    repeat = (int)num("repeat", 0);
    volume = (int)num("volume", 70);
    upnext.clear();
    const std::string un = str("upnext");
    size_t start = 0;
    while (start < un.size()) {              // tab-separated paths
        size_t tab = un.find('\t', start);
        if (tab == std::string::npos) tab = un.size();
        if (tab > start) upnext.push_back(un.substr(start, tab - start));
        start = tab + 1;
    }
    return !track.empty();
}

void Session::save() const {
    std::string un;
    for (size_t i = 0; i < upnext.size(); ++i) un += (i ? "\t" : "") + upnext[i];
    write_kv(session_path(), {
        {"source", source},
        {"track", track},
        {"pos_ms", std::to_string(pos_ms)},
        {"queue_kind", queue_kind},
        {"queue_name", queue_name},
        {"shuffle", std::to_string(shuffle)},
        {"repeat", std::to_string(repeat)},
        {"volume", std::to_string(volume)},
        {"upnext", un},
    });
}
