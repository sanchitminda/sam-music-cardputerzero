#pragma once
// Shared wire protocol + small helpers for the daemon<->UI Unix socket.
//
// Transport: newline-delimited UTF-8 text over an AF_UNIX stream socket.
//
// UI -> daemon commands (one per line):
//   HELLO                      request current state + full track list
//   TOGGLE | PLAY | PAUSE | STOP
//   NEXT | PREV
//   PLAYINDEX <n>              play track n from the library
//   SEEK <seconds>             absolute seek (float)
//   SEEKREL <delta_seconds>    relative seek (float, may be negative)
//   VOL <0-100>                set master volume
//   VOLREL <delta>             adjust volume by delta (int)
//   MUTETOGGLE
//   REPEAT off|all|one
//   SHUFFLE on|off
//   RESCAN                     rescan the music directory
//   VIZ on|off                 stream FFT visualizer bands
//   WEB on|off                 start/stop the HTTP streamer + NAS
//   WEBURL                     request the current streamer URL
//   BROWSE album|artist|folder|playlist   list groups to play
//   PLAYGROUP <id>             play the id'th group from the last BROWSE as a queue
//   ALLSONGS                   drop the queue; play from the whole library
//   PLADD <index>\t<name>      add library track to playlist <name> (creates it)
//   PLREM <index>\t<name>      remove library track from playlist <name>
//   PLDELETE <name>            delete playlist file <name>
//   CONFIG                     request all daemon settings
//   SET <key> <int>            change a daemon setting (see daemon/config.cpp)
//   SLEEP <minutes>            start the sleep timer (0 = off)
//   SEARCH <text>              find songs (every word in title/artist/album)
//   UPNEXT add|next <index>    queue a library track at the end / front of Up next
//   UPNEXT remove|jump <pos>   drop an Up next item / play it now
//   UPNEXT move <from> <to>    reorder Up next;  UPNEXT clear
//   SOURCES                    list music sources
//   SOURCE use <id>            switch the active source (remembered for next start)
//   STATION add <name>\t<url>  add an internet-radio station;  STATION remove <index>
//   SRVADD subsonic|jellyfin\t<name>\t<url>\t<user>\t<password>\t<insecure 0|1>
//                              add a server (checked first; only a token is stored)
//   SRVREMOVE <id> / SRVTEST <id>   remove a server / check it is reachable
//
// daemon -> UI messages (one per line):
//   STATE <state> <index> <count> <pos_ms> <dur_ms> <vol> <mute> <repeat> <shuffle> <buffering>
//       state  : stopped|playing|paused
//       repeat : off|all|one      shuffle/mute/buffering : 0|1
//   ERROR <text>                         something failed (e.g. a stream couldn't connect)
//   SOURCES_BEGIN <n> / SOURCE <id>\t<type>\t<name>\t<active> / SOURCES_END
//   SRVRESULT ok <id> | SRVRESULT error <text>   reply to SRVADD / SRVTEST
//   META <title>\t<artist>\t<album>      (current track; tab-separated)
//   WEBURL <url|on|off>                  streamer address, "on" (IP unknown) or "off"
//   BROWSE_BEGIN <kind> <count>
//   BROWSE <id>\t<name>\t<trackcount>
//   BROWSE_END
//   QUEUE <kind>\t<name>\t<index index ...>   active queue; kind "all" = whole library
//   CONFIG <key> <int>                    a daemon setting (sent on connect and on change)
//   SLEEP <seconds_left>                  sleep timer (0 = off)
//   UPNEXT <index index ...>              Up next list (library indices)
//   SEARCH_BEGIN <n> / SEARCH <index> / SEARCH_END   search results
//   TRACKS_BEGIN <count>
//   TRACK <index>\t<title>\t<artist>\t<dur_ms>
//   TRACKS_END

#include <cstdlib>
#include <string>
#include <unistd.h>

namespace proto {

inline std::string socket_path() {
    if (const char* rt = std::getenv("XDG_RUNTIME_DIR")) {
        if (rt[0] != '\0') return std::string(rt) + "/cardputer-music.sock";
    }
    return "/tmp/cardputer-music-" + std::to_string(::getuid()) + ".sock";
}

// Where the daemon writes the current track's extracted cover image.
inline std::string cover_path() {
    if (const char* rt = std::getenv("XDG_RUNTIME_DIR")) {
        if (rt[0] != '\0') return std::string(rt) + "/cardputer-music-cover";
    }
    return "/tmp/cardputer-music-cover-" + std::to_string(::getuid());
}

// Cached, pre-scanned library (so startup is instant; refreshed in background).
inline std::string cache_path() {
    if (const char* c = std::getenv("XDG_CACHE_HOME")) {
        if (c[0] != '\0') return std::string(c) + "/SaM-Music/playlist.tsv";
    }
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.cache/SaM-Music/playlist.tsv";
}

// List of library folders to scan (one path per line).
inline std::string folders_file() {
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/.config/SaM-Music/folders";
}

// Default library location; overridable via $CP_MUSIC_DIR.
inline std::string music_dir() {
    if (const char* d = std::getenv("CP_MUSIC_DIR")) {
        if (d[0] != '\0') return d;
    }
    const char* home = std::getenv("HOME");
    return std::string(home ? home : ".") + "/Music";
}

inline bool has_audio_extension(const std::string& lower_path) {
    static const char* exts[] = {".mp3", ".flac", ".wav", ".ogg", ".opus", ".m4a",
                                 ".aac", ".wma", ".aiff", ".aif", ".mka", ".m4b",
                                 ".ac3", ".alac", ".wv", ".ape"};
    for (const char* e : exts) {
        const size_t n = std::string(e).size();
        if (lower_path.size() >= n && lower_path.compare(lower_path.size() - n, n, e) == 0)
            return true;
    }
    return false;
}

} // namespace proto
