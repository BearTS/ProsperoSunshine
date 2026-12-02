// SPDX-License-Identifier: GPL-3.0-only
#include "apps/profile_card.hpp"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_MAX_DIMENSIONS 1024
#include <stb_image.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#define STBTT_STATIC
#define STB_TRUETYPE_IMPLEMENTATION
#include <stb_truetype.h>

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <memory>

extern const unsigned char prospero_card_font[];
extern const std::size_t prospero_card_font_size;

namespace prospero {
namespace {

constexpr int width = 300;
constexpr int height = 400;
constexpr int avatar_x = width / 2;
constexpr int avatar_y = 203;
constexpr int avatar_radius = 74;
constexpr int max_avatar_bytes = 1024 * 1024;

struct Color {
    uint8_t r, g, b;
};
static_assert(sizeof(Color) == 3);

Color mix(Color a, Color b, float t) {
    const auto mix_channel = [t](int lo, int hi) {
        return static_cast<uint8_t>(lo + (hi - lo) * t + 0.5f);
    };
    return {mix_channel(a.r, b.r), mix_channel(a.g, b.g), mix_channel(a.b, b.b)};
}

class Canvas {
public:
    std::vector<Color> pixels = std::vector<Color>(width * height);

    void put(int x, int y, Color color, float coverage = 1.0f) {
        if (x < 0 || x >= width || y < 0 || y >= height || coverage <= 0.0f) return;
        auto &pixel = pixels[y * width + x];
        pixel = mix(pixel, color, std::min(coverage, 1.0f));
    }

    void rounded(int x, int y, int w, int h, int radius, Color color) {
        for (int py = y; py < y + h; ++py) {
            for (int px = x; px < x + w; ++px) {
                const float dx = std::max(0.0f, std::abs(px + 0.5f - x - w / 2.0f) - w / 2.0f + radius);
                const float dy = std::max(0.0f, std::abs(py + 0.5f - y - h / 2.0f) - h / 2.0f + radius);
                put(px, py, color, radius ? radius + 0.5f - std::hypot(dx, dy) : 1.0f);
            }
        }
    }

    void disk(int x, int y, int radius, Color color) {
        for (int py = y - radius; py <= y + radius; ++py)
            for (int px = x - radius; px <= x + radius; ++px)
                put(px, py, color, radius + 0.5f - std::hypot(px + 0.5f - x, py + 0.5f - y));
    }
};

// Decode one UTF-8 code point. Invalid bytes give U+FFFD, which the font doesn't have.
int next_codepoint(std::string_view &text) {
    const auto lead = static_cast<unsigned char>(text.front());
    text.remove_prefix(1);
    if (lead < 0x80) return lead >= 32 && lead != 127 ? lead : ' ';
    int count = 0;
    if (lead >= 0xc2 && lead <= 0xdf) count = 1;
    else if (lead >= 0xe0 && lead <= 0xef) count = 2;
    else if (lead >= 0xf0 && lead <= 0xf4) count = 3;
    if (!count || text.size() < static_cast<std::size_t>(count)) return 0xfffd;

    int codepoint = lead & (0x7f >> (count + 1));
    for (int i = 0; i < count; ++i) {
        const auto next = static_cast<unsigned char>(text[i]);
        if ((next & 0xc0) != 0x80) return 0xfffd;
        codepoint = (codepoint << 6) | (next & 0x3f);
    }
    text.remove_prefix(count);
    constexpr int minimum[] = {0, 0x80, 0x800, 0x10000};
    if (codepoint < minimum[count] || codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) return 0xfffd;
    return codepoint;
}

class CardFont {
public:
    CardFont() {
        ready_ = prospero_card_font_size >= 12 && stbtt_InitFont(&font_, prospero_card_font, 0) != 0;
    }

    // Whether the font has a glyph for every character of the text. Inter has Latin, Greek and Cyrillic, but no kana,
    // Han or Hangul: such a name would come out as a row of boxes or question marks.
    bool draws(std::string_view text) const {
        if (!ready_) return false;
        while (!text.empty())
            if (!stbtt_FindGlyphIndex(&font_, next_codepoint(text))) return false;
        return true;
    }

