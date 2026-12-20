#pragma once
#include "daemon/library.hpp"

#include <memory>
#include <mutex>
#include <string>
#include <vector>

// A place music comes from: the local library, internet radio, or a music
// server. The daemon has one active source; everything that differs between
// them (how the song list is loaded, what URL to play, cover art, playlists)
// goes through this interface.
class Source {
public:
    virtual ~Source() = default;
    virtual std::string id() const = 0;      // stable key ("local", "radio", "srv-…")
    virtual std::string type() const = 0;    // local | radio | subsonic | jellyfin
    virtual std::string name() const = 0;    // shown to the user

    // Full song list. Runs on the scan thread, so implementations must be thread-safe.
    virtual bool load_library(std::vector<Track>& out, std::string& err) = 0;
    // What the player should open for `t`: a file path or an http(s) URL.
    virtual std::string open_url(const Track& t) const { return t.path; }
    // Write `t`'s cover image to `outfile`; false if there is none.
    virtual bool fetch_cover(const Track&, const std::string&) { return false; }
    // True if fetch_cover talks to the network (so the caller runs it off the main thread).
    virtual bool cover_is_remote() const { return false; }

    // Playlists, as groups of indices into `lib`.
    virtual std::vector<Group> playlists(const std::vector<Track>&) { return {}; }
    virtual bool pl_add(const std::string&, const Track&) { return false; }
    virtual bool pl_remove(const std::string&, const Track&) { return false; }
    virtual bool pl_delete(const std::string&) { return false; }
    virtual bool has_playlists() const { return false; }

    // Library cache file ("" = don't cache, e.g. radio).
    virtual std::string cache_file() const { return ""; }

    // Servers only: check the login works, report a play, cap stream quality.
    virtual bool ping(std::string& err) const { err.clear(); return true; }
    virtual void scrobble(const Track&) const {}
    virtual void set_max_kbps(int) {}
};

// Local files in the library folders.
class LocalSource : public Source {
public:
    std::string id() const override { return "local"; }
    std::string type() const override { return "local"; }
    std::string name() const override { return "This device"; }
    bool load_library(std::vector<Track>& out, std::string& err) override;
    bool fetch_cover(const Track& t, const std::string& outfile) override;
    std::vector<Group> playlists(const std::vector<Track>& lib) override;
    bool pl_add(const std::string& name, const Track& t) override;
    bool pl_remove(const std::string& name, const Track& t) override;
    bool pl_delete(const std::string& name) override;
    bool has_playlists() const override { return true; }
    std::string cache_file() const override;

    void set_folders(std::vector<std::string> f);
    std::vector<std::string> folders() const;

private:
    mutable std::mutex mu_;
    std::vector<std::string> folders_;
};

// Internet radio: each station is one "track" whose path is its stream URL.
struct Station { std::string name, url; };
class RadioSource : public Source {
public:
    std::string id() const override { return "radio"; }
    std::string type() const override { return "radio"; }
    std::string name() const override { return "Internet radio"; }
    bool load_library(std::vector<Track>& out, std::string& err) override;

    void set_stations(std::vector<Station> s);
    std::vector<Station> stations() const;

private:
    mutable std::mutex mu_;
    std::vector<Station> stations_;
};

// A configured music server. Passwords are never stored: Subsonic keeps a
// salt + token (md5(password+salt)), Jellyfin keeps its access token.
struct ServerDef {
    std::string id;           // "srv-<random>"
    std::string type;         // subsonic | jellyfin
    std::string name;
    std::string url;          // base URL, no trailing slash
    std::string user;
    std::string salt, token;  // subsonic auth (jellyfin: token = access token)
    std::string user_id;      // jellyfin
    std::string device_id;    // jellyfin
    bool insecure = false;    // accept self-signed TLS certificates
};

// Navidrome, Airsonic, Gonic and other Subsonic-API servers.
class SubsonicSource : public Source {
public:
    explicit SubsonicSource(ServerDef d) : d_(std::move(d)) {}
    std::string id() const override { return d_.id; }
    std::string type() const override { return "subsonic"; }
    std::string name() const override { return d_.name; }
    const ServerDef& def() const { return d_; }

    bool load_library(std::vector<Track>& out, std::string& err) override;
    std::string open_url(const Track& t) const override;
    bool fetch_cover(const Track& t, const std::string& outfile) override;
    bool cover_is_remote() const override { return true; }
    std::vector<Group> playlists(const std::vector<Track>& lib) override;
    bool pl_add(const std::string& name, const Track& t) override;
    bool pl_remove(const std::string& name, const Track& t) override;
    bool pl_delete(const std::string& name) override;
    bool has_playlists() const override { return true; }
    std::string cache_file() const override;

    bool ping(std::string& err) const override;
    void scrobble(const Track& t) const override;   // tell the server the song was played
    void set_max_kbps(int kbps) override { max_kbps_ = kbps; }   // 0 = original quality

    // Build a definition from a password (computes the token); doesn't contact the server.
    static ServerDef make_def(const std::string& name, const std::string& url,
                              const std::string& user, const std::string& password, bool insecure);

private:
    std::string api(const std::string& method, const std::string& params = "") const;
    std::string playlist_id(const std::string& name, std::string& err) const;

    ServerDef d_;
    int max_kbps_ = 0;
};

// Jellyfin (and Emby-compatible) servers.
class JellyfinSource : public Source {
public:
    explicit JellyfinSource(ServerDef d) : d_(std::move(d)) {}
    std::string id() const override { return d_.id; }
    std::string type() const override { return "jellyfin"; }
    std::string name() const override { return d_.name; }

    bool load_library(std::vector<Track>& out, std::string& err) override;
    std::string open_url(const Track& t) const override;
    bool fetch_cover(const Track& t, const std::string& outfile) override;
    bool cover_is_remote() const override { return true; }
    std::vector<Group> playlists(const std::vector<Track>& lib) override;
    bool pl_add(const std::string& name, const Track& t) override;
    bool pl_remove(const std::string& name, const Track& t) override;
    bool pl_delete(const std::string& name) override;
    bool has_playlists() const override { return true; }
    std::string cache_file() const override;

    bool ping(std::string& err) const override;
    void scrobble(const Track& t) const override;
    void set_max_kbps(int kbps) override { max_kbps_ = kbps; }

    // Log in with a password and return a definition holding the access token.
    static bool login(const std::string& name, const std::string& url, const std::string& user,
                      const std::string& password, bool insecure, ServerDef& out, std::string& err);

private:
    std::vector<std::string> headers() const;
    std::string playlist_id(const std::string& name) const;

    ServerDef d_;
    int max_kbps_ = 0;
};

// ~/.config/SaM-Music/sources.json: the active source, radio stations, and
// configured servers. Written with mode 0600.
struct SourcesFile {
    std::string active = "local";
    std::vector<Station> stations;   // defaults are filled in on first run
    std::vector<ServerDef> servers;

    void load();
    void save() const;
};
