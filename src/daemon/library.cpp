#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>
#include <unordered_map>

#ifdef HAVE_TAGLIB
#include <taglib/fileref.h>
#include <taglib/tag.h>
#include <taglib/audioproperties.h>
#include <taglib/tfile.h>
#include <taglib/tvariant.h>
#include <taglib/tbytevector.h>
#endif

namespace fs = std::filesystem;

static std::string to_lower(std::string s) {
    std::transform(s.begin(), s.end(), s.begin(),
                   [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
    return s;
}

// "01 - Some Song.mp3" -> "Some Song"; strips extension, leading track numbers.
static std::string title_from_filename(const fs::path& p) {
    std::string stem = p.stem().string();
    size_t i = 0;
    while (i < stem.size() && (std::isdigit((unsigned char)stem[i]))) i++;
    size_t j = i;
    while (j < stem.size() && (stem[j] == ' ' || stem[j] == '-' || stem[j] == '_' || stem[j] == '.'))
        j++;
    // Only strip the numeric prefix if it was actually followed by a separator.
    if (i > 0 && j > i) stem = stem.substr(j);
    for (char& c : stem)
        if (c == '_') c = ' ';
    return stem.empty() ? p.filename().string() : stem;
}

static void fill_metadata(Track& t) {
    const fs::path p(t.path);
    t.title = title_from_filename(p);
    t.artist = "Unknown Artist";
    t.album = p.has_parent_path() ? p.parent_path().filename().string() : "";

#ifdef HAVE_TAGLIB
    TagLib::FileRef f(t.path.c_str());
    if (!f.isNull()) {
        if (f.tag()) {
            const auto title = f.tag()->title().to8Bit(true);
            const auto artist = f.tag()->artist().to8Bit(true);
            const auto album = f.tag()->album().to8Bit(true);
            if (!title.empty()) t.title = title;
            if (!artist.empty()) t.artist = artist;
            if (!album.empty()) t.album = album;
        }
        if (f.audioProperties())
            t.duration_ms = static_cast<long>(f.audioProperties()->lengthInMilliseconds());
    }
#endif
}

static void collect_paths(const std::string& dir, std::vector<std::string>& paths) {
    std::error_code ec;
    if (!fs::exists(dir, ec)) return;
    fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
    for (; it != end; it.increment(ec)) {
        if (ec) { ec.clear(); continue; }
        if (!it->is_regular_file(ec)) continue;
        const std::string path = it->path().string();
        if (proto::has_audio_extension(to_lower(path))) paths.push_back(path);
    }
}

static std::vector<Track> build_library(std::vector<std::string> paths) {
    std::sort(paths.begin(), paths.end());
    paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
    std::vector<Track> tracks;
    tracks.reserve(paths.size());
    for (std::string& p : paths) {
        Track t;
        t.path = std::move(p);
        tracks.push_back(std::move(t));
    }
    for (Track& t : tracks) fill_metadata(t);
    return tracks;
}

std::vector<Track> scan_library(const std::string& dir) {
    std::vector<std::string> paths;
    collect_paths(dir, paths);
    return build_library(std::move(paths));
}

std::vector<Track> scan_folders(const std::vector<std::string>& dirs) {
    std::vector<std::string> paths;
    for (const std::string& d : dirs) collect_paths(d, paths);
    return build_library(std::move(paths));
}

bool extract_cover(const std::string& path, const std::string& outfile) {
#ifdef HAVE_TAGLIB
    TagLib::FileRef f(path.c_str());
    if (f.isNull() || !f.file()) return false;
    const TagLib::List<TagLib::VariantMap> pics = f.file()->complexProperties("PICTURE");
    for (const TagLib::VariantMap& pic : pics) {
        auto it = pic.find("data");
        if (it == pic.end()) continue;
        const TagLib::ByteVector data = it->second.value<TagLib::ByteVector>();
        if (data.isEmpty()) continue;
        FILE* o = std::fopen(outfile.c_str(), "wb");
        if (!o) return false;
        std::fwrite(data.data(), 1, data.size(), o);
        std::fclose(o);
        return true;
    }
    return false;
#else
    (void)path; (void)outfile;
    return false;
#endif
}

static std::string clean_field(std::string s) {
    for (char& c : s)
        if (c == '\t' || c == '\n' || c == '\r') c = ' ';
    return s;
}

bool load_cache(const std::string& file, std::vector<Track>& out) {
    FILE* f = std::fopen(file.c_str(), "r");
    if (!f) return false;
    out.clear();
    std::string line;
    int ch;
    auto flush = [&]() {
        if (line.empty()) return;
        // path \t title \t artist \t album \t duration_ms [\t id \t art]
        std::vector<std::string> p;
        size_t start = 0, tab;
        while ((tab = line.find('\t', start)) != std::string::npos) {
            p.push_back(line.substr(start, tab - start));
            start = tab + 1;
        }
        p.push_back(line.substr(start));
        if (p.size() >= 5 && !p[0].empty()) {
            Track t;
            t.path = p[0]; t.title = p[1]; t.artist = p[2]; t.album = p[3];
            t.duration_ms = std::strtol(p[4].c_str(), nullptr, 10);
            if (p.size() > 5) t.id = p[5];
            if (p.size() > 6) t.art = p[6];
            out.push_back(std::move(t));
        }
        line.clear();
    };
    while ((ch = std::fgetc(f)) != EOF) {
        if (ch == '\n') flush();
        else line.push_back((char)ch);
    }
    flush();
    std::fclose(f);
    return !out.empty();
}

void save_cache(const std::string& file, const std::vector<Track>& tracks) {
    // Create parent directories.
    std::error_code ec;
    fs::create_directories(fs::path(file).parent_path(), ec);
    FILE* f = std::fopen(file.c_str(), "w");
    if (!f) return;
    for (const Track& t : tracks) {
        std::fprintf(f, "%s\t%s\t%s\t%s\t%ld\t%s\t%s\n", t.path.c_str(),
                     clean_field(t.title).c_str(), clean_field(t.artist).c_str(),
                     clean_field(t.album).c_str(), t.duration_ms,
                     clean_field(t.id).c_str(), clean_field(t.art).c_str());
    }
    std::fclose(f);
}

std::vector<Group> group_tracks(const std::vector<Track>& tracks, GroupKind kind) {
    // Preserve insertion order of first appearance, then sort groups by name.
    std::vector<Group> groups;
    std::unordered_map<std::string, int> index_of;  // key -> position in `groups`
    for (int i = 0; i < (int)tracks.size(); ++i) {
        const Track& t = tracks[i];
        std::string key, name;
        if (kind == GroupKind::Album) {
            name = t.album.empty() ? "Unknown Album" : t.album;
            key = name;
        } else if (kind == GroupKind::Artist) {
            name = t.artist.empty() ? "Unknown Artist" : t.artist;
            key = name;
        } else {  // Folder
            fs::path p(t.path);
            fs::path parent = p.parent_path();
            key = parent.string();
            name = parent.filename().string();
            if (name.empty()) name = key;
        }
        auto it = index_of.find(key);
        if (it == index_of.end()) {
            index_of[key] = (int)groups.size();
            groups.push_back({name, {i}});
        } else {
            groups[it->second].indices.push_back(i);
        }
    }
    std::sort(groups.begin(), groups.end(),
              [](const Group& a, const Group& b) { return to_lower(a.name) < to_lower(b.name); });
    return groups;
}

std::vector<std::string> find_playlists(const std::vector<std::string>& dirs) {
    std::vector<std::string> out;
    std::error_code ec;
    for (const std::string& dir : dirs) {
        if (!fs::exists(dir, ec)) continue;
        fs::recursive_directory_iterator it(dir, fs::directory_options::skip_permission_denied, ec), end;
        for (; it != end; it.increment(ec)) {
            if (ec) { ec.clear(); continue; }
            if (!it->is_regular_file(ec)) continue;
            const std::string low = to_lower(it->path().string());
            const bool is_m3u  = low.size() >= 4 && low.compare(low.size() - 4, 4, ".m3u") == 0;
            const bool is_m3u8 = low.size() >= 5 && low.compare(low.size() - 5, 5, ".m3u8") == 0;
            if (is_m3u || is_m3u8) out.push_back(it->path().string());
        }
    }
    std::sort(out.begin(), out.end());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::vector<int> resolve_playlist(const std::string& m3u, const std::vector<Track>& tracks) {
    // Map canonical track paths -> library index for fast lookup.
    std::error_code ec;
    std::unordered_map<std::string, int> by_path;
    for (int i = 0; i < (int)tracks.size(); ++i) {
        fs::path c = fs::weakly_canonical(fs::path(tracks[i].path), ec);
        by_path[(ec ? fs::path(tracks[i].path) : c).string()] = i;
        ec.clear();
    }
    std::vector<int> out;
    FILE* f = std::fopen(m3u.c_str(), "r");
    if (!f) return out;
    const fs::path base = fs::path(m3u).parent_path();
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        if (line.empty() || line[0] == '#') continue;   // skip blanks + #EXTINF etc.
        fs::path entry(line);
        if (entry.is_relative()) entry = base / entry;
        fs::path c = fs::weakly_canonical(entry, ec);
        if (ec) { ec.clear(); c = entry; }
        auto it = by_path.find(c.string());
        if (it != by_path.end()) out.push_back(it->second);
    }
    std::fclose(f);
    return out;
}

namespace {

std::string canon(const fs::path& p) {
    std::error_code ec;
    fs::path c = fs::weakly_canonical(p, ec);
    return (ec ? p : c).string();
}

// Read a playlist's lines; `entry_canon` gets each media entry's canonical path
// ("" for comment/blank lines) so callers can match tracks.
std::vector<std::string> read_lines(const std::string& m3u, std::vector<std::string>* entry_canon) {
    std::vector<std::string> lines;
    FILE* f = std::fopen(m3u.c_str(), "r");
    if (!f) return lines;
    const fs::path base = fs::path(m3u).parent_path();
    char buf[4096];
    while (std::fgets(buf, sizeof(buf), f)) {
        std::string line(buf);
        while (!line.empty() && (line.back() == '\n' || line.back() == '\r')) line.pop_back();
        lines.push_back(line);
        if (entry_canon) {
            if (line.empty() || line[0] == '#') { entry_canon->push_back(""); continue; }
            fs::path e(line);
            if (e.is_relative()) e = base / e;
            entry_canon->push_back(canon(e));
        }
    }
    std::fclose(f);
    return lines;
}

} // namespace

std::string playlist_path_for(const std::vector<std::string>& dirs, const std::string& name) {
    // Keep a plain file name: no separators, no leading dots, no control chars.
    std::string clean;
    for (char c : name)
        if (c != '/' && c != '\\' && (unsigned char)c >= 0x20) clean.push_back(c);
    while (!clean.empty() && (clean.front() == '.' || clean.front() == ' ')) clean.erase(0, 1);
    while (!clean.empty() && clean.back() == ' ') clean.pop_back();
    if (clean.empty() || dirs.empty()) return "";

    for (const std::string& p : find_playlists(dirs))
        if (fs::path(p).stem().string() == clean) return p;
    return (fs::path(dirs.front()) / "Playlists" / (clean + ".m3u")).string();
}

bool playlist_append(const std::string& m3u, const std::string& track_path) {
    std::error_code ec;
    std::vector<std::string> entries;
    const bool exists = fs::exists(m3u, ec);
    if (exists) {
        read_lines(m3u, &entries);
        const std::string want = canon(track_path);
        for (const std::string& e : entries)
            if (e == want) return true;   // already listed
    } else {
        fs::create_directories(fs::path(m3u).parent_path(), ec);
    }
    FILE* f = std::fopen(m3u.c_str(), "a");
    if (!f) return false;
    if (!exists) std::fputs("#EXTM3U\n", f);
    std::fprintf(f, "%s\n", track_path.c_str());
    std::fclose(f);
    return true;
}

bool playlist_remove(const std::string& m3u, const std::string& track_path) {
    std::vector<std::string> entries;
    std::vector<std::string> lines = read_lines(m3u, &entries);
    if (lines.empty()) return false;
    const std::string want = canon(track_path);
    FILE* f = std::fopen(m3u.c_str(), "w");
    if (!f) return false;
    for (size_t i = 0; i < lines.size(); ++i)
        if (entries[i] != want) std::fprintf(f, "%s\n", lines[i].c_str());
    std::fclose(f);
    return true;
}
