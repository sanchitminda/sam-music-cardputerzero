#include "daemon/http.hpp"
#include "daemon/source.hpp"

#include <cjson/cJSON.h>
#include <cstdio>
#include <cstdlib>
#include <thread>
#include <unordered_map>

extern "C" {
#include <libavutil/md5.h>
}

namespace {

constexpr int kPage = 500;   // songs per search3 request

std::string hex(const unsigned char* p, size_t n) {
    static const char* h = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) { s.push_back(h[p[i] >> 4]); s.push_back(h[p[i] & 15]); }
    return s;
}

std::string random_hex(size_t bytes) {
    unsigned char buf[32] = {0};
    if (FILE* f = std::fopen("/dev/urandom", "rb")) {
        (void)!std::fread(buf, 1, bytes, f);
        std::fclose(f);
    }
    return hex(buf, bytes);
}

std::string jstr(const cJSON* o, const char* k) {
    const cJSON* v = cJSON_GetObjectItemCaseSensitive(o, k);
    if (cJSON_IsString(v) && v->valuestring) return v->valuestring;
    if (cJSON_IsNumber(v)) return std::to_string((long long)v->valuedouble);
    return "";
}

// Parse a Subsonic reply. Returns the JSON root (caller frees) and points
// `resp` at "subsonic-response", or nullptr + `err`.
cJSON* parse(const HttpResult& r, const cJSON*& resp, std::string& err) {
    if (r.status == 0) { err = r.error.empty() ? "server unreachable" : r.error; return nullptr; }
    if (r.status == 401 || r.status == 403) { err = "wrong username or password"; return nullptr; }
    if (r.status != 200) { err = "server error " + std::to_string(r.status); return nullptr; }
    cJSON* root = cJSON_Parse(r.body.c_str());
    if (!root) { err = "not a Subsonic server"; return nullptr; }
    resp = cJSON_GetObjectItemCaseSensitive(root, "subsonic-response");
    if (!resp) { cJSON_Delete(root); err = "not a Subsonic server"; return nullptr; }
    if (jstr(resp, "status") != "ok") {
        const cJSON* e = cJSON_GetObjectItemCaseSensitive(resp, "error");
        const cJSON* c = e ? cJSON_GetObjectItemCaseSensitive(e, "code") : nullptr;
        const int code = cJSON_IsNumber(c) ? c->valueint : 0;
        err = code == 40 || code == 41 ? "wrong username or password"
            : e ? jstr(e, "message") : "request failed";
        if (err.empty()) err = "request failed";
        cJSON_Delete(root);
        return nullptr;
    }
    return root;
}

// An array that Subsonic may send as a single object when it has one element.
template <typename Fn>
void each(const cJSON* parent, const char* key, Fn fn) {
    const cJSON* a = parent ? cJSON_GetObjectItemCaseSensitive(parent, key) : nullptr;
    if (cJSON_IsArray(a)) { const cJSON* it = nullptr; cJSON_ArrayForEach(it, a) fn(it); }
    else if (cJSON_IsObject(a)) fn(a);
}

} // namespace

ServerDef SubsonicSource::make_def(const std::string& name, const std::string& url,
                                   const std::string& user, const std::string& password,
                                   bool insecure) {
    ServerDef d;
    d.id = "srv-" + random_hex(4);
    d.type = "subsonic";
    d.name = name.empty() ? "Navidrome" : name;
    d.url = url;
    while (!d.url.empty() && d.url.back() == '/') d.url.pop_back();
    d.user = user;
    d.insecure = insecure;
    d.salt = random_hex(6);
    unsigned char md5[16];
    const std::string in = password + d.salt;
    av_md5_sum(md5, (const uint8_t*)in.data(), (int)in.size());
    d.token = hex(md5, 16);
    return d;
}

std::string SubsonicSource::api(const std::string& method, const std::string& params) const {
    return d_.url + "/rest/" + method + "?u=" + url_encode(d_.user) + "&t=" + d_.token +
           "&s=" + d_.salt + "&v=1.16.1&c=sam-music&f=json" + params;
}

