// SPDX-License-Identifier: GPL-3.0-only
// The picture of a profile card (src/apps/profile_card.cpp), drawn with the font the host embeds and stb as pinned in
// deps.lock: it is a PNG of the card's size, a name the font can't draw is left off, and an avatar that doesn't decode, is
// too large or too big a file gets the silhouette.
#include "apps/profile_card.hpp"

#define STB_IMAGE_STATIC
#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_PNG
#define STBI_NO_STDIO
#include <stb_image.h>

#define STB_IMAGE_WRITE_STATIC
#define STB_IMAGE_WRITE_IMPLEMENTATION
#define STBI_WRITE_NO_STDIO
#include <stb_image_write.h>

#include <cassert>
#include <cstdio>
#include <memory>
#include <string>
#include <string_view>
#include <vector>

namespace {

using Png = std::vector<unsigned char>;

Png card(std::string_view name, std::string_view avatar = {}, bool occupied = false) {
    return prospero::profile_card(name, avatar, occupied);
}

void append(void *context, void *bytes, int size) {
    auto &out = *static_cast<std::string *>(context);
    out.append(static_cast<const char *>(bytes), static_cast<std::size_t>(size));
}

// A picture of one colour, as a profile's avatar file would be.
std::string avatar_png(int side, unsigned char r, unsigned char g, unsigned char b) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(side) * side * 3);
    for (std::size_t i = 0; i < pixels.size(); i += 3) {
        pixels[i] = r;
        pixels[i + 1] = g;
        pixels[i + 2] = b;
    }
    std::string png;
    assert(stbi_write_png_to_func(append, &png, side, side, 3, pixels.data(), side * 3));
    return png;
}

std::string avatar_jpeg(int side) {
    std::vector<unsigned char> pixels(static_cast<std::size_t>(side) * side * 3, 200);
    std::string jpeg;
    assert(stbi_write_jpg_to_func(append, &jpeg, side, side, 3, pixels.data(), 90));
    return jpeg;
}

// The card decodes as a 300 x 400 picture.
void check_picture(const Png &png) {
    static constexpr unsigned char signature[] = {0x89, 'P', 'N', 'G', '\r', '\n', 0x1a, '\n'};
    assert(png.size() > sizeof signature);
    assert(std::equal(std::begin(signature), std::end(signature), png.begin()));
    int w = 0, h = 0, channels = 0;
    const std::unique_ptr<stbi_uc, decltype(&stbi_image_free)> pixels(
        stbi_load_from_memory(png.data(), static_cast<int>(png.size()), &w, &h, &channels, 3), stbi_image_free);
    assert(pixels);
    assert(w == 300 && h == 400);
}

void renders() {
    const auto png = card("Anna");
    check_picture(png);
    // The same profile gives the same picture, so Moonlight's copy stays right.
    assert(card("Anna") == png);
    assert(card("Anna", {}, true) != png);
    check_picture(card("Anna", {}, true));
}

void names() {
    const auto without = card("\xe5\xa4\xaa\xe9\x83\x8e");  // 太郎: Inter has no Han
    check_picture(without);
    // Every name with a character the font lacks gives the card without a name, the whole name left off.
    assert(card("\xe3\x82\x86\xe3\x81\x8d") == without);       // ゆき
    assert(card("\xed\x95\x9c\xea\xb8\x80") == without);       // 한글
    assert(card("Anna \xe5\xa4\xaa\xe9\x83\x8e") == without);  // a Latin name with one of them
    // Invalid UTF-8 too: a stray continuation byte, a cut sequence, an overlong form, a surrogate.
    assert(card("\x80") == without);
    assert(card("Ann\xc3") == without);
    assert(card("\xc0\xaf") == without);
    assert(card("\xed\xa0\x80") == without);
    // Latin, Greek and Cyrillic are drawn.
    assert(card("Anna") != without);
    assert(card("\xce\x86\xce\xbd\xce\xbd\xce\xb1") != without);  // Άννα
    assert(card("\xd0\x90\xd0\xbd\xd0\xbd\xd0\xb0") != without);  // Анна
    assert(card("Zo\xc3\xab") != without);                        // Zoë
    // A profile without a name says "Profile".
    assert(card("") != without);
    // The longest name the console gives (63 bytes) is scaled to fit, not cut.
    const std::string longest(63, 'W');
    check_picture(card(longest));
    assert(card(longest) != card(longest.substr(0, 40)));
    // Control characters are drawn as spaces.
    assert(card("An\tna") == card("An na"));
}

void avatars() {
    const auto silhouette = card("Anna");
    const auto red = avatar_png(64, 220, 30, 30);
    check_picture(card("Anna", red));
    assert(card("Anna", red) != silhouette);
    assert(card("Anna", avatar_png(64, 30, 30, 220)) != card("Anna", red));
    assert(card("Anna", avatar_jpeg(64)) != silhouette);
    // A picture of the largest side stb is let decode, and one past it.
    assert(card("Anna", avatar_png(1024, 220, 30, 30)) != silhouette);
    assert(card("Anna", avatar_png(2000, 220, 30, 30)) == silhouette);
    // Bytes that aren't a picture, and a picture cut short.
    assert(card("Anna", "not a picture") == silhouette);
    assert(card("Anna", std::string_view(red).substr(0, red.size() / 2)) == silhouette);
    // A file over 1 MB isn't decoded at all, even when it starts with a good picture.
    std::string padded = red;
    padded.resize(1024 * 1024 + 1, '\0');
    assert(card("Anna", padded) == silhouette);
    padded.resize(1024 * 1024);
    assert(card("Anna", padded) == card("Anna", red));
}

}  // namespace

int main() {
    renders();
    names();
    avatars();
    std::puts("profile_card_test: ok");
}
