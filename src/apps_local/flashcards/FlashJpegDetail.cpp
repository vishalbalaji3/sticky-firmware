#include "FlashJpegDetail.h"

#include <Arduino.h>
#include <ProgressiveJpeg.h>

namespace flashcards {
bool progressiveJpegDetail(HalFile& source, HalFile& destination, study::ImageRef& ref) {
  int width = 0, height = 0;
  const auto pixels = ProgressiveJpeg::decodeGray(source, study::kMaxZoomWidth, study::kMaxZoomHeight, width, height);
  if (!pixels) return false;
  if (destination.position() > 512u * 1024 * 1024 - unsigned(width * height)) return false;
  ref = {uint32_t(destination.position()), uint16_t(width), uint16_t(height), uint16_t(width), 8};
  uint32_t nearBlackWhite = 0;
  for (int y = 0; y < height; ++y) {
    const uint8_t* row = pixels.get() + y * width;
    for (int x = 0; x < width; ++x) nearBlackWhite += row[x] < 32 || row[x] > 223;
    if (destination.write(row, width) != size_t(width)) return false;
    if (!(y % 16)) delay(1);
  }
  ref.highContrast = uint64_t(nearBlackWhite) * 100 >= uint64_t(width) * height * 95;
  return true;
}
}  // namespace flashcards