    void label(Canvas &canvas, std::string_view text, float center_x, int baseline, float pixels, float max_width,
               Color ink, float tracking = 0.0f) const {
        if (!ready_ || text.empty()) return;
        std::vector<int> glyphs;
        while (!text.empty()) glyphs.push_back(stbtt_FindGlyphIndex(&font_, next_codepoint(text)));
        float scale = stbtt_ScaleForPixelHeight(&font_, pixels);
        const float natural_width = measure(glyphs, scale, tracking);
        if (natural_width > max_width) {
            const float fit = max_width / natural_width;
            scale *= fit;
            tracking *= fit;
        }
        float x = center_x - measure(glyphs, scale, tracking) / 2.0f;
        for (std::size_t i = 0; i < glyphs.size(); ++i) {
            draw_glyph(canvas, glyphs[i], x, baseline, scale, ink);
            x += advance(glyphs, i, scale, tracking);
        }
    }

private:
    float advance(const std::vector<int> &glyphs, std::size_t i, float scale, float tracking) const {
        int units = 0;
        stbtt_GetGlyphHMetrics(&font_, glyphs[i], &units, nullptr);
        if (i + 1 == glyphs.size()) return units * scale;
        return (units + stbtt_GetGlyphKernAdvance(&font_, glyphs[i], glyphs[i + 1])) * scale + tracking;
    }

    float measure(const std::vector<int> &glyphs, float scale, float tracking) const {
        float width_px = 0.0f;
        for (std::size_t i = 0; i < glyphs.size(); ++i) width_px += advance(glyphs, i, scale, tracking);
        return width_px;
    }

    void draw_glyph(Canvas &canvas, int glyph, float x, int baseline, float scale, Color ink) const {
        const int left = static_cast<int>(std::floor(x));
        const float shift = x - left;
        int x0 = 0, y0 = 0, x1 = 0, y1 = 0;
        stbtt_GetGlyphBitmapBoxSubpixel(&font_, glyph, scale, scale, shift, 0.0f, &x0, &y0, &x1, &y1);
        const int w = x1 - x0, h = y1 - y0;
        if (w <= 0 || h <= 0) return;
        std::vector<unsigned char> coverage(w * h);
        stbtt_MakeGlyphBitmapSubpixel(&font_, coverage.data(), w, h, w, scale, scale, shift, 0.0f, glyph);
        for (int py = 0; py < h; ++py)
            for (int px = 0; px < w; ++px)
                canvas.put(left + x0 + px, baseline + y0 + py, ink, coverage[py * w + px] / 255.0f);
    }

