// The diary of battery and use: one entry of 32 bytes every few minutes, in a ring of flash that survives a dead battery.
// No Arduino: src/diary.cpp brings the flash and the numbers, tools/watch_diary.py reads it on the PC.
#pragma once
#include <stddef.h>
#include <stdint.h>

namespace watch {

struct JournalEntry {
  uint32_t seq = 0;             // grows by one per entry, across restarts
  uint32_t time = 0;            // UTC; 0 = the clock was not set
  uint16_t millivolts = 0;
  uint8_t percent = 255;        // 255 = unknown
  uint8_t flags = 0;            // see below
  uint16_t seconds = 0;         // covered by this entry, and all that follows happened in them
  uint16_t lit = 0;             // seconds with the screen on
  uint16_t touches = 0, notices = 0, raises = 0;
  uint16_t steps = 0;           // of the day so far
  uint16_t wifi = 0;            // seconds connected
  uint8_t reason = 0;           // esp_reset_reason(), in the first entry after a start
  uint8_t version = 1;
  uint32_t crc = 0;
  static constexpr uint8_t CABLE = 1, WIFI = 2, PHONE = 4, STARTED = 8;
};
static_assert(sizeof(JournalEntry) == 32, "written to flash as it is");

// Flash: read(at, buffer, size), write(at, data, size) and erase(at) of a 4 KB sector, each true when it worked.
template <class Flash>
class Journal {
 public:
  static constexpr size_t ENTRY = 32, SECTOR = 4096 / ENTRY, SLOTS = 16 * SECTOR, SIZE = SLOTS * ENTRY;  // a week, one entry each 5 min

  explicit Journal(Flash& flash) : flash_(flash) {}

  void begin() {
    bool any = false;
    next_ = 0;
    seq_ = 1;
    for (size_t i = 0; i < SLOTS; ++i) {
      JournalEntry e;
      if (read(i, e) && (!any || e.seq >= seq_)) { any = true; seq_ = e.seq + 1; next_ = (i + 1) % SLOTS; }
    }
  }

  uint32_t last() const { return seq_ - 1; }

  bool append(JournalEntry e) {
    e.seq = seq_;
    e.crc = crc(e);
    if (next_ % SECTOR && !blank(next_)) next_ = (next_ / SECTOR + 1) * SECTOR % SLOTS;   // the power went away half way through a write
    if (next_ % SECTOR == 0 && !flash_.erase(next_ * ENTRY)) return false;                // the oldest ones leave
    size_t at = next_;
    next_ = (next_ + 1) % SLOTS;
    if (!flash_.write(at * ENTRY, &e, ENTRY)) return false;
    ++seq_;
    return true;
  }

  // Oldest first, only those after `after`.
  template <class Use>
  void each(uint32_t after, Use use) {
    for (size_t i = 0; i < SLOTS; ++i) {
      JournalEntry e;
      if (read((next_ + i) % SLOTS, e) && e.seq > after) use(e);
    }
  }

 private:
  static uint32_t crc(const JournalEntry& e) {
    uint32_t c = 0xFFFFFFFF;
    const uint8_t* p = (const uint8_t*)&e;
    for (size_t i = 0; i < offsetof(JournalEntry, crc); ++i) {
      c ^= p[i];
      for (int b = 0; b < 8; ++b) c = c >> 1 ^ (c & 1 ? 0xEDB88320u : 0);
    }
    return ~c;
  }
  bool read(size_t slot, JournalEntry& e) { return flash_.read(slot * ENTRY, &e, ENTRY) && e.version == 1 && e.crc == crc(e); }
  bool blank(size_t slot) {
    uint8_t d[ENTRY];
    if (!flash_.read(slot * ENTRY, d, ENTRY)) return false;
    for (uint8_t b : d) if (b != 0xFF) return false;
    return true;
  }

  Flash& flash_;
  size_t next_ = 0;
  uint32_t seq_ = 1;
};

}  // namespace watch
