#pragma once
#include <cstdint>
#include <string>
#include <vector>

// Decoded album-art thumbnail as opaque RGB565, scaled to fit a box.
struct Cover {
    std::vector<uint16_t> px;  // w*h, RGB565
    int w = 0, h = 0;
    int box = 0;               // box size it was scaled to
    std::string path;          // currently loaded source path ("" = none)
};

// Load the image at `path`, scaled to fit within box x box (aspect preserved),
// into `cover`. An empty path clears it. No-ops if `path` is already loaded.
// Returns true when a valid image is present afterwards.
bool load_cover(Cover& cover, const std::string& path, int box);