    stbtt_fontinfo font_{};
    bool ready_ = false;
};

bool draw_avatar(Canvas &canvas, std::string_view bytes) {
    if (bytes.empty() || bytes.size() > max_avatar_bytes) return false;
    const auto *start = reinterpret_cast<const unsigned char *>(bytes.data());
    const int length = static_cast<int>(bytes.size());
    int w = 0, h = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> avatar(
        stbi_load_from_memory(start, length, &w, &h, nullptr, 4), stbi_image_free);
    if (!avatar || w <= 0 || h <= 0) return false;

    const int side = std::min(w, h);
    const float scale = side / (2.0f * avatar_radius);
    for (int y = -avatar_radius; y < avatar_radius; ++y) {
        const float sy = (h - side) / 2.0f + (y + avatar_radius + 0.5f) * scale - 0.5f;
        const int y0 = static_cast<int>(std::floor(sy));
        const float frac_y = sy - y0;
        for (int x = -avatar_radius; x < avatar_radius; ++x) {
            const float clip = std::clamp(avatar_radius + 0.5f - std::hypot(x + 0.5f, y + 0.5f), 0.0f, 1.0f);
            if (clip <= 0.0f) continue;
            const float sx = (w - side) / 2.0f + (x + avatar_radius + 0.5f) * scale - 0.5f;
            const int x0 = static_cast<int>(std::floor(sx));
            const float frac_x = sx - x0;
            // Interpolate premultiplied colors so a translucent avatar keeps clean edges.
            float r = 0.0f, g = 0.0f, b = 0.0f, alpha = 0.0f;
            for (int dy = 0; dy < 2; ++dy) {
                for (int dx = 0; dx < 2; ++dx) {
                    const int px = std::clamp(x0 + dx, 0, w - 1);
                    const int py = std::clamp(y0 + dy, 0, h - 1);
                    const auto *pixel = avatar.get() + 4 * (py * w + px);
                    const float weight = (dx ? frac_x : 1.0f - frac_x) * (dy ? frac_y : 1.0f - frac_y);
                    const float opacity = weight * pixel[3] / 255.0f;
                    r += opacity * pixel[0];
                    g += opacity * pixel[1];
                    b += opacity * pixel[2];
                    alpha += opacity;
                }
            }
            if (alpha > 0.0f) {
                canvas.put(avatar_x + x, avatar_y + y,
                           {static_cast<uint8_t>(std::lround(r / alpha)), static_cast<uint8_t>(std::lround(g / alpha)),
                            static_cast<uint8_t>(std::lround(b / alpha))},
                           clip * alpha);
            }
        }
    }
    return true;
}

void spectator_badge(Canvas &canvas, const CardFont &font) {
    constexpr Color red{180, 34, 57}, text{255, 247, 249}, amber{255, 218, 138};
    canvas.rounded(84, 344, 204, 42, 12, red);
    // The glasses and warning stay legible next to the text at Moonlight's tile size.
    canvas.rounded(96, 360, 12, 10, 3, text);
    canvas.rounded(112, 360, 12, 10, 3, text);
    canvas.rounded(98, 362, 8, 6, 2, red);
    canvas.rounded(114, 362, 8, 6, 2, red);
    canvas.rounded(107, 363, 6, 2, 1, text);
    canvas.rounded(94, 360, 3, 2, 1, text);
    canvas.rounded(123, 360, 3, 2, 1, text);
    font.label(canvas, "Spectator only", 187.0f, 371, 21.0f, 114.0f, text);

    for (int y = 355; y < 375; ++y) {
        const float half = (y - 354.5f) * 0.57f;
        for (int x = 253; x <= 277; ++x) {
            canvas.put(x, y, amber, half + 0.5f - std::abs(x - 265.0f));
        }
    }
    canvas.rounded(264, 362, 3, 6, 1, red);
    canvas.rounded(264, 370, 3, 2, 1, red);
}

void append_png(void *context, void *bytes, int size) {
    auto &out = *static_cast<std::vector<unsigned char> *>(context);
    const auto *start = static_cast<const unsigned char *>(bytes);
    if (size > 0) out.insert(out.end(), start, start + size);
}

}  // namespace

std::vector<unsigned char> profile_card(std::string_view profile_name, std::string_view avatar_bytes, bool occupied) {
    Canvas canvas;
    const CardFont font;
    constexpr Color top{8, 22, 58}, bottom{18, 52, 128}, white{238, 244, 255}, pale{167, 191, 232};
    for (int y = 0; y < height; ++y) {
        const auto row = mix(top, bottom, static_cast<float>(y) / (height - 1));
        std::fill_n(canvas.pixels.begin() + y * width, width, row);
    }

    font.label(canvas, "PS5", width / 2.0f, 74, 86.0f, 254.0f, white, 1.5f);
    font.label(canvas, "Screen", width / 2.0f, 110, 34.0f, 254.0f, white);
    canvas.disk(avatar_x, avatar_y, avatar_radius, {32, 61, 118});
    if (!draw_avatar(canvas, avatar_bytes)) {
        canvas.disk(avatar_x, avatar_y - 19, 23, pale);
        canvas.rounded(avatar_x - 38, avatar_y + 12, 76, 37, 18, pale);
    }

    // A name the font can't draw is left off: Moonlight shows the app's title, which has the name, with the picture.
    const auto name = profile_name.empty() ? std::string_view("Profile") : profile_name;
    if (font.draws(name)) font.label(canvas, name, width / 2.0f, 318, 34.0f, 264.0f, white);
    if (occupied) spectator_badge(canvas, font);
    std::vector<unsigned char> png;
    stbi_write_png_to_func(append_png, &png, width, height, sizeof(Color), canvas.pixels.data(), width * sizeof(Color));
    return png;
}

}  // namespace prospero
