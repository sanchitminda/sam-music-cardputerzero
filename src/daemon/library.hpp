#pragma once
#include <string>
#include <vector>

struct Track {
    std::string path;     // local file path, or a stream URL (radio)
    std::string title;
    std::string artist;
    std::string album;
    long duration_ms = 0; // 0 = unknown until played/probed
    std::string id;       // server song id ("" for local files)
    std::string art;      // server cover-art id ("" = none / embedded)
};

// Recursively scan `dir` for audio files, sorted by path.
std::vector<Track> scan_library(const std::string& dir);

// Scan several folders, merge, de-duplicate by path, and sort.
std::vector<Track> scan_folders(const std::vector<std::string>& dirs);

// Extract the first embedded cover image from `path` into `outfile` (raw
// JPEG/PNG bytes). Returns false if there is no art or taglib is unavailable.
bool extract_cover(const std::string& path, const std::string& outfile);

// Load/save a pre-scanned library cache (tab-separated) so startup is instant.
bool load_cache(const std::string& file, std::vector<Track>& out);
void save_cache(const std::string& file, const std::vector<Track>& tracks);

// ---- browse-by grouping -------------------------------------------------
struct Group {
    std::string name;
    std::vector<int> indices;   // indices into the library this was built from
};

enum class GroupKind { Album, Artist, Folder };

// Group the library by album / artist / containing folder, sorted by name.
std::vector<Group> group_tracks(const std::vector<Track>& tracks, GroupKind kind);

// Find .m3u/.m3u8 playlist files under the given folders (sorted, de-duplicated).
std::vector<std::string> find_playlists(const std::vector<std::string>& dirs);

// Resolve a playlist file's entries to library indices (in playlist order).
std::vector<int> resolve_playlist(const std::string& m3u, const std::vector<Track>& tracks);

// Path of the playlist named `name`: an existing .m3u/.m3u8 with that stem under
// `dirs`, else a new "<dirs[0]>/Playlists/<name>.m3u". "" if the name is unusable.
std::string playlist_path_for(const std::vector<std::string>& dirs, const std::string& name);
// Append a track (creating the file if needed); no-op if already listed.
bool playlist_append(const std::string& m3u, const std::string& track_path);
// Remove every entry that refers to `track_path`.
bool playlist_remove(const std::string& m3u, const std::string& track_path);
