#pragma once

#include <HalStorage.h>

#include <cstdint>
#include <memory>

// Full-detail decode of progressive JPEGs. JPEGDEC only reads their DC scan (1/8 size), which
// leaves covers blurry. This keeps every coefficient in PSRAM instead, under a 6 MiB budget.
namespace ProgressiveJpeg {
struct PixelsDeleter {
  void operator()(uint8_t* pixels) const;
};
// Holds the decoder until freed: one progressive decode at a time.
using Pixels = std::unique_ptr<uint8_t, PixelsDeleter>;

// 8-bit grayscale, width * height bytes, top row first. Null for baseline or truncated JPEGs,
// images over maxWidth x maxHeight or the PSRAM budget, or while another decode holds the decoder.
// The file position is unspecified afterwards.
Pixels decodeGray(HalFile& file, int maxWidth, int maxHeight, int& width, int& height);
}  // namespace ProgressiveJpeg
