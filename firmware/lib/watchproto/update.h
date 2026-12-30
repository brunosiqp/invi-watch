// Firmware updates, independent of the hardware and of where the image comes from (GitHub Releases
// or the gateway). One rule for both: nothing is activated before size, SHA-256 and signature match.
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

#include "sha256.h"

namespace watch {

constexpr size_t VERSION_MAX = 16;
constexpr size_t NOTES_MAX = 160;
constexpr size_t FILE_MAX = 64;
constexpr size_t SIGNATURE_MAX = 80;  // ECDSA P-256 in DER is at most 72 bytes

// "1.2.3" or "v1.2.3" -> three numbers. Anything else is refused.
inline bool parseVersion(const char* s, uint32_t out[3]) {
  if (!s) return false;
  if (*s == 'v') ++s;
  for (int part = 0; part < 3; ++part) {
    if (*s < '0' || *s > '9') return false;
    uint32_t n = 0;
    int digits = 0;
    while (*s >= '0' && *s <= '9') {
      if (++digits > 6) return false;
      n = n * 10 + (uint32_t)(*s++ - '0');
    }
    out[part] = n;
    if (part < 2 && *s++ != '.') return false;
  }
  return *s == 0;
}

// True only when both are valid and `offered` is strictly newer: a release never downgrades a watch.
inline bool isNewer(const char* offered, const char* current) {
  uint32_t a[3], b[3];
  if (!parseVersion(offered, a) || !parseVersion(current, b)) return false;
  for (int i = 0; i < 3; ++i)
    if (a[i] != b[i]) return a[i] > b[i];
  return false;
}

// The flash side of an update. The defaults refuse, so a device without support installs nothing.
struct Flash {
  virtual ~Flash() {}
  virtual bool otaBegin(uint32_t size) { (void)size; return false; }  // open the inactive slot
  virtual bool otaWrite(const uint8_t* data, size_t len) { (void)data; (void)len; return false; }
  // ECDSA P-256 / SHA-256 over `msg`, with the public key baked into the firmware.
  virtual bool verifySignature(const uint8_t* msg, size_t msgLen, const uint8_t* sig, size_t sigLen) {
    (void)msg; (void)msgLen; (void)sig; (void)sigLen; return false;
  }
  virtual bool otaFinish() { return false; }  // make the new slot bootable (not yet "valid")
  virtual void otaAbort() {}
};

// Checks an image while it streams into flash. Every function returns nullptr on success or the
// reason it stopped; on failure the slot was already aborted.
class Updater {
 public:
  explicit Updater(Flash& flash) : flash_(flash) {}

  const char* begin(const char* version, uint32_t size, const char* sha256Hex) {
    size_t v = strlen(version);
    if (!size || !v || v >= VERSION_MAX || strlen(sha256Hex) != 64) return "bad offer";
    memcpy(version_, version, v + 1);
    memcpy(sha_, sha256Hex, 65);
    size_ = size; received_ = 0;
    hash_.reset();
    active_ = flash_.otaBegin(size);
    return active_ ? nullptr : "could not open flash";
  }

  const char* write(const uint8_t* data, size_t len) {
    if (!active_) return "no update running";
    if (len > size_ - received_) return stop("image larger than announced");
    hash_.update(data, len);
    if (!flash_.otaWrite(data, len)) return stop("flash write failed");
    received_ += (uint32_t)len;
    return nullptr;
  }

  // Order matters: size, hash, signature, and only then commit.
  const char* finish(const uint8_t* sig, size_t sigLen) {
    if (!active_) return "no update running";
    if (received_ != size_) return stop("image incomplete");
    uint8_t digest[32];
    char hex[65];
    hash_.final(digest);
    toHex(digest, 32, hex);
    if (memcmp(hex, sha_, 64) != 0) return stop("hash mismatch");
    char msg[VERSION_MAX + 96];
    size_t m = signedMessage(msg);
    if (!flash_.verifySignature((const uint8_t*)msg, m, sig, sigLen)) return stop("bad signature");
    active_ = false;
    return flash_.otaFinish() ? nullptr : "could not activate image";
  }

