#include "sound.h"

#include <esp_heap_caps.h>
#include <esp_partition.h>
#include <esp_rom_crc.h>

#include "audio.h"

struct Header { char magic[8]; uint32_t bytes, crc; };
static_assert(sizeof(Header) == 16, "the same 16 bytes as tools/watch_flash.py");
constexpr size_t OFFSET = 0x6F0000, MOST = 16000 * 2 * 10;   // in "spare", after the diary; 10 s, half of what audio.cpp can queue

static uint8_t* pcm;
static size_t bytes;
static bool mine;          // what is playing is this sound, not a voice

void soundBegin() {
  const esp_partition_t* area = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spare");
  Header h;
  if (!area || area->size < OFFSET + sizeof h + MOST || esp_partition_read(area, OFFSET, &h, sizeof h) != ESP_OK) return;
  if (memcmp(h.magic, "INVISOM1", 8) || !h.bytes || h.bytes % 2 || h.bytes > MOST) return;
  uint8_t* data = (uint8_t*)heap_caps_malloc(h.bytes, MALLOC_CAP_SPIRAM);
  if (!data) return;
  if (esp_partition_read(area, OFFSET + sizeof h, data, h.bytes) != ESP_OK || esp_rom_crc32_le(0, data, h.bytes) != h.crc) {
    heap_caps_free(data);  // half written: better no sound
    return;
  }
  pcm = data;
  bytes = h.bytes;
}

bool soundOn() { return pcm != nullptr; }
uint32_t soundMs() { return bytes / 32; }

void soundPlay() {
  if (!pcm) return;
  if (audioPlaying()) {
    if (!mine) return;
    audioStop();
    for (uint32_t since = millis(); audioStopping() && millis() - since < 60;) delay(1);   // the player looks every 16 ms
  }
  mine = true;
  audioPlay(pcm, bytes);   // fits in the queue: does not wait
}

void soundStop() {
  if (mine && audioPlaying()) audioStop();
  mine = false;
}
