// Véu: image decoders written from scratch: PNG (zlib only for inflate), JPEG baseline and progressive, GIF, WebP
// (webp.cpp) and SVG (svg.cpp).
#pragma once
#include <cstdint>
#include <string>
#include <vector>

namespace web {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;  // w * h * 4, not premultiplied
    float density = 1;          // pixels per CSS pixel: an SVG is drawn sharper than its own size
};

constexpr int MAX_IMAGE_SIDE = 8192;
constexpr long MAX_IMAGE_PIXELS = 8L << 20;

// false when the format is unknown, the file is broken or the picture is too large; err says why
bool decode_image(const std::string &data, Image &out, std::string *err = nullptr);
bool decode_png(const std::string &data, Image &out, std::string *err = nullptr);
bool decode_jpeg(const std::string &data, Image &out, std::string *err = nullptr);
bool decode_gif(const std::string &data, Image &out, std::string *err = nullptr);
bool decode_webp(const std::string &data, Image &out, std::string *err = nullptr);
// "png", "jpeg", "gif", "webp", "svg" or ""
std::string image_format(const std::string &data);
// box filter down to at most max_w x max_h, keeping the proportion (never up)
Image downscale(const Image &in, int max_w, int max_h);

}  // namespace web
