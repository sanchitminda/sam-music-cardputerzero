#include "ui/art.hpp"
#include "stb_image.h"

#include <algorithm>

bool load_cover(Cover& cover, const std::string& path, int box) {
    if (path == cover.path && box == cover.box) return cover.w > 0;  // already loaded
    cover.path = path;
    cover.box = box;
    cover.px.clear();
    cover.w = cover.h = 0;
    if (path.empty() || box <= 0) return false;

    int w = 0, h = 0, n = 0;
    unsigned char* img = stbi_load(path.c_str(), &w, &h, &n, 3);
    if (!img || w <= 0 || h <= 0) {
        if (img) stbi_image_free(img);
        return false;
    }

    int tw = box, th = box;
    if (w > h) th = std::max(1, box * h / w);
    else if (h > w) tw = std::max(1, box * w / h);

    cover.px.resize((size_t)tw * th);
    for (int y = 0; y < th; ++y) {
        const int sy = y * h / th;
        for (int x = 0; x < tw; ++x) {
            const int sx = x * w / tw;
            const unsigned char* p = img + ((size_t)sy * w + sx) * 3;
            cover.px[(size_t)y * tw + x] =
                (uint16_t)(((p[0] & 0xF8) << 8) | ((p[1] & 0xFC) << 3) | (p[2] >> 3));
        }
    }
    cover.w = tw;
    cover.h = th;
    stbi_image_free(img);
    return true;
}