  void abort() { if (active_) stop(""); }
  bool active() const { return active_; }
  uint32_t received() const { return received_; }
  uint32_t size() const { return size_; }
  const char* version() const { return version_; }

 private:
  const char* stop(const char* why) {
    active_ = false;
    flash_.otaAbort();
    return why;
  }

  // Exactly watchgw.updates.signed_message(version, size, sha256).
  size_t signedMessage(char* msg) const {
    size_t m = 14;
    memcpy(msg, "invi-watch-fw\n", m);
    size_t v = strlen(version_);
    memcpy(msg + m, version_, v); m += v;
    msg[m++] = '\n';
    char num[12];
    size_t d = 0;
    uint32_t x = size_;
    do { num[d++] = (char)('0' + x % 10); x /= 10; } while (x);
    while (d) msg[m++] = num[--d];
    msg[m++] = '\n';
    memcpy(msg + m, sha_, 64);
    return m + 64;
  }

  Flash& flash_;
  Sha256 hash_;
  bool active_ = false;
  char version_[VERSION_MAX] = {0};
  char sha_[65] = {0};
  uint32_t size_ = 0, received_ = 0;
};

// manifest.json as written by tools/release.py. Fixed sizes: a value that does not fit is an error.
struct Manifest {
  char version[VERSION_MAX];
  char sha256[65];
  char file[FILE_MAX];
  char notes[NOTES_MAX];  // cut if longer (it is only shown)
  uint8_t signature[SIGNATURE_MAX];
  size_t signatureLen;
  uint32_t size;
};

namespace detail {
struct Json {
  const char* p;
  const char* end;
  void space() { while (p < end && (*p == ' ' || *p == '\n' || *p == '\r' || *p == '\t')) ++p; }
  bool eat(char c) { space(); if (p < end && *p == c) { ++p; return true; } return false; }

  static int hexDigit(char c) {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
  }
  bool hex4(uint32_t& v) {
    if (end - p < 4) return false;
    v = 0;
    for (int i = 0; i < 4; ++i) {
      int h = hexDigit(*p++);
      if (h < 0) return false;
      v = v << 4 | (uint32_t)h;
    }
    return true;
  }

  // Reads a string into out (NUL terminated). `fits` turns false when it had to be cut; a cut never
  // splits a UTF-8 character.
  bool string(char* out, size_t cap, bool& fits) {
    if (!eat('"')) return false;
    size_t n = 0;
    bool full = false;
    while (p < end && *p != '"') {
      char u[4];
      size_t k = 1;
      unsigned char c = (unsigned char)*p++;
      if (c == '\\') {
        if (p >= end) return false;
        char e = *p++;
        if (e == 'n' || e == 't' || e == 'r') u[0] = ' ';
        else if (e == '"' || e == '\\' || e == '/') u[0] = e;
        else if (e == 'b' || e == 'f') u[0] = ' ';
        else if (e == 'u') {
          uint32_t v, lo;
          if (!hex4(v)) return false;
          if (v >= 0xD800 && v < 0xDC00) {
            if (end - p < 6 || p[0] != '\\' || p[1] != 'u') return false;
            p += 2;
            if (!hex4(lo) || lo < 0xDC00 || lo > 0xDFFF) return false;
            v = 0x10000 + ((v - 0xD800) << 10) + (lo - 0xDC00);
          }
          if (v < 0x20) v = ' ';
          if (v < 0x80) { u[0] = (char)v; }
          else if (v < 0x800) { u[0] = (char)(0xC0 | v >> 6); u[1] = (char)(0x80 | (v & 63)); k = 2; }
          else if (v < 0x10000) { u[0] = (char)(0xE0 | v >> 12); u[1] = (char)(0x80 | ((v >> 6) & 63)); u[2] = (char)(0x80 | (v & 63)); k = 3; }
          else { u[0] = (char)(0xF0 | v >> 18); u[1] = (char)(0x80 | ((v >> 12) & 63)); u[2] = (char)(0x80 | ((v >> 6) & 63)); u[3] = (char)(0x80 | (v & 63)); k = 4; }
        } else return false;
      } else {
        u[0] = (char)c;
        size_t extra = c >= 0xF0 ? 3 : c >= 0xE0 ? 2 : c >= 0xC0 ? 1 : 0;
        if ((size_t)(end - p) < extra) return false;
        for (size_t i = 0; i < extra; ++i) u[k++] = *p++;
      }
      if (full || n + k >= cap) { full = true; continue; }
      memcpy(out + n, u, k);
      n += k;
    }
    out[n] = 0;
    fits = !full;
    return eat('"');
  }

