#include "daemon/source.hpp"
#include "protocol.h"

#include <cjson/cJSON.h>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <sys/stat.h>
#include <system_error>

namespace fs = std::filesystem;

// ---- local ----------------------------------------------------------------

void LocalSource::set_folders(std::vector<std::string> f) {
    std::lock_guard<std::mutex> lk(mu_);
    folders_ = std::move(f);
}

std::vector<std::string> LocalSource::folders() const {
    std::lock_guard<std::mutex> lk(mu_);
    return folders_;
}

bool LocalSource::load_library(std::vector<Track>& out, std::string&) {
    out = scan_folders(folders());
    return true;
}

bool LocalSource::fetch_cover(const Track& t, const std::string& outfile) {
    return extract_cover(t.path, outfile);
}

std::vector<Group> LocalSource::playlists(const std::vector<Track>& lib) {
    std::vector<Group> out;
    for (const std::string& p : find_playlists(folders())) {
        Group g;
        g.name = fs::path(p).stem().string();
        g.indices = resolve_playlist(p, lib);
        if (!g.indices.empty()) out.push_back(std::move(g));
    }
    return out;
}

bool LocalSource::pl_add(const std::string& name, const Track& t) {
    const std::string path = playlist_path_for(folders(), name);
    return !path.empty() && playlist_append(path, t.path);
}

bool LocalSource::pl_remove(const std::string& name, const Track& t) {
    const std::string path = playlist_path_for(folders(), name);
    return !path.empty() && playlist_remove(path, t.path);
}

bool LocalSource::pl_delete(const std::string& name) {
    const std::string path = playlist_path_for(folders(), name);
    std::error_code ec;
    return !path.empty() && fs::exists(path, ec) && fs::remove(path, ec);
}

std::string LocalSource::cache_file() const { return proto::cache_path(); }

// ---- radio ----------------------------------------------------------------

void RadioSource::set_stations(std::vector<Station> s) {
    std::lock_guard<std::mutex> lk(mu_);
    stations_ = std::move(s);
}

std::vector<Station> RadioSource::stations() const {
    std::lock_guard<std::mutex> lk(mu_);
    return stations_;
}

bool RadioSource::load_library(std::vector<Track>& out, std::string&) {
    out.clear();
    for (const Station& st : stations()) {
        Track t;
        t.path = st.url;
        t.id = st.url;
        t.title = st.name;
        t.artist = "Internet radio";
        t.album = "Radio";
        out.push_back(std::move(t));
    }
    return true;
}

// ---- sources.json ---------------------------------------------------------

namespace {

std::string sources_path() {
    const char* h = std::getenv("HOME");
    return std::string(h ? h : ".") + "/.config/SaM-Music/sources.json";
}

// Free, listener-supported stations to start with (the user can remove them).
const Station kDefaultStations[] = {
    {"Radio Paradise", "https://stream.radioparadise.com/mp3-128"},
    {"SomaFM Groove Salad", "http://ice1.somafm.com/groovesalad-128-mp3"},
    {"SomaFM Drone Zone", "http://ice1.somafm.com/dronezone-128-mp3"},
    {"SomaFM Indie Pop Rocks", "http://ice1.somafm.com/indiepop-128-mp3"},
};

std::string json_str(const cJSON* obj, const char* key) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(obj, key);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

} // namespace

void SourcesFile::load() {
    stations.clear();
    bool have_stations = false;
    FILE* f = std::fopen(sources_path().c_str(), "rb");
    if (f) {
        std::string text;
        char buf[4096];
        size_t n;
        while ((n = std::fread(buf, 1, sizeof(buf), f)) > 0) text.append(buf, n);
        std::fclose(f);
        if (cJSON* root = cJSON_Parse(text.c_str())) {
            const std::string a = json_str(root, "active");
            if (!a.empty()) active = a;
            const cJSON* st = cJSON_GetObjectItemCaseSensitive(root, "stations");
            if (cJSON_IsArray(st)) {
                have_stations = true;
                const cJSON* it = nullptr;
                cJSON_ArrayForEach(it, st) {
                    Station s{json_str(it, "name"), json_str(it, "url")};
                    if (!s.url.empty()) stations.push_back(std::move(s));
                }
            }
            servers.clear();
            const cJSON* sv = cJSON_GetObjectItemCaseSensitive(root, "servers");
            if (cJSON_IsArray(sv)) {
                const cJSON* it = nullptr;
                cJSON_ArrayForEach(it, sv) {
                    ServerDef d;
                    d.id = json_str(it, "id");
                    d.type = json_str(it, "type");
                    d.name = json_str(it, "name");
                    d.url = json_str(it, "url");
                    d.user = json_str(it, "user");
                    d.salt = json_str(it, "salt");
                    d.token = json_str(it, "token");
                    d.user_id = json_str(it, "user_id");
                    d.device_id = json_str(it, "device_id");
                    d.insecure = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "insecure"));
                    if (!d.id.empty() && !d.url.empty()) servers.push_back(std::move(d));
                }
            }
            cJSON_Delete(root);
        }
    }
    if (!have_stations)
        for (const Station& s : kDefaultStations) stations.push_back(s);
}

void SourcesFile::save() const {
    cJSON* root = cJSON_CreateObject();
    cJSON_AddStringToObject(root, "active", active.c_str());
    cJSON* st = cJSON_AddArrayToObject(root, "stations");
    for (const Station& s : stations) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "name", s.name.c_str());
        cJSON_AddStringToObject(o, "url", s.url.c_str());
        cJSON_AddItemToArray(st, o);
    }
    cJSON* sv = cJSON_AddArrayToObject(root, "servers");
    for (const ServerDef& d : servers) {
        cJSON* o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", d.id.c_str());
        cJSON_AddStringToObject(o, "type", d.type.c_str());
        cJSON_AddStringToObject(o, "name", d.name.c_str());
        cJSON_AddStringToObject(o, "url", d.url.c_str());
        cJSON_AddStringToObject(o, "user", d.user.c_str());
        cJSON_AddStringToObject(o, "salt", d.salt.c_str());
        cJSON_AddStringToObject(o, "token", d.token.c_str());
        cJSON_AddStringToObject(o, "user_id", d.user_id.c_str());
        cJSON_AddStringToObject(o, "device_id", d.device_id.c_str());
        cJSON_AddBoolToObject(o, "insecure", d.insecure);
        cJSON_AddItemToArray(sv, o);
    }
    char* text = cJSON_Print(root);
    cJSON_Delete(root);
    if (!text) return;

    const std::string path = sources_path();
    std::error_code ec;
    fs::create_directories(fs::path(path).parent_path(), ec);
    const std::string tmp = path + ".tmp";
    if (FILE* f = std::fopen(tmp.c_str(), "w")) {
        ::chmod(tmp.c_str(), 0600);   // will hold server tokens: owner-only
        std::fputs(text, f);
        std::fclose(f);
        fs::rename(tmp, path, ec);
    }
    cJSON_free(text);
}
