// Watch wire protocol v1 (see docs/PROTOCOL.md). Header only, no heap, no Arduino:
// the same code runs on the ESP32-S3 and in the host tests.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace watch {

enum FrameType : uint8_t {
  HELLO = 1, AUDIO = 2, AUDIO_END = 3, FEEDBACK = 4,
  TEXT = 5, AUDIO_REPLY = 6, DONE = 7, ERROR = 8, NOTICE = 9,
  // Firmware updates (docs/UPDATES.md)
  UPDATE_OFFER = 10, UPDATE_ACCEPT = 11, UPDATE_CHUNK = 12, UPDATE_END = 13, UPDATE_RESULT = 14,
  PING = 15  // either way, empty: keeps an idle link open and proves it is alive
};

constexpr size_t HEADER_SIZE = 5;  // type (1) + payload length (4, big endian)

// Writes only the header; the payload already sits (or will be sent) right after it.
inline void encodeHeader(uint8_t type, uint32_t len, uint8_t* out) {
  out[0] = type;
  out[1] = (uint8_t)(len >> 24);
  out[2] = (uint8_t)(len >> 16);
  out[3] = (uint8_t)(len >> 8);
  out[4] = (uint8_t)len;
}

// Writes one frame into `out`. Returns the bytes written, or 0 if it does not fit.
inline size_t encode(uint8_t type, const uint8_t* payload, uint32_t len, uint8_t* out, size_t cap) {
  if (HEADER_SIZE + (size_t)len > cap) return 0;
  encodeHeader(type, len, out);
  if (len) memcpy(out + HEADER_SIZE, payload, len);
  return HEADER_SIZE + len;
}

// HELLO payload: "device_id" NUL "credential" [NUL "firmware version"]. The version lets the
// gateway offer an update; without it the watch simply never gets offers.
inline size_t encodeHello(const char* device, const char* credential, uint8_t* out, size_t cap,
                          const char* version = nullptr) {
  size_t d = strlen(device), c = strlen(credential), v = version ? strlen(version) : 0;
  uint32_t len = (uint32_t)(d + 1 + c + (version ? 1 + v : 0));
  if (HEADER_SIZE + len > cap) return 0;
  out[0] = HELLO;
  out[1] = 0; out[2] = 0; out[3] = (uint8_t)(len >> 8); out[4] = (uint8_t)len;
  memcpy(out + HEADER_SIZE, device, d);
  out[HEADER_SIZE + d] = 0;
  memcpy(out + HEADER_SIZE + d + 1, credential, c);
  if (version) {
    out[HEADER_SIZE + d + 1 + c] = 0;
    memcpy(out + HEADER_SIZE + d + 2 + c, version, v);
  }
  return HEADER_SIZE + len;
}

// UPDATE_ACCEPT payload: the version the person agreed to install.
inline size_t encodeUpdateAccept(const char* version, uint8_t* out, size_t cap) {
  return encode(UPDATE_ACCEPT, (const uint8_t*)version, (uint32_t)strlen(version), out, cap);
}

// UPDATE_RESULT payload: 1 byte (1 installed, 0 failed) + version or reason.
inline size_t encodeUpdateResult(bool ok, const char* text, uint8_t* out, size_t cap) {
  size_t t = strlen(text);
  uint32_t len = (uint32_t)(1 + t);
  if (HEADER_SIZE + len > cap) return 0;
  out[0] = UPDATE_RESULT;
  out[1] = 0; out[2] = 0; out[3] = (uint8_t)(len >> 8); out[4] = (uint8_t)len;
  out[HEADER_SIZE] = ok ? 1 : 0;
  memcpy(out + HEADER_SIZE + 1, text, t);
  return HEADER_SIZE + len;
}

// FEEDBACK payload: 1 byte (1 up, 0 down) + run id.
inline size_t encodeFeedback(bool positive, const char* runId, uint8_t* out, size_t cap) {
  size_t r = strlen(runId);
  uint32_t len = (uint32_t)(1 + r);
  if (HEADER_SIZE + len > cap) return 0;
  out[0] = FEEDBACK;
  out[1] = 0; out[2] = 0; out[3] = (uint8_t)(len >> 8); out[4] = (uint8_t)len;
  out[HEADER_SIZE] = positive ? 1 : 0;
  memcpy(out + HEADER_SIZE + 1, runId, r);
  return HEADER_SIZE + len;
}

// Incremental parser over a caller-owned buffer. Feed it whatever the network gives you.
class Parser {
 public:
  enum Result { NeedMore, GotFrame, Error };

  Parser(uint8_t* storage, size_t capacity) : buf_(storage), cap_(capacity) {}
  void use(uint8_t* storage, size_t capacity) { buf_ = storage; cap_ = capacity; reset(); }

  // Forget a half-received frame. Needed whenever the connection is replaced.
  void reset() { have_ = 0; got_ = 0; size_ = 0; done_ = false; }

  // Consumes bytes from `data`. Returns GotFrame as soon as a frame is complete (the rest stays
  // unconsumed: call again with data + consumed). Error means the stream is broken: close it.
  Result feed(const uint8_t* data, size_t len, size_t& consumed) {
    consumed = 0;
    if (done_) { reset(); }
    while (consumed < len) {
      if (have_ < HEADER_SIZE) {
        hdr_[have_++] = data[consumed++];
        if (have_ == HEADER_SIZE) {
          type_ = hdr_[0];
          if (type_ < HELLO || type_ > PING) return Error;
          size_ = ((uint32_t)hdr_[1] << 24) | ((uint32_t)hdr_[2] << 16) |
                  ((uint32_t)hdr_[3] << 8) | hdr_[4];
          if (size_ > cap_) return Error;  // bigger than we can hold
          got_ = 0;
          if (size_ == 0) { done_ = true; return GotFrame; }
        }
      } else {
        size_t take = size_ - got_;
        if (take > len - consumed) take = len - consumed;
        memcpy(buf_ + got_, data + consumed, take);
        got_ += take;
        consumed += take;
        if (got_ == size_) { done_ = true; return GotFrame; }
      }
    }
    return NeedMore;
  }

  uint8_t type() const { return type_; }
  const uint8_t* payload() const { return buf_; }
  size_t size() const { return size_; }

 private:
  uint8_t* buf_;
  size_t cap_;
  uint8_t hdr_[HEADER_SIZE];
  size_t have_ = 0, got_ = 0;
  uint32_t size_ = 0;
  uint8_t type_ = 0;
  bool done_ = false;
};

}  // namespace watch
