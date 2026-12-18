// imgdecode.h - picture decoders written for GhostReader (no libpng / libjpeg / gdk-pixbuf).
//
// PNG (all color types and bit depths, interlaced too), JPEG (baseline and progressive),
// GIF (first frame) and BMP.  The result is always straight (non-premultiplied) RGBA, 8 bits per channel.
#pragma once

#include <cstddef>
#include <cstdint>
#include <vector>

namespace gr {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> rgba;  // w*h*4
};

// Returns false if the format is unknown or the data is damaged.
bool decodeImage(const uint8_t *data, size_t size, Image &out);

// Size-limited: pictures larger than this many pixels are refused.
const long long kMaxImagePixels = 80LL * 1000 * 1000;

}  // namespace gr
