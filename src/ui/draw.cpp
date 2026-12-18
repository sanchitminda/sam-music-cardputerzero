#include "ui/draw.hpp"

#include <algorithm>
#include <cmath>
#include <cstdlib>
#include <cstring>
#include <fcntl.h>
#include <linux/fb.h>
#include <sys/ioctl.h>
#include <sys/mman.h>
#include <unistd.h>

namespace {
inline uint16_t to565(Color c) {
    return (uint16_t)(((c.r & 0xF8) << 8) | ((c.g & 0xFC) << 3) | (c.b >> 3));
}
} // namespace

bool Framebuffer::open(const char* dev) {
    if (!dev) {
        const char* e = std::getenv("CP_FB");
        dev = (e && e[0]) ? e : "/dev/fb0";
    }
    fd_ = ::open(dev, O_RDWR);
    if (fd_ < 0) return false;

    fb_var_screeninfo vinfo{};
    fb_fix_screeninfo finfo{};
    if (ioctl(fd_, FBIOGET_VSCREENINFO, &vinfo) < 0 ||
        ioctl(fd_, FBIOGET_FSCREENINFO, &finfo) < 0) {
        ::close(fd_); fd_ = -1; return false;
    }
    w_ = (int)vinfo.xres;
    h_ = (int)vinfo.yres;
    bpp_ = (int)vinfo.bits_per_pixel;
    line_len_ = (long)finfo.line_length;
    mem_len_ = finfo.smem_len ? finfo.smem_len : (size_t)(line_len_ * h_);

    if (bpp_ != 16 && bpp_ != 32) { ::close(fd_); fd_ = -1; return false; }

    mem_ = (uint8_t*)mmap(nullptr, mem_len_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
    if (mem_ == MAP_FAILED) { mem_ = nullptr; ::close(fd_); fd_ = -1; return false; }

    back_ = new uint16_t[(size_t)w_ * h_];
    std::memset(back_, 0, (size_t)w_ * h_ * sizeof(uint16_t));
    return true;
}

void Framebuffer::close() {
    delete[] back_; back_ = nullptr;
    if (mem_) { munmap(mem_, mem_len_); mem_ = nullptr; }
    if (fd_ >= 0) { ::close(fd_); fd_ = -1; }
}

void Framebuffer::present() {
    if (!mem_ || !back_) return;
    if (bpp_ == 16) {
        const size_t row_bytes = (size_t)w_ * 2;
        for (int y = 0; y < h_; ++y)
            std::memcpy(mem_ + (size_t)y * line_len_, back_ + (size_t)y * w_, row_bytes);
    } else { // 32bpp XRGB8888
        for (int y = 0; y < h_; ++y) {
            uint32_t* dst = (uint32_t*)(mem_ + (size_t)y * line_len_);
            const uint16_t* src = back_ + (size_t)y * w_;
            for (int x = 0; x < w_; ++x) {
                uint16_t p = src[x];
                uint32_t r = (p >> 11) & 0x1F, g = (p >> 5) & 0x3F, b = p & 0x1F;
                r = (r << 3) | (r >> 2); g = (g << 2) | (g >> 4); b = (b << 3) | (b >> 2);
                dst[x] = (r << 16) | (g << 8) | b;
            }
        }
    }
}

void Framebuffer::put_pixel(int x, int y, Color c) {
    if (x < 0 || y < 0 || x >= w_ || y >= h_ || !back_) return;
    uint16_t* p = &back_[(size_t)y * w_ + x];
    if (c.a >= 255) { *p = to565(c); return; }
    if (c.a == 0) return;
    // Blend src over existing back pixel.
    uint16_t d = *p;
    int dr = (d >> 11) & 0x1F, dg = (d >> 5) & 0x3F, db = d & 0x1F;
    dr = (dr << 3) | (dr >> 2); dg = (dg << 2) | (dg >> 4); db = (db << 3) | (db >> 2);
    int a = c.a;
    int rr = (c.r * a + dr * (255 - a)) / 255;
    int rg = (c.g * a + dg * (255 - a)) / 255;
    int rb = (c.b * a + db * (255 - a)) / 255;
    *p = to565({(uint8_t)rr, (uint8_t)rg, (uint8_t)rb, 255});
}

void clear(Framebuffer& fb, Color c) {
    fill_rect(fb, 0, 0, fb.width(), fb.height(), c);
}

void fill_rect(Framebuffer& fb, int x, int y, int w, int h, Color c) {
    if (c.a >= 255) {
        const uint16_t v = to565(c);
        const int x0 = std::max(0, x), y0 = std::max(0, y);
        const int x1 = std::min(fb.width(), x + w), y1 = std::min(fb.height(), y + h);
        for (int yy = y0; yy < y1; ++yy) {
            uint16_t* row = fb.back() + (size_t)yy * fb.width();
            for (int xx = x0; xx < x1; ++xx) row[xx] = v;
        }
    } else {
        for (int yy = y; yy < y + h; ++yy)
            for (int xx = x; xx < x + w; ++xx) fb.put_pixel(xx, yy, c);
    }
}

void fill_circle(Framebuffer& fb, int cx, int cy, int radius, Color c) {
    if (radius <= 0) return;
    for (int dy = -radius; dy <= radius; ++dy) {
        int dx = (int)std::lround(std::sqrt((double)radius * radius - (double)dy * dy));
        for (int x = cx - dx; x <= cx + dx; ++x) fb.put_pixel(x, cy + dy, c);
    }
}

void fill_round_rect(Framebuffer& fb, int x, int y, int w, int h, int radius, Color c) {
    if (radius * 2 > w) radius = w / 2;
    if (radius * 2 > h) radius = h / 2;
    if (radius <= 0) { fill_rect(fb, x, y, w, h, c); return; }
    fill_rect(fb, x + radius, y, w - 2 * radius, h, c);
    fill_rect(fb, x, y + radius, radius, h - 2 * radius, c);
    fill_rect(fb, x + w - radius, y + radius, radius, h - 2 * radius, c);
    fill_circle(fb, x + radius, y + radius, radius, c);
    fill_circle(fb, x + w - radius - 1, y + radius, radius, c);
    fill_circle(fb, x + radius, y + h - radius - 1, radius, c);
    fill_circle(fb, x + w - radius - 1, y + h - radius - 1, radius, c);
}

void fill_triangle(Framebuffer& fb, int x1, int y1, int x2, int y2, int x3, int y3, Color c) {
    int minx = std::min({x1, x2, x3}), maxx = std::max({x1, x2, x3});
    int miny = std::min({y1, y2, y3}), maxy = std::max({y1, y2, y3});
    const double denom = (double)((y2 - y3) * (x1 - x3) + (x3 - x2) * (y1 - y3));
    if (denom == 0.0) return;
    for (int py = miny; py <= maxy; ++py) {
        for (int px = minx; px <= maxx; ++px) {
            double a = ((y2 - y3) * (px - x3) + (x3 - x2) * (py - y3)) / denom;
            double b = ((y3 - y1) * (px - x3) + (x1 - x3) * (py - y3)) / denom;
            double g = 1.0 - a - b;
            if (a >= -0.001 && b >= -0.001 && g >= -0.001) fb.put_pixel(px, py, c);
        }
    }
}

void draw_line(Framebuffer& fb, int x0, int y0, int x1, int y1, Color c) {
    int dx = std::abs(x1 - x0), sx = x0 < x1 ? 1 : -1;
    int dy = -std::abs(y1 - y0), sy = y0 < y1 ? 1 : -1;
    int err = dx + dy;
    for (;;) {
        fb.put_pixel(x0, y0, c);
        if (x0 == x1 && y0 == y1) break;
        int e2 = 2 * err;
        if (e2 >= dy) { err += dy; x0 += sx; }
        if (e2 <= dx) { err += dx; y0 += sy; }
    }
}

void blit565(Framebuffer& fb, const uint16_t* src, int sw, int sh, int dx, int dy) {
    if (!src) return;
    for (int y = 0; y < sh; ++y) {
        const int py = dy + y;
        if (py < 0 || py >= fb.height()) continue;
        uint16_t* row = fb.back() + (size_t)py * fb.width();
        for (int x = 0; x < sw; ++x) {
            const int pxx = dx + x;
            if (pxx < 0 || pxx >= fb.width()) continue;
            row[pxx] = src[(size_t)y * sw + x];
        }
    }
}
