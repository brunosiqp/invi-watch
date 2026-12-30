#include "picture.h"

#include <app.h>
#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>
#include <string.h>

struct Header { char magic[8]; uint16_t width, height; uint32_t crc; };
static_assert(sizeof(Header) == 16, "the same 16 bytes as tools/watch_flash.py");
constexpr size_t PIXELS = watch::SCREEN_W * watch::SCREEN_H * 2, SLOT = 0x70000;

static uint16_t* pixels[PICTURE_SLOTS];

const uint16_t* pictureLoad(PictureSlot slot) {
  const esp_partition_t* area = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spare");
  Header h;
  if (!area || esp_partition_read(area, slot * SLOT, &h, sizeof h) != ESP_OK) return nullptr;
  if (memcmp(h.magic, "INVIPIC1", 8) || h.width != watch::SCREEN_W || h.height != watch::SCREEN_H) return nullptr;
  uint16_t* data = (uint16_t*)heap_caps_malloc(PIXELS, MALLOC_CAP_SPIRAM);
  if (!data) return nullptr;
  if (esp_partition_read(area, slot * SLOT + sizeof h, data, PIXELS) != ESP_OK ||
      esp_rom_crc32_le(0, (const uint8_t*)data, PIXELS) != h.crc) {   // half written: better no picture
    heap_caps_free(data);
    return nullptr;
  }
  return pixels[slot] = data;
}

bool pictureOn(PictureSlot slot) { return pixels[slot] != nullptr; }