  bool number(uint32_t& v) {
    space();
    if (p >= end || *p < '0' || *p > '9') return false;
    uint64_t n = 0;
    while (p < end && *p >= '0' && *p <= '9') {
      n = n * 10 + (uint64_t)(*p++ - '0');
      if (n > 0xFFFFFFFFull) return false;
    }
    v = (uint32_t)n;
    return true;
  }

  // Skips a scalar of an unknown key (new keys must not break old watches). No nesting on purpose.
  bool skip() {
    space();
    if (p < end && *p == '"') { char tmp[4]; bool f; return string(tmp, sizeof tmp, f); }
    const char* s = p;
    while (p < end && *p != ',' && *p != '}' && *p != '{' && *p != '[') ++p;
    return p > s && p < end && (*p == ',' || *p == '}');
  }
};
}  // namespace detail

// True only for a complete, well-formed manifest that this watch could install.
inline bool parseManifest(const char* text, size_t len, Manifest& m) {
  memset(&m, 0, sizeof m);
  detail::Json j = {text, text + len};
  if (!j.eat('{')) return false;
  bool more = !j.eat('}');
  while (more) {
    char key[16];
    bool fits, ok;
    if (!j.string(key, sizeof key, fits) || !j.eat(':')) return false;
    if (fits && !strcmp(key, "version")) ok = j.string(m.version, sizeof m.version, fits) && fits;
    else if (fits && !strcmp(key, "sha256")) ok = j.string(m.sha256, sizeof m.sha256, fits) && fits;
    else if (fits && !strcmp(key, "file")) ok = j.string(m.file, sizeof m.file, fits) && fits;
    else if (fits && !strcmp(key, "notes")) ok = j.string(m.notes, sizeof m.notes, fits);
    else if (fits && !strcmp(key, "size")) ok = j.number(m.size);
    else if (fits && !strcmp(key, "signature")) {
      char hex[SIGNATURE_MAX * 2 + 1];
      ok = j.string(hex, sizeof hex, fits) && fits && strlen(hex) % 2 == 0;
      for (size_t i = 0; ok && hex[i]; i += 2) {
        int a = detail::Json::hexDigit(hex[i]), b = detail::Json::hexDigit(hex[i + 1]);
        ok = a >= 0 && b >= 0;
        m.signature[m.signatureLen++] = (uint8_t)(a << 4 | b);
      }
    } else ok = j.skip();
    if (!ok) return false;
    if (j.eat('}')) more = false;
    else if (!j.eat(',')) return false;
  }
  uint32_t v[3];
  if (!parseVersion(m.version, v) || m.version[0] == 'v' || !m.size || strlen(m.sha256) != 64 || !m.signatureLen) return false;
  for (const char* c = m.sha256; *c; ++c)
    if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'f'))) return false;
  if (!m.file[0]) return false;
  for (const char* c = m.file; *c; ++c)  // goes into a URL: plain file names only
    if (!((*c >= '0' && *c <= '9') || (*c >= 'a' && *c <= 'z') || (*c >= 'A' && *c <= 'Z') ||
          *c == '.' || *c == '-' || *c == '_')) return false;
  return true;
}

}  // namespace watch
