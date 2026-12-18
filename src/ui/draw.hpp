#pragma once
#include <cstdint>
#include <string>

struct Color { uint8_t r, g, b, a; };
enum class Align { Left, Center, Right };

// RGB565 framebuffer with an in-memory back buffer. Draw into the back buffer,
// then call present() to blit to /dev/fb0 in one shot (avoids tearing).
class Framebuffer {
public:
    bool open(const char* dev = nullptr);  // default /dev/fb0 or $CP_FB
    void close();
    void present();

    int width() const { return w_; }
    int height() const { return h_; }
    uint16_t* back() { return back_; }

    void put_pixel(int x, int y, Color c);  // alpha-blended when c.a < 255

private:
    int fd_ = -1;
    int w_ = 0, h_ = 0;
    int bpp_ = 16;
    long line_len_ = 0;    // bytes per row in the mapped device memory
    uint8_t* mem_ = nullptr;
    size_t mem_len_ = 0;
    uint16_t* back_ = nullptr;
};

// Primitives (operate on the back buffer).
void fill_rect(Framebuffer& fb, int x, int y, int w, int h, Color c);
void fill_round_rect(Framebuffer& fb, int x, int y, int w, int h, int radius, Color c);
void fill_circle(Framebuffer& fb, int cx, int cy, int radius, Color c);
void fill_triangle(Framebuffer& fb, int x1, int y1, int x2, int y2, int x3, int y3, Color c);
void draw_line(Framebuffer& fb, int x0, int y0, int x1, int y1, Color c);
void clear(Framebuffer& fb, Color c);
// Blit an opaque RGB565 image block at (dx,dy).
void blit565(Framebuffer& fb, const uint16_t* src, int sw, int sh, int dx, int dy);

// ---- text (FreeType) ----------------------------------------------------
struct FontFace;  // opaque

struct Fonts {
    FontFace* title = nullptr;     // bold, ~18px
    FontFace* subtitle = nullptr;  // ~13px
    FontFace* list = nullptr;      // ~13px
    FontFace* small = nullptr;     // ~12px
    FontFace* mono = nullptr;      // ~12px

    bool load();
    void unload();
};

int  text_width(FontFace* f, const std::string& s);
void draw_text(Framebuffer& fb, FontFace* f, const std::string& s,
               int x, int y, Color c, Align align = Align::Left);
std::string fit_text(FontFace* f, const std::string& s, int max_w);
void text_cache_clear();
