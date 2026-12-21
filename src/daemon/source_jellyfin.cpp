#include "daemon/http.hpp"
#include "daemon/source.hpp"

#include <cjson/cJSON.h>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unordered_map>

namespace {

constexpr int kPage = 500;   // songs per request

std::string random_hex(size_t bytes) {
    static const char* h = "0123456789abcdef";
    unsigned char buf[32] = {0};
    if (FILE* f = std::fopen("/dev/urandom", "rb")) {
        (void)!std::fread(buf, 1, bytes, f);
        std::fclose(f);
    }
    std::string s;
    for (size_t i = 0; i < bytes; ++i) { s.push_back(h[buf[i] >> 4]); s.push_back(h[buf[i] & 15]); }
    return s;
}

std::string jstr(const cJSON* o, const char* k) {
    const cJSON* v = o ? cJSON_GetObjectItemCaseSensitive(o, k) : nullptr;
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

// Jellyfin's client identification; `token` empty when logging in.
std::string auth_header(const std::string& device_id, const std::string& token) {
    std::string h = "Authorization: MediaBrowser Client=\"SaM Music\", Device=\"CardputerZero\", DeviceId=\"" +
                    device_id + "\", Version=\"2.0.1\"";
    if (!token.empty()) h += ", Token=\"" + token + "\"";
    return h;
}

// Parse a JSON reply or explain why it failed.
cJSON* parse(const HttpResult& r, std::string& err) {
    if (r.status == 0) { err = r.error.empty() ? "server unreachable" : r.error; return nullptr; }
    if (r.status == 401) { err = "wrong username or password (or login expired)"; return nullptr; }
    if (r.status < 200 || r.status >= 300) { err = "server error " + std::to_string(r.status); return nullptr; }
    if (r.body.empty()) return cJSON_CreateObject();   // e.g. 204 No Content
    cJSON* root = cJSON_Parse(r.body.c_str());
    if (!root) err = "not a Jellyfin server";
    return root;
}

} // namespace

bool JellyfinSource::login(const std::string& name, const std::string& url, const std::string& user,
                           const std::string& password, bool insecure, ServerDef& out, std::string& err) {
    ServerDef d;
    d.id = "srv-" + random_hex(4);
    d.type = "jellyfin";
    d.name = name.empty() ? "Jellyfin" : name;
    d.url = url;
    while (!d.url.empty() && d.url.back() == '/') d.url.pop_back();
    d.user = user;
    d.insecure = insecure;
    d.device_id = "sam-music-" + random_hex(6);

    cJSON* body = cJSON_CreateObject();
    cJSON_AddStringToObject(body, "Username", user.c_str());
    cJSON_AddStringToObject(body, "Pw", password.c_str());
    char* json = cJSON_PrintUnformatted(body);
    cJSON_Delete(body);
    const HttpResult r = http_request("POST", d.url + "/Users/AuthenticateByName", json ? json : "{}",
                                      {auth_header(d.device_id, "")}, insecure, 15);
    cJSON_free(json);

    cJSON* root = parse(r, err);
    if (!root) return false;
    d.token = jstr(root, "AccessToken");
    d.user_id = jstr(cJSON_GetObjectItemCaseSensitive(root, "User"), "Id");
    cJSON_Delete(root);
    if (d.token.empty() || d.user_id.empty()) { err = "login failed"; return false; }
    out = std::move(d);
    return true;
}

std::vector<std::string> JellyfinSource::headers() const { return {auth_header(d_.device_id, d_.token)}; }

bool JellyfinSource::ping(std::string& err) const {
    cJSON* root = parse(http_request("GET", d_.url + "/Users/" + d_.user_id, "", headers(), d_.insecure, 10), err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool JellyfinSource::load_library(std::vector<Track>& out, std::string& err) {
    out.clear();
    for (int start = 0;; start += kPage) {
        const std::string url = d_.url + "/Users/" + d_.user_id +
            "/Items?IncludeItemTypes=Audio&Recursive=true&SortBy=SortName&StartIndex=" +
            std::to_string(start) + "&Limit=" + std::to_string(kPage);
        cJSON* root = parse(http_request("GET", url, "", headers(), d_.insecure, 30), err);
        if (!root) return false;
        int got = 0;
        const cJSON* items = cJSON_GetObjectItemCaseSensitive(root, "Items");
        const cJSON* it = nullptr;
        cJSON_ArrayForEach(it, items) {
            Track t;
            t.id = jstr(it, "Id");
            if (t.id.empty()) continue;
            t.path = "jellyfin:" + t.id;        // stable key; no credentials in it
            t.title = jstr(it, "Name");
            t.album = jstr(it, "Album");
            t.artist = jstr(it, "AlbumArtist");
            const cJSON* artists = cJSON_GetObjectItemCaseSensitive(it, "Artists");
            if (cJSON_IsArray(artists) && cJSON_GetArraySize(artists) > 0) {
                const cJSON* a0 = cJSON_GetArrayItem(artists, 0);
                if (cJSON_IsString(a0)) t.artist = a0->valuestring;
            }
            const cJSON* ticks = cJSON_GetObjectItemCaseSensitive(it, "RunTimeTicks");
            if (cJSON_IsNumber(ticks)) t.duration_ms = (long)(ticks->valuedouble / 10000.0);
            const cJSON* tags = cJSON_GetObjectItemCaseSensitive(it, "ImageTags");
            if (!jstr(tags, "Primary").empty()) t.art = t.id;
            else if (!jstr(it, "AlbumPrimaryImageTag").empty()) t.art = jstr(it, "AlbumId");
            if (t.title.empty()) t.title = "Unknown";
            out.push_back(std::move(t));
            ++got;
        }
        cJSON_Delete(root);
        if (got < kPage) break;
    }
    return true;
}

std::string JellyfinSource::open_url(const Track& t) const {
    const std::string key = "&api_key=" + url_encode(d_.token);
    if (max_kbps_ <= 0)
        return d_.url + "/Audio/" + url_encode(t.id) + "/stream?static=true" + key;
    return d_.url + "/Audio/" + url_encode(t.id) + "/universal?UserId=" + url_encode(d_.user_id) +
           "&DeviceId=" + url_encode(d_.device_id) + "&MaxStreamingBitrate=" + std::to_string(max_kbps_ * 1000) +
           "&Container=mp3,aac,m4a,flac,ogg,opus,wav&TranscodingContainer=mp3&TranscodingProtocol=http"
           "&AudioCodec=mp3" + key;
}

bool JellyfinSource::fetch_cover(const Track& t, const std::string& outfile) {
    if (t.art.empty()) return false;
    std::string err;
    return http_download(d_.url + "/Items/" + url_encode(t.art) + "/Images/Primary?maxHeight=160&quality=85&api_key=" +
                             url_encode(d_.token),
                         outfile, d_.insecure, err);
}

std::vector<Group> JellyfinSource::playlists(const std::vector<Track>& lib) {
    std::unordered_map<std::string, int> by_id;
    for (int i = 0; i < (int)lib.size(); ++i) by_id[lib[i].id] = i;
    std::vector<Group> out;
    std::string err;
    cJSON* root = parse(http_request("GET", d_.url + "/Users/" + d_.user_id +
                                         "/Items?IncludeItemTypes=Playlist&Recursive=true",
                                     "", headers(), d_.insecure, 15), err);
    if (!root) return out;
    std::vector<std::pair<std::string, std::string>> pls;   // id, name
    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "Items"))
        pls.push_back({jstr(it, "Id"), jstr(it, "Name")});
    cJSON_Delete(root);

    for (const auto& p : pls) {
        cJSON* r2 = parse(http_request("GET", d_.url + "/Playlists/" + url_encode(p.first) + "/Items?UserId=" +
                                           url_encode(d_.user_id), "", headers(), d_.insecure, 15), err);
        if (!r2) continue;
        Group g;
        g.name = p.second;
        const cJSON* e = nullptr;
        cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(r2, "Items")) {
            auto f = by_id.find(jstr(e, "Id"));
            if (f != by_id.end()) g.indices.push_back(f->second);
        }
        cJSON_Delete(r2);
        if (!g.indices.empty()) out.push_back(std::move(g));
    }
    return out;
}