bool SubsonicSource::ping(std::string& err) const {
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(api("ping"), d_.insecure, 10), resp, err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool SubsonicSource::load_library(std::vector<Track>& out, std::string& err) {
    out.clear();
    for (int offset = 0;; offset += kPage) {
        const cJSON* resp = nullptr;
        cJSON* root = parse(http_get(api("search3", "&query=&artistCount=0&albumCount=0&songCount=" +
                                                    std::to_string(kPage) + "&songOffset=" +
                                                    std::to_string(offset)),
                                     d_.insecure, 30),
                            resp, err);
        if (!root) return false;
        int got = 0;
        each(cJSON_GetObjectItemCaseSensitive(resp, "searchResult3"), "song", [&](const cJSON* s) {
            Track t;
            t.id = jstr(s, "id");
            if (t.id.empty()) return;
            t.path = "subsonic:" + t.id;          // stable key; no credentials in it
            t.title = jstr(s, "title");
            t.artist = jstr(s, "artist");
            t.album = jstr(s, "album");
            t.art = jstr(s, "coverArt");
            t.duration_ms = std::atol(jstr(s, "duration").c_str()) * 1000L;
            if (t.title.empty()) t.title = "Unknown";
            out.push_back(std::move(t));
            ++got;
        });
        cJSON_Delete(root);
        if (got < kPage) break;
    }
    return true;
}

std::string SubsonicSource::open_url(const Track& t) const {
    std::string q = "&id=" + url_encode(t.id);
    q += max_kbps_ > 0 ? "&maxBitRate=" + std::to_string(max_kbps_) + "&format=mp3" : "&format=raw";
    return api("stream", q);
}

bool SubsonicSource::fetch_cover(const Track& t, const std::string& outfile) {
    if (t.art.empty()) return false;
    std::string err;
    return http_download(api("getCoverArt", "&id=" + url_encode(t.art) + "&size=160"), outfile,
                         d_.insecure, err);
}

std::vector<Group> SubsonicSource::playlists(const std::vector<Track>& lib) {
    std::unordered_map<std::string, int> by_id;
    for (int i = 0; i < (int)lib.size(); ++i) by_id[lib[i].id] = i;

    std::vector<Group> out;
    std::string err;
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(api("getPlaylists"), d_.insecure, 15), resp, err);
    if (!root) return out;
    std::vector<std::pair<std::string, std::string>> pls;   // id, name
    each(cJSON_GetObjectItemCaseSensitive(resp, "playlists"), "playlist", [&](const cJSON* p) {
        pls.push_back({jstr(p, "id"), jstr(p, "name")});
    });
    cJSON_Delete(root);

    for (const auto& p : pls) {
        const cJSON* r2 = nullptr;
        cJSON* root2 = parse(http_get(api("getPlaylist", "&id=" + url_encode(p.first)), d_.insecure, 15),
                             r2, err);
        if (!root2) continue;
        Group g;
        g.name = p.second;
        each(cJSON_GetObjectItemCaseSensitive(r2, "playlist"), "entry", [&](const cJSON* e) {
            auto it = by_id.find(jstr(e, "id"));
            if (it != by_id.end()) g.indices.push_back(it->second);
        });
        cJSON_Delete(root2);
        if (!g.indices.empty()) out.push_back(std::move(g));
    }
    return out;
}

std::string SubsonicSource::playlist_id(const std::string& name, std::string& err) const {
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(api("getPlaylists"), d_.insecure, 15), resp, err);
    if (!root) return "";
    std::string id;
    each(cJSON_GetObjectItemCaseSensitive(resp, "playlists"), "playlist", [&](const cJSON* p) {
        if (id.empty() && jstr(p, "name") == name) id = jstr(p, "id");
    });
    cJSON_Delete(root);
    return id;
}

bool SubsonicSource::pl_add(const std::string& name, const Track& t) {
    std::string err;
    const std::string pid = playlist_id(name, err);
    const std::string url = pid.empty()
        ? api("createPlaylist", "&name=" + url_encode(name) + "&songId=" + url_encode(t.id))
        : api("updatePlaylist", "&playlistId=" + url_encode(pid) + "&songIdToAdd=" + url_encode(t.id));
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(url, d_.insecure, 15), resp, err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool SubsonicSource::pl_remove(const std::string& name, const Track& t) {
    std::string err;
    const std::string pid = playlist_id(name, err);
    if (pid.empty()) return false;
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(api("getPlaylist", "&id=" + url_encode(pid)), d_.insecure, 15), resp, err);
    if (!root) return false;
    int index = -1, i = 0;
    each(cJSON_GetObjectItemCaseSensitive(resp, "playlist"), "entry", [&](const cJSON* e) {
        if (index < 0 && jstr(e, "id") == t.id) index = i;
        ++i;
    });
    cJSON_Delete(root);
    if (index < 0) return false;
    root = parse(http_get(api("updatePlaylist", "&playlistId=" + url_encode(pid) +
                                                "&songIndexToRemove=" + std::to_string(index)),
                          d_.insecure, 15),
                 resp, err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

bool SubsonicSource::pl_delete(const std::string& name) {
    std::string err;
    const std::string pid = playlist_id(name, err);
    if (pid.empty()) return false;
    const cJSON* resp = nullptr;
    cJSON* root = parse(http_get(api("deletePlaylist", "&id=" + url_encode(pid)), d_.insecure, 15), resp, err);
    if (!root) return false;
    cJSON_Delete(root);
    return true;
}

void SubsonicSource::scrobble(const Track& t) const {
    const std::string url = api("scrobble", "&id=" + url_encode(t.id) + "&submission=true");
    const bool insecure = d_.insecure;
    std::thread([url, insecure]() { http_get(url, insecure, 15); }).detach();
}

std::string SubsonicSource::cache_file() const {
    const char* h = std::getenv("HOME");
    return std::string(h ? h : ".") + "/.cache/SaM-Music/" + d_.id + ".tsv";
}
