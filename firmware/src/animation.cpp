#include "animation.h"

#include <LilyGoLib.h>
#include <app.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <frames.h>
#include <miniz.h>   // the decompressor in the chip's ROM

using namespace watch;

constexpr size_t OFFSET = 0xE0000, SLOT = 0x300000;   // in "spare", after the two pictures (tools/watch_flash.py)
constexpr size_t WINDOW = 4096, STRIP = 2048;      // bytes of history, pixels per trip to the panel

static Animation animations[PICTURE_SLOTS];
static const Animation* current = &animations[0];
static uint16_t colors[256];
static bool playing;
static int next;
static uint32_t startedAt;
static tinfl_decompressor* inflator;
static uint8_t* window;
static uint16_t* strip;
static struct { uint32_t frames, ms, worstUs, workUs, panelUs; } last;   // the latest time it played to the end
static uint32_t worstUs, workUs, panelUs, refused, cut;

static void load(PictureSlot slot) {
  Animation& animation = animations[slot];
  const esp_partition_t* area = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spare");
  const void* data;
  esp_partition_mmap_handle_t handle;
  if (!area || esp_partition_mmap(area, OFFSET + slot * SLOT, SLOT, ESP_PARTITION_MMAP_DATA, &data, &handle) != ESP_OK) return;
  if (!animation.open((const uint8_t*)data, SLOT, SCREEN_W, SCREEN_H) ||
      esp_rom_crc32_le(0, animation.body, animation.bodySize) != animation.crc) {
    animation.body = nullptr;
    esp_partition_munmap(handle);
    return;
  }
}

void animationBegin() { load(PICTURE_USUAL); load(PICTURE_LOW); }
bool animationOn(PictureSlot slot) { return animations[slot].body != nullptr; }

void animationStop() {
  if (playing && next < current->frames) ++cut;
  playing = false;
  heap_caps_free(inflator); inflator = nullptr;
  heap_caps_free(window); window = nullptr;
  heap_caps_free(strip); strip = nullptr;
}

void animationStart(PictureSlot slot, uint32_t now) {
  if (!animationOn(slot)) return;
  if (!playing) {     // borrowed only while it plays
    inflator = (tinfl_decompressor*)heap_caps_malloc(sizeof *inflator, MALLOC_CAP_SPIRAM);   // 11 KB: the fast memory is for the radios
    window = (uint8_t*)heap_caps_malloc(WINDOW, MALLOC_CAP_INTERNAL);
    strip = (uint16_t*)heap_caps_malloc(STRIP * 2, MALLOC_CAP_INTERNAL);
    if (!inflator || !window || !strip) { ++refused; animationStop(); return; }
  }
  current = &animations[slot];
  playing = true;
  next = 0;
  startedAt = now;
  worstUs = workUs = panelUs = 0;
}

static bool draw(const AnimationFrame& f) {
  if (!f.w || !f.h) return true;
  bool swap = instance.needSwapColors();
  for (int i = 0; i < 256; ++i) colors[i] = swap ? __builtin_bswap16(f.color(i)) : f.color(i);
  tinfl_init(inflator);
  const uint8_t* in = f.data;
  size_t left = f.size, at = 0, held = 0, full = STRIP / f.w / 2 * 2 * f.w;
  int y = f.y;
  for (;;) {
    size_t eaten = left, made = WINDOW - at;
    tinfl_status status = tinfl_decompress(inflator, in, &eaten, window, window + at, &made, 0);
    in += eaten;
    left -= eaten;
    for (const uint8_t *p = window + at, *end = p + made; p < end;) {
      size_t n = min((size_t)(end - p), full - held);
      for (uint16_t *out = strip + held, *stop = out + n; out < stop;) *out++ = colors[*p++];
      held += n;
      if (held == full || (y - f.y) * f.w + held == (size_t)f.w * f.h) {
        int rows = held / f.w;
        uint32_t since = micros();
        instance.pushColors(f.x, y, f.w, rows, strip);
        panelUs += micros() - since;
        y += rows;
        held = 0;
        if (y >= f.y + f.h) return status >= TINFL_STATUS_DONE;   // never past the frame, whatever the data says
      }
    }
    at = (at + made) & (WINDOW - 1);
    if (status != TINFL_STATUS_HAS_MORE_OUTPUT) return false;      // it ended before filling the frame
  }
}

bool animationTurn(uint32_t now) {
  if (!playing) return false;
  if (now - startedAt < (uint32_t)(next * current->frameMs)) return true;
  uint32_t since = micros();
  bool ok = draw(current->frame(next));
  uint32_t took = micros() - since;
  workUs += took;
  if (took > worstUs) worstUs = took;
  if (ok && ++next < current->frames) return true;
  if (ok) last = {(uint32_t)next, millis() - startedAt, worstUs, workUs, panelUs};
  animationStop();
  return false;
}

void animationReport(Print& out) {
  out.printf("animacao=%s\nanimacao_fraca=%s\nanimacao_sem_memoria=%u\nanimacao_cortada=%u\n", animationOn(PICTURE_USUAL) ? "sim" : "nao",
             animationOn(PICTURE_LOW) ? "sim" : "nao", (unsigned)refused, (unsigned)cut);
  if (last.frames)
    out.printf("animacao_quadros=%u\nanimacao_ms=%u\nanimacao_pior_us=%u\nanimacao_media_us=%u\nanimacao_painel_us=%u\n", (unsigned)last.frames,
               (unsigned)last.ms, (unsigned)last.worstUs, (unsigned)(last.workUs / last.frames), (unsigned)(last.panelUs / last.frames));
}
