#include "daemon/library.hpp"
#include "protocol.h"

#include <algorithm>
#include <cctype>
#include <cstdio>
#include <cstdlib>
#include <filesystem>
#include <system_error>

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
        // path \t title \t artist \t album \t duration_ms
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
        std::fprintf(f, "%s\t%s\t%s\t%s\t%ld\n", t.path.c_str(),
                     clean_field(t.title).c_str(), clean_field(t.artist).c_str(),
                     clean_field(t.album).c_str(), t.duration_ms);
    }
    std::fclose(f);
}
