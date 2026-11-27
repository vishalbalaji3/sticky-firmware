#include "ProgressiveJpeg.h"

#include <Arduino.h>
#include <HalMemory.h>
#include <Logging.h>

#include <algorithm>
#include <atomic>
#include <cstring>

namespace {
constexpr size_t kDecodeBudget = 6 * 1024 * 1024;
// stb owns each payload until STBI_FREE; the prefix accounts for its PSRAM cost.
struct BlockHeader {
  size_t bytes;
};
std::atomic_flag decoderBusy = ATOMIC_FLAG_INIT;
size_t liveBytes = 0;
void* imageAllocate(size_t bytes) {
  if (bytes > kDecodeBudget - sizeof(BlockHeader) || liveBytes > kDecodeBudget - bytes - sizeof(BlockHeader))
    return nullptr;
  auto memory = HalMemory::allocatePsram(bytes + sizeof(BlockHeader));
  if (!memory) return nullptr;
  auto* block = reinterpret_cast<BlockHeader*>(memory.release());
  block->bytes = bytes;
  liveBytes += bytes + sizeof(BlockHeader);
  return block + 1;
}
void imageFree(void* pointer) {
  if (!pointer) return;
  auto* block = static_cast<BlockHeader*>(pointer) - 1;
  liveBytes -= block->bytes + sizeof(BlockHeader);
  HalMemory::PsramDeleter{}(reinterpret_cast<uint8_t*>(block));
}
void* imageReallocate(void* pointer, size_t oldBytes, size_t newBytes) {
  void* next = imageAllocate(newBytes);
  if (!next) return nullptr;
  if (pointer) std::memcpy(next, pointer, std::min(oldBytes, newBytes));
  imageFree(pointer);
  return next;
}
}  // namespace

#define STB_IMAGE_STATIC
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_NO_THREAD_LOCALS
#define STBI_MAX_DIMENSIONS 3072
#define STBI_ASSERT(value) ((void)0)
#define STBI_MALLOC(bytes) imageAllocate(bytes)
#define STBI_REALLOC_SIZED(pointer, oldBytes, newBytes) imageReallocate(pointer, oldBytes, newBytes)
#define STBI_FREE(pointer) imageFree(pointer)
#define STB_IMAGE_IMPLEMENTATION
#include "../../third_party/stb/stb_image.h"

namespace {
bool progressive(HalFile& file) {
  uint8_t bytes[2];
  // stb tolerates truncated progressive scans; they cannot provide full detail.
  if (file.fileSize64() < 4 || !file.seek64(file.fileSize64() - 2) || file.read(bytes, 2) != 2 || bytes[0] != 0xff ||
      bytes[1] != 0xd9)
    return false;
  if (!file.seekSet(0) || file.read(bytes, 2) != 2 || bytes[0] != 0xff || bytes[1] != 0xd8) return false;
  for (int segment = 0; segment < 256; ++segment) {
    if (file.read(bytes, 2) != 2 || bytes[0] != 0xff) return false;
    while (bytes[1] == 0xff)
      if (file.read(bytes + 1, 1) != 1) return false;
    if (bytes[1] == 0xc2) return true;
    if (bytes[1] == 0xc0 || bytes[1] == 0xda || bytes[1] == 0xd9) return false;
    if (bytes[1] == 0x01 || (bytes[1] >= 0xd0 && bytes[1] <= 0xd7)) continue;
    if (file.read(bytes, 2) != 2) return false;
    const unsigned length = unsigned(bytes[0]) * 256 + bytes[1];
    if (length < 2 || !file.seekCur(length - 2)) return false;
  }
  return false;
}
struct Input {
  HalFile& file;
  unsigned bytes = 0;
  bool failed = false;
};
int read(void* user, char* out, int bytes) {
  auto& in = *static_cast<Input*>(user);
  if (in.failed) return 0;
  const int count = in.file.read(out, bytes);
  if (count > 0) in.bytes += count;
  if (in.bytes >= 8192) {
    in.bytes = 0;
    delay(1);
  }
  return std::max(0, count);
}
void skip(void* user, int bytes) {
  auto& in = *static_cast<Input*>(user);
  const int64_t next = int64_t(in.file.position()) + bytes;
  if (next < 0 || uint64_t(next) > in.file.fileSize64() || !in.file.seek64(uint64_t(next))) in.failed = true;
}
int eof(void* user) {
  const auto& in = *static_cast<Input*>(user);
  return in.failed || !in.file.available();
}
}  // namespace

void ProgressiveJpeg::PixelsDeleter::operator()(uint8_t* pixels) const {
  stbi_image_free(pixels);
  decoderBusy.clear();
}

ProgressiveJpeg::Pixels ProgressiveJpeg::decodeGray(HalFile& file, int maxWidth, int maxHeight, int& width,
                                                    int& height) {
  if (!progressive(file) || decoderBusy.test_and_set()) return nullptr;
  struct Release {
    bool armed = true;
    ~Release() {
      if (armed) decoderBusy.clear();
    }
  } release;
  Input input{file};
  const stbi_io_callbacks callbacks{read, skip, eof};
  int components = 0;
  if (!file.seekSet(0)) return nullptr;
  if (!stbi_info_from_callbacks(&callbacks, &input, &width, &height, &components) || width <= 0 || height <= 0 ||
      width > maxWidth || height > maxHeight)
    return nullptr;
  if (!file.seekSet(0)) return nullptr;
  auto* pixels = stbi_load_from_callbacks(&callbacks, &input, &width, &height, &components, 1);
  if (!pixels || input.failed) {
    if (pixels) stbi_image_free(pixels);
    LOG_ERR("JPG", "Progressive JPEG full decode unavailable: %s", stbi_failure_reason());
    return nullptr;
  }
  release.armed = false;
  return Pixels(pixels);
}
