// The person's own animation for the idle screen, as tools/watch_flash.py packs it:
//   24 bytes   magic, u16 width, u16 height, u16 frames, u16 ms per frame, u32 body size, u32 CRC-32 of the body
//   body       per frame u16 x, y, w, h, u32 offset in the body, u32 size, and then the data they point to: 256 colours
//              RGB565 and the raw deflate (4 KB window) of one byte per pixel.
// Each frame holds only what changed since the one before, in colours of its own.
// No hardware here: src/animation.cpp draws it.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace watch {

struct AnimationFrame {
  uint16_t x, y, w, h;
  const uint8_t* data;   // after the colours
  uint32_t size;
  uint16_t color(int i) const { return (uint16_t)(data[i * 2 - 512] | data[i * 2 - 511] << 8); }
};

class Animation {
 public:
  static constexpr size_t HEADER = 24, COLORS = 512, ENTRY = 16;
  int frames = 0, frameMs = 0;
  uint32_t bodySize = 0, crc = 0;
  const uint8_t* body = nullptr;

  // Every number is checked here, so whoever draws never leaves the screen or the memory. The CRC is the caller's.
  bool open(const uint8_t* d, size_t cap, int width, int height) {
    body = nullptr;
    if (cap < HEADER || memcmp(d, "INVIANI1", 8) || u16(d + 8) != width || u16(d + 10) != height) return false;
    frames = u16(d + 12);
    frameMs = u16(d + 14);
    bodySize = u32(d + 16);
    crc = u32(d + 20);
    if (!frames || !frameMs || bodySize > cap - HEADER || bodySize < frames * ENTRY) return false;
    body = d + HEADER;
    for (int i = 0; i < frames; ++i) {
      AnimationFrame f = frame(i);
      uint32_t at = u32(body + i * ENTRY + 8), size = u32(body + i * ENTRY + 12);
      // The panel only takes even positions and sizes.
      if (((f.x | f.y | f.w | f.h) & 1) || f.x + f.w > width || f.y + f.h > height || size < COLORS || at > bodySize || size > bodySize - at) {
        body = nullptr;
        return false;
      }
    }
    return true;
  }

  AnimationFrame frame(int i) const {
    const uint8_t* e = body + i * ENTRY;
    return {u16(e), u16(e + 2), u16(e + 4), u16(e + 6), body + u32(e + 8) + COLORS, u32(e + 12) - (uint32_t)COLORS};
  }

 private:
  static uint16_t u16(const uint8_t* p) { return (uint16_t)(p[0] | p[1] << 8); }
  static uint32_t u32(const uint8_t* p) { return u16(p) | (uint32_t)u16(p + 2) << 16; }
};

}  // namespace watch
