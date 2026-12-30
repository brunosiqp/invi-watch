// Reads the iPhone's notifications (Apple Notification Center Service): the short event that announces one,
// the request for its text, and the answer, which arrives in pieces. No Bluetooth here: see src/ble.cpp.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace watch {

struct AncsEvent {
  uint32_t uid;
  bool call;       // somebody is calling
  bool worthIt;    // new, not silenced, and not something that was already on the iPhone when we connected
  bool quiet;      // new but silenced: nobody should see it, though it may bring the numbers of the Health app
};

inline bool parseAncsEvent(const uint8_t* d, size_t n, AncsEvent& e) {
  if (n < 8) return false;
  const uint8_t SILENT = 1, PRE_EXISTING = 4;
  bool fresh = d[0] == 0 && !(d[1] & PRE_EXISTING);
  e.worthIt = fresh && !(d[1] & SILENT);
  e.quiet = fresh && d[1] & SILENT;
  e.call = d[2] == 1;
  e.uid = (uint32_t)d[4] | (uint32_t)d[5] << 8 | (uint32_t)d[6] << 16 | (uint32_t)d[7] << 24;
  return true;
}

constexpr uint16_t ANCS_TITLE = 64, ANCS_MESSAGE = 200;
constexpr size_t ANCS_REQUEST = 11;

inline void ancsRequest(uint32_t uid, uint8_t (&out)[ANCS_REQUEST]) {
  const uint8_t r[ANCS_REQUEST] = {0, (uint8_t)uid, (uint8_t)(uid >> 8), (uint8_t)(uid >> 16), (uint8_t)(uid >> 24),
                                   1, (uint8_t)ANCS_TITLE, 0, 3, (uint8_t)ANCS_MESSAGE, 0};
  memcpy(out, r, sizeof r);
}

// Keeps what the watch's fonts can draw: Latin letters stay, typographic quotes become plain, emoji go away.
// Never leaves half a character, whatever the iPhone cut.
inline size_t plainText(const uint8_t* in, size_t n, char* out, size_t cap) {
  size_t w = 0;
  for (size_t i = 0; i < n;) {
    uint8_t c = in[i];
    size_t len = c < 0x80 ? 1 : c >= 0xC2 && c < 0xE0 ? 2 : c >= 0xE0 && c < 0xF0 ? 3 : c >= 0xF0 && c < 0xF5 ? 4 : 0;
    if (!len) { ++i; continue; }
    if (i + len > n) break;
    char put[4];
    size_t m = 0;
    if (len == 1) {
      char ascii = c < 0x20 || c == 0x7F ? ' ' : (char)c;
      if (ascii != ' ' || (w && out[w - 1] != ' ')) put[m++] = ascii;
    } else if (len == 2 && c <= 0xC3) {        // up to U+00FF: the Portuguese accents
      put[m++] = (char)c;
      put[m++] = (char)in[i + 1];
    } else if (len == 3 && c == 0xE2 && in[i + 1] == 0x80) {
      uint8_t k = in[i + 2];
      if (k == 0x98 || k == 0x99) put[m++] = '\'';
      else if (k == 0x9C || k == 0x9D) put[m++] = '"';
      else if (k == 0x93 || k == 0x94) put[m++] = '-';
      else if (k == 0xA6) { put[0] = put[1] = put[2] = '.'; m = 3; }
    }
    if (w + m >= cap) break;
    memcpy(out + w, put, m);
    w += m;
    i += len;
  }
  while (w && out[w - 1] == ' ') --w;
  if (cap) out[w] = 0;
  return w;
}

class AncsReply {
 public:
  enum Result { More, Done, Bad };

  void begin(uint32_t uid) { uid_ = uid; have_ = 0; }

  Result feed(const uint8_t* d, size_t n) {
    if (n > sizeof buf_ - have_) return Bad;
    memcpy(buf_ + have_, d, n);
    have_ += n;
    if (have_ < 5) return More;
    uint32_t uid = (uint32_t)buf_[1] | (uint32_t)buf_[2] << 8 | (uint32_t)buf_[3] << 16 | (uint32_t)buf_[4] << 24;
    if (buf_[0] != 0 || uid != uid_) return Bad;
    size_t at = 5;
    const uint8_t ids[2] = {1, 3};
    for (int i = 0; i < 2; ++i) {
      if (have_ < at + 3) return More;
      size_t len = buf_[at + 1] | (size_t)buf_[at + 2] << 8;
      if (buf_[at] != ids[i] || len > (i ? ANCS_MESSAGE : ANCS_TITLE)) return Bad;
      at += 3;
      if (have_ < at + len) return More;
      start_[i] = at;
      len_[i] = len;
      at += len;
    }
    return Done;
  }

  // Title and text apart. Call after Done.
  void parts(char* title, size_t titleCap, char* message, size_t messageCap) const {
    plainText(buf_ + start_[0], len_[0], title, titleCap);
    plainText(buf_ + start_[1], len_[1], message, messageCap);
  }

  // "Ana: chego em 5 minutos". Call after Done. 0 = nothing that can be drawn.
  size_t text(char* out, size_t cap) const {
    size_t w = plainText(buf_ + start_[0], len_[0], out, cap);
    char message[ANCS_MESSAGE + 1];
    size_t m = plainText(buf_ + start_[1], len_[1], message, sizeof message);
    if (w && m && w + 2 < cap) { out[w++] = ':'; out[w++] = ' '; }
    if (w + m + 1 > cap) {
      m = cap - w - 1;
      while (m && ((uint8_t)message[m] & 0xC0) == 0x80) --m;
    }
    memcpy(out + w, message, m);
    out[w + m] = 0;
    return w + m;
  }

 private:
  uint8_t buf_[5 + 3 + ANCS_TITLE + 3 + ANCS_MESSAGE];
  size_t have_ = 0, start_[2] = {0, 0}, len_[2] = {0, 0};
  uint32_t uid_ = 0;
};

}  // namespace watch
