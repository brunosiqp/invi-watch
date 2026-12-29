// WebSocket client framing (RFC 6455), no heap, no Arduino: the same code runs on the watch and in
// the host tests against the real gateway. The bytes inside are the frames of docs/PROTOCOL.md.
//
// Used when the watch is outside the office (iPhone hotspot): the gateway is published as
// wss://host/watch by a Cloudflare Tunnel, which does not carry raw TCP.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

namespace watch {

constexpr size_t WS_HEADER_MAX = 8;  // client header for payloads under 64 KiB: 2 + 2 + 4 (mask)
enum WsOpcode : uint8_t { WS_CONT = 0, WS_TEXT = 1, WS_BINARY = 2, WS_CLOSE = 8, WS_PING = 9, WS_PONG = 10 };

// Masks `payload` in place and writes the header. Returns the header size, 0 if it is too big.
inline size_t wsFrame(uint8_t opcode, uint8_t* payload, size_t len, uint32_t mask, uint8_t head[WS_HEADER_MAX]) {
  if (len > 0xFFFF) return 0;
  size_t n = 0;
  head[n++] = (uint8_t)(0x80 | opcode);
  if (len < 126) head[n++] = (uint8_t)(0x80 | len);
  else { head[n++] = 0x80 | 126; head[n++] = (uint8_t)(len >> 8); head[n++] = (uint8_t)len; }
  uint8_t key[4];
  memcpy(key, &mask, 4);
  memcpy(head + n, key, 4);
  for (size_t i = 0; i < len; ++i) payload[i] ^= key[i & 3];
  return n + 4;
}

inline void base64(const uint8_t* in, size_t n, char* out) {
  static const char abc[] = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
  for (size_t i = 0; i < n; i += 3) {
    uint32_t v = (uint32_t)in[i] << 16 | (i + 1 < n ? (uint32_t)in[i + 1] << 8 : 0) | (i + 2 < n ? in[i + 2] : 0);
    *out++ = abc[v >> 18]; *out++ = abc[v >> 12 & 63];
    *out++ = i + 1 < n ? abc[v >> 6 & 63] : '='; *out++ = i + 2 < n ? abc[v & 63] : '=';
  }
  *out = 0;
}

// Writes the upgrade request. Returns its length, or 0 if it does not fit.
inline size_t wsRequest(const char* host, const char* path, const uint8_t nonce[16], char* out, size_t cap) {
  char key[25];
  base64(nonce, 16, key);
  const char* parts[] = {"GET ", path, " HTTP/1.1\r\nHost: ", host,
                         "\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nUser-Agent: invi-watch\r\n"
                         "Sec-WebSocket-Version: 13\r\nSec-WebSocket-Key: ", key, "\r\n\r\n"};
  size_t n = 0;
  for (const char* p : parts) {
    size_t k = strlen(p);
    if (n + k >= cap) return 0;
    memcpy(out + n, p, k);
    n += k;
  }
  out[n] = 0;
  return n;
}

// The answer must be a 101. The peer was already authenticated by TLS before this point, so the
// Sec-WebSocket-Accept hash (a guard against confused HTTP caches, not a security check) is not verified.
inline bool wsAccepted(const char* response) {
  return !strncmp(response, "HTTP/1.1 101", 12) && (response[12] == ' ' || response[12] == '\r');
}

// Incoming side. Data is handed over as it arrives, so a big message needs no big buffer.
class WsDecoder {
 public:
  struct Sink {
    virtual ~Sink() {}
    virtual void wsData(const uint8_t* data, size_t len) = 0;
    virtual void wsPing(const uint8_t* data, size_t len) = 0;  // answer with a WS_PONG
  };

  void reset() { have_ = 0; need_ = 2; left_ = 0; ctl_ = 0; inBody_ = false; }

  // False when the server closed or broke the stream: drop the connection.
  bool feed(uint8_t* data, size_t len, Sink& sink) {
    while (len) {
      if (!inBody_) {
        head_[have_++] = *data++; --len;
        if (have_ < need_) continue;
        if (have_ == 2) {
          uint8_t l = head_[1];
          op_ = head_[0] & 15;
          if ((head_[0] & 0x70) || (l & 0x80)) return false;           // extensions or a masked server frame
          if (op_ >= 8 && (l > 125 || !(head_[0] & 0x80))) return false;  // bad control frame
          if (l == 126) { need_ = 4; continue; }
          if (l == 127) { need_ = 10; continue; }
          left_ = l;
        } else if (need_ == 4) {
          left_ = (uint32_t)head_[2] << 8 | head_[3];
        } else {
          if (head_[2] | head_[3] | head_[4] | head_[5]) return false;  // over 4 GiB
          left_ = (uint32_t)head_[6] << 24 | (uint32_t)head_[7] << 16 | (uint32_t)head_[8] << 8 | head_[9];
        }
        have_ = 0; need_ = 2; ctl_ = 0;
        if (op_ == WS_CLOSE || op_ == WS_TEXT) return false;
        if (op_ != WS_CONT && op_ != WS_BINARY && op_ != WS_PING && op_ != WS_PONG) return false;
        if (left_) inBody_ = true;
        else if (op_ == WS_PING) sink.wsPing(control_, 0);
        continue;
      }
      size_t take = left_ < len ? left_ : len;
      if (op_ >= 8) { memcpy(control_ + ctl_, data, take); ctl_ += take; }
      else sink.wsData(data, take);
      data += take; len -= take; left_ -= (uint32_t)take;
      if (!left_) {
        inBody_ = false;
        if (op_ == WS_PING) sink.wsPing(control_, ctl_);
      }
    }
    return true;
  }

 private:
  uint8_t head_[10];
  uint8_t control_[125];
  size_t have_ = 0, need_ = 2, ctl_ = 0;
  uint32_t left_ = 0;
  uint8_t op_ = 0;
  bool inBody_ = false;
};

}  // namespace watch
