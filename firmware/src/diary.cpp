#include "diary.h"

#include <LilyGoLib.h>
#include <esp_partition.h>
#include <esp_system.h>
#include <journal.h>
#include <time.h>

#include "ble.h"
#include "device.h"

using namespace watch;

constexpr size_t OFFSET = 0x6E0000;                // in "spare", after the animations (tools/watch_flash.py)
constexpr uint32_t EVERY_MS = 5 * 60 * 1000, NEAR_END_MS = 60 * 1000, FIRST_MS = 3000;
constexpr time_t TIME_IS_REAL = 1782864000;        // the same limit as main.cpp

static struct {
  const esp_partition_t* area = nullptr;
  bool read(size_t at, void* d, size_t n) { return area && esp_partition_read(area, OFFSET + at, d, n) == ESP_OK; }
  bool write(size_t at, const void* d, size_t n) { return area && esp_partition_write(area, OFFSET + at, d, n) == ESP_OK; }
  bool erase(size_t at) { return area && esp_partition_erase_range(area, OFFSET + at, 4096) == ESP_OK; }
} flash;
static Journal<decltype(flash)> journal(flash);

void diaryBegin() {
  flash.area = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "spare");
  if (flash.area && flash.area->size < OFFSET + journal.SIZE) flash.area = nullptr;
  if (flash.area) journal.begin();
}

static uint16_t cap(uint32_t n) { return n > 0xFFFF ? 0xFFFF : (uint16_t)n; }

void diaryLoop(uint32_t now, const Snapshot& snap, bool lit, bool cable) {
  static uint32_t lastTurn, since, litMs, wifiMs;
  static bool started = true, wasCable;
  static uint8_t percentNow = 255;
  static Presses before;
  uint32_t passed = now - lastTurn;
  lastTurn = now;
  if (lit) litMs += passed;
  if (snap.wifi) wifiMs += passed;

  uint32_t wait = started ? FIRST_MS : percentNow <= 5 && !cable ? NEAR_END_MS : EVERY_MS;
  if (now - since < wait && (started || cable == wasCable)) return;

  JournalEntry e;
  float percent = instance.getBatteryPercent(), volts = instance.getBattVoltage();   // the real ones, whatever a test pretends
  percentNow = percent >= 0 && percent <= 100 ? (uint8_t)percent : 255;
  time_t at = time(nullptr);
  const Presses& p = devicePresses();
  e.time = at >= TIME_IS_REAL ? (uint32_t)at : 0;
  e.percent = percentNow;
  e.millivolts = cap((uint32_t)(volts < 100 ? volts * 1000 : volts));
  e.flags = (cable ? e.CABLE : 0) | (snap.wifi ? e.WIFI : 0) | (!strcmp(bleStatus(), "conectado") ? e.PHONE : 0) | (started ? e.STARTED : 0);
  e.seconds = cap((now - since) / 1000);
  e.lit = cap(litMs / 1000);
  e.wifi = cap(wifiMs / 1000);
  e.touches = cap(p.touch - before.touch);
  e.notices = cap(p.notices - before.notices);
  e.raises = cap(p.raises - before.raises);
  e.steps = cap(snap.steps);
  e.reason = started ? (uint8_t)esp_reset_reason() : 0;
  journal.append(e);

  before = p;
  since = now;
  litMs = wifiMs = 0;
  started = false;
  wasCable = cable;
}

uint32_t diaryLast() { return flash.area ? journal.last() : 0; }

void diaryPrint(Print& out, uint32_t after) {
  if (!flash.area) return;
  journal.each(after, [&](const JournalEntry& e) {
    for (uint32_t start = millis(); out.availableForWrite() < 128 && millis() - start < 2000;) delay(1);
    out.printf("diario=%u,%u,%u,%d,%u,%u,%u,%u,%u,%u,%u,%u,%u\n", (unsigned)e.seq, (unsigned)e.time, e.millivolts, e.percent == 255 ? -1 : e.percent,
               e.flags, e.seconds, e.lit, e.touches, e.notices, e.raises, e.steps, e.wifi, e.reason);
  });
}
