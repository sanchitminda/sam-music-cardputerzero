#pragma once
#include <string>
#include <vector>

struct Track {
    std::string path;
    std::string title;
    std::string artist;
    std::string album;
    long duration_ms = 0; // 0 = unknown until played/probed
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
