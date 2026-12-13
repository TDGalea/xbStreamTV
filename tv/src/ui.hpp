// Minimal on-screen UI on an SDL_Renderer: TrueType text (stb_truetype, using the TV's own
// fonts at runtime), filled / rounded rectangles and QR codes. Layout is in 1920x1080 pixels.
#pragma once

#include <SDL2/SDL.h>

#include <cstdint>
#include <list>
#include <memory>
#include <string>
#include <unordered_map>
#include <vector>

namespace xs::ui {

struct Color {
    uint8_t r, g, b, a = 255;
};

namespace colors {
constexpr Color kBackground{16, 16, 16};
constexpr Color kPanel{36, 36, 36};
constexpr Color kPanelHi{52, 52, 52};
constexpr Color kText{240, 240, 240};
constexpr Color kDim{160, 160, 160};
constexpr Color kGreen{16, 124, 16};      // Xbox green
constexpr Color kGreenHi{60, 180, 60};
constexpr Color kRed{214, 60, 60};
constexpr Color kWhite{255, 255, 255};
constexpr Color kBlack{0, 0, 0};
}  // namespace colors

enum class Weight { Light, Regular, Bold };
enum class Align { Left, Center, Right };

class Font;

class Ui {
public:
    // Loads fonts from the first directory that has them (TV: /usr/share/fonts).
    Ui(SDL_Renderer *renderer, const std::vector<std::string> &font_dirs);
    ~Ui();

    SDL_Renderer *renderer() const { return ren_; }

    void clear(Color c);
    void fill(int x, int y, int w, int h, Color c);
    void rounded(int x, int y, int w, int h, int radius, Color c);
    void outline(int x, int y, int w, int h, int thickness, Color c);

    // Draws UTF-8 text with its top-left (or top-centre / top-right) at x,y. Returns the width.
    int text(const std::string &s, int x, int y, int size, Color c, Weight w = Weight::Regular,
             Align align = Align::Left);
    int measure(const std::string &s, int size, Weight w = Weight::Regular);

    // QR code of `data` with quiet zone, on a white square of side `size` at x,y. False if too long.
    bool qr(const std::string &data, int x, int y, int size);

    // Decodes a JPEG/PNG into a texture (caller owns it; SDL_DestroyTexture). With `circle`, pixels
    // outside the inscribed circle become transparent (anti-aliased edge). Null on failure.
    SDL_Texture *load_image(const std::string &bytes, bool circle);
    void image(SDL_Texture *tex, int x, int y, int w, int h);

    // Rounded rectangle outline of thickness t drawn outside the box (focus highlight).
    void focus_ring(int x, int y, int w, int h, int radius, int t, Color c);

    // Spinner: `t` in seconds.
    void spinner(int cx, int cy, int radius, double t, Color c);

private:
    struct Cached {
        SDL_Texture *tex;
        int w, h;
        std::list<std::string>::iterator lru;
    };
    Font &font(Weight w);
    // Pixels per logical unit: the renderer's scale (2/3 on webOS 4, whose UI plane is 1280x720
    // behind our 1920x1080 logical size). Text and shapes are rasterised at real pixel size and
    // placed on whole pixels, so the scaler never drops rows of an anti-aliased edge.
    float k() const;
    SDL_FRect snap(float x, float y, float w, float h) const;
    void fill_px(int px, int py, int pw, int ph, Color c);
    SDL_Texture *shape(int pw, int ph, int pr, int pt);  // rounded rect (pt = 0) or ring of thickness pt
    void draw_shape(SDL_Texture *t, const SDL_FRect &dst, Color c);
    std::unordered_map<std::string, SDL_Texture *> shapes_;
    Cached &render(const std::string &s, int size, Weight w);

    SDL_Renderer *ren_;
    std::unique_ptr<Font> light_, regular_, bold_;
    std::unordered_map<std::string, Cached> cache_;
    std::list<std::string> lru_;
};

}  // namespace xs::ui