std::string JellyfinSource::playlist_id(const std::string& name) const {
    std::string err;
    cJSON* root = parse(http_request("GET", d_.url + "/Users/" + d_.user_id +
                                         "/Items?IncludeItemTypes=Playlist&Recursive=true",
                                     "", headers(), d_.insecure, 15), err);
    if (!root) return "";
    std::string id;
    const cJSON* it = nullptr;
    cJSON_ArrayForEach(it, cJSON_GetObjectItemCaseSensitive(root, "Items"))
        if (id.empty() && jstr(it, "Name") == name) id = jstr(it, "Id");
    cJSON_Delete(root);
    return id;
}

bool JellyfinSource::pl_add(const std::string& name, const Track& t) {
    std::string err;
    const std::string pid = playlist_id(name);
    HttpResult r;
    if (pid.empty()) {
        cJSON* body = cJSON_CreateObject();
        cJSON_AddStringToObject(body, "Name", name.c_str());
        cJSON* ids = cJSON_AddArrayToObject(body, "Ids");
        cJSON_AddItemToArray(ids, cJSON_CreateString(t.id.c_str()));
        cJSON_AddStringToObject(body, "UserId", d_.user_id.c_str());
        cJSON_AddStringToObject(body, "MediaType", "Audio");
        char* json = cJSON_PrintUnformatted(body);
        cJSON_Delete(body);
        r = http_request("POST", d_.url + "/Playlists", json ? json : "{}", headers(), d_.insecure, 15);
        cJSON_free(json);
    } else {
        r = http_request("POST", d_.url + "/Playlists/" + url_encode(pid) + "/Items?Ids=" + url_encode(t.id) +
                                     "&UserId=" + url_encode(d_.user_id), "", headers(), d_.insecure, 15);
    }
    cJSON* root = parse(r, err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool JellyfinSource::pl_remove(const std::string& name, const Track& t) {
    std::string err;
    const std::string pid = playlist_id(name);
    if (pid.empty()) return false;
    cJSON* root = parse(http_request("GET", d_.url + "/Playlists/" + url_encode(pid) + "/Items?UserId=" +
                                         url_encode(d_.user_id), "", headers(), d_.insecure, 15), err);
    if (!root) return false;
    std::string entry;
    const cJSON* e = nullptr;
    cJSON_ArrayForEach(e, cJSON_GetObjectItemCaseSensitive(root, "Items"))
        if (entry.empty() && jstr(e, "Id") == t.id) entry = jstr(e, "PlaylistItemId");
    cJSON_Delete(root);
    if (entry.empty()) return false;
    root = parse(http_request("DELETE", d_.url + "/Playlists/" + url_encode(pid) + "/Items?EntryIds=" +
                                            url_encode(entry), "", headers(), d_.insecure, 15), err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool JellyfinSource::pl_delete(const std::string& name) {
    std::string err;
    const std::string pid = playlist_id(name);
    if (pid.empty()) return false;
    cJSON* root = parse(http_request("DELETE", d_.url + "/Items/" + url_encode(pid), "", headers(),
                                     d_.insecure, 15), err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

void JellyfinSource::scrobble(const Track& t) const {
    const std::string url = d_.url + "/Users/" + url_encode(d_.user_id) + "/PlayedItems/" + url_encode(t.id);
    const std::vector<std::string> h = headers();
    const bool insecure = d_.insecure;
    std::thread([url, h, insecure]() { http_request("POST", url, "", h, insecure, 15); }).detach();
}

std::string JellyfinSource::cache_file() const {
    const char* h = std::getenv("HOME");
    return std::string(h ? h : ".") + "/.cache/SaM-Music/" + d_.id + ".tsv";
}
