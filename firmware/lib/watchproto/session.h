// Conversation state machine of the watch, independent of the hardware.
// All hardware goes through the Io interface, so this exact code runs in host tests today and
// on the T-Watch Ultra once an Io implementation exists for it.
//
//   Idle --trigger--> Recording --trigger / max time--> Waiting --DONE--> Showing --timeout--> Idle
//                                                          \--ERROR / timeout--> Showing (message)
//   Idle --acceptUpdate--> Updating --UPDATE_END (size, sha256, signature ok)--> reboot
#pragma once
#include "protocol.h"
#include "sha256.h"

namespace watch {

struct Io {
  virtual ~Io() {}
  virtual bool send(const uint8_t* data, size_t len) = 0;       // to the gateway (TLS socket)
  virtual size_t readMic(uint8_t* pcm, size_t maxBytes) = 0;     // PCM s16le 16 kHz mono; 0 = none yet
  virtual void showText(const char* text, size_t len) = 0;       // not NUL terminated
  virtual void playPcm(const uint8_t* pcm, size_t len) = 0;      // answer audio chunk
  // Unprompted alert from the gateway. severity: 0 info, 1 warning, 2 critical. Show it (and
  // vibrate for 1 and 2) without disturbing a conversation in progress; text is not NUL terminated.
  virtual void showNotice(uint8_t severity, const char* text, size_t len) = 0;
  virtual uint32_t nowMs() = 0;

  // ---- Firmware updates. The defaults refuse, so an Io without OTA support never installs anything.
  // A new version is available: show it ("tap to install"); `notes` is not NUL terminated.
  virtual void offerUpdate(const char* version, uint32_t size, const char* notes, size_t notesLen) {
    (void)version; (void)size; (void)notes; (void)notesLen;
  }
  virtual void updateProgress(uint32_t done, uint32_t total) { (void)done; (void)total; }
  virtual bool otaBegin(uint32_t size) { (void)size; return false; }          // open the inactive OTA slot
  virtual bool otaWrite(const uint8_t* data, size_t len) { (void)data; (void)len; return false; }
  // ECDSA P-256 over `msg`, public key baked into the firmware (mbedtls on the ESP32).
  virtual bool verifySignature(const uint8_t* msg, size_t msgLen, const uint8_t* sig, size_t sigLen) {
    (void)msg; (void)msgLen; (void)sig; (void)sigLen; return false;
  }
  virtual bool otaFinish() { return false; }     // mark the new slot bootable (not yet "valid")
  virtual void otaAbort() {}
  virtual void reboot() {}
  virtual void confirmBoot() {}                  // new firmware proved healthy: cancel the rollback
};

enum class State : uint8_t { Idle, Recording, Waiting, Showing, Updating };

constexpr size_t MIC_CHUNK = 3200;             // 100 ms of audio per AUDIO frame
constexpr uint32_t MAX_RECORD_MS = 15000;
constexpr uint32_t WAIT_TIMEOUT_MS = 60000;
constexpr uint32_t SHOW_MS = 8000;
constexpr size_t RUN_ID_MAX = 32;
constexpr size_t VERSION_MAX = 16;
constexpr uint32_t UPDATE_TIMEOUT_MS = 120000;  // no chunk for this long: give up

class Session {
 public:
  Session(Io& io, uint8_t* parserStorage, size_t parserCap)
      : io_(io), parser_(parserStorage, parserCap) {}

  State state() const { return state_; }

  // User pressed the talk trigger (touch / button / wake word).
  void trigger() {
    if (state_ == State::Idle) {
      state_ = State::Recording;
      started_ = io_.nowMs();
    } else if (state_ == State::Recording) {
      finishRecording();
    }
  }

  // User rated the last answer. Only valid while it is on screen.
  bool thumbs(bool positive) {
    if (state_ != State::Showing || runId_[0] == 0) return false;
    uint8_t out[HEADER_SIZE + 1 + RUN_ID_MAX];
    size_t n = encodeFeedback(positive, runId_, out, sizeof out);
    return n && io_.send(out, n);
  }

  // A version is on offer (UPDATE_OFFER arrived and nothing else is going on).
  bool updateOffered() const { return offer_; }

  // The person tapped "install". Asks the gateway for the image; the rest happens in onBytes().
  bool acceptUpdate() {
    if (!offer_ || state_ != State::Idle) return false;
    uint8_t out[HEADER_SIZE + VERSION_MAX];
    size_t n = encodeUpdateAccept(offerVersion_, out, sizeof out);
    if (!n || !io_.otaBegin(offerSize_)) { offer_ = false; return false; }
    if (!io_.send(out, n)) { io_.otaAbort(); offer_ = false; return false; }
    sha_.reset(); received_ = 0; offer_ = false;
    state_ = State::Updating; started_ = io_.nowMs();
    io_.updateProgress(0, offerSize_);
    return true;
  }

  void declineUpdate() { offer_ = false; }

  // Call once the new firmware has connected to the gateway and works: cancels the rollback.
  void markHealthy() { io_.confirmBoot(); }

  // Call often from the main loop.
  void tick() {
    uint32_t now = io_.nowMs();
    switch (state_) {
      case State::Recording: {
        uint8_t chunk[HEADER_SIZE + MIC_CHUNK];
        size_t got = io_.readMic(chunk + HEADER_SIZE, MIC_CHUNK);
        if (got) {
          size_t n = encode(AUDIO, chunk + HEADER_SIZE, (uint32_t)got, chunk, sizeof chunk);
          if (!n || !io_.send(chunk, n)) fail("send failed");
        }
        if (state_ == State::Recording && now - started_ >= MAX_RECORD_MS) finishRecording();
        break;
      }
      case State::Waiting:
        if (now - started_ >= WAIT_TIMEOUT_MS) fail("timeout");
        break;
      case State::Showing:
        if (now - started_ >= SHOW_MS) state_ = State::Idle;
        break;
      case State::Updating:
        if (now - started_ >= UPDATE_TIMEOUT_MS) abortUpdate("update timeout");
        break;
      default: break;
    }
  }

  // Bytes arriving from the gateway.
  void onBytes(const uint8_t* data, size_t len) {
    while (len) {
      size_t used = 0;
      Parser::Result r = parser_.feed(data, len, used);
      data += used;
      len -= used;
      if (r == Parser::Error) { fail("protocol error"); return; }
      if (r == Parser::GotFrame) handle();
      if (r == Parser::NeedMore) break;
    }
  }

 private:
  void finishRecording() {
    uint8_t out[HEADER_SIZE];
    encode(AUDIO_END, nullptr, 0, out, sizeof out);
    if (!io_.send(out, sizeof out)) { fail("send failed"); return; }
    state_ = State::Waiting;
    started_ = io_.nowMs();
    runId_[0] = 0;
  }

  void handle() {
    switch (parser_.type()) {
      case TEXT:
        io_.showText((const char*)parser_.payload(), parser_.size());
        break;
      case AUDIO_REPLY:
        io_.playPcm(parser_.payload(), parser_.size());
        break;
      case DONE: {
        size_t n = parser_.size() < RUN_ID_MAX ? parser_.size() : RUN_ID_MAX - 1;
        memcpy(runId_, parser_.payload(), n);
        runId_[n] = 0;
        state_ = State::Showing;
        started_ = io_.nowMs();
        break;
      }
      case NOTICE:  // valid in any state; never changes the conversation state
        if (parser_.size() >= 2 && parser_.payload()[0] <= 2)
          io_.showNotice(parser_.payload()[0], (const char*)parser_.payload() + 1, parser_.size() - 1);
        break;
      case UPDATE_OFFER: offered(); break;
      case UPDATE_CHUNK: chunk(); break;
      case UPDATE_END: finishUpdate(); break;
      case ERROR:
        if (state_ == State::Updating) io_.otaAbort();
        io_.showText((const char*)parser_.payload(), parser_.size());
        state_ = State::Showing;
        started_ = io_.nowMs();
        break;
      default: break;
    }
  }

  // UPDATE_OFFER payload: "version" NUL "size" NUL "sha256 hex" NUL "notes". Copied: the parser's
  // buffer is reused by the next frame.
  void offered() {
    if (state_ != State::Idle) return;
    const char* p = (const char*)parser_.payload();
    size_t n = parser_.size(), a = 0, b = 0, c = 0;
    while (a < n && p[a]) ++a;
    b = a + 1; while (b < n && p[b]) ++b;
    c = b + 1; while (c < n && p[c]) ++c;
    if (c >= n || a == 0 || a >= VERSION_MAX || c - b - 1 != 64) return;  // malformed: ignore
    uint32_t size = 0;
    for (size_t i = a + 1; i < b; ++i) {
      if (p[i] < '0' || p[i] > '9') return;
      size = size * 10 + (uint32_t)(p[i] - '0');
    }
    if (size == 0) return;
    memcpy(offerVersion_, p, a); offerVersion_[a] = 0;
    memcpy(offerSha_, p + b + 1, 64); offerSha_[64] = 0;
    offerSize_ = size; offer_ = true;
    io_.offerUpdate(offerVersion_, size, p + c + 1, n - c - 1);
  }

  void chunk() {
    if (state_ != State::Updating) return;
    size_t len = parser_.size();
    if (received_ + len > offerSize_) { abortUpdate("image larger than announced"); return; }
    sha_.update(parser_.payload(), len);
    if (!io_.otaWrite(parser_.payload(), len)) { abortUpdate("flash write failed"); return; }
    received_ += (uint32_t)len;
    started_ = io_.nowMs();
    io_.updateProgress(received_, offerSize_);
  }

  // UPDATE_END payload: the signature. Order matters: size, hash, signature, and only then commit.
  void finishUpdate() {
    if (state_ != State::Updating) return;
    if (received_ != offerSize_) { abortUpdate("image incomplete"); return; }
    uint8_t digest[32]; char hex[65];
    sha_.final(digest); toHex(digest, 32, hex);
    if (memcmp(hex, offerSha_, 64) != 0) { abortUpdate("hash mismatch"); return; }
    char msg[VERSION_MAX + 96]; size_t m = 0;
    const char* prefix = "invi-watch-fw\n";
    memcpy(msg, prefix, 14); m = 14;
    size_t v = strlen(offerVersion_); memcpy(msg + m, offerVersion_, v); m += v; msg[m++] = '\n';
    char num[12]; size_t d = 0; uint32_t x = offerSize_;
    do { num[d++] = (char)('0' + x % 10); x /= 10; } while (x);
    while (d) msg[m++] = num[--d];
    msg[m++] = '\n'; memcpy(msg + m, hex, 64); m += 64;
    if (!io_.verifySignature((const uint8_t*)msg, m, parser_.payload(), parser_.size())) {
      abortUpdate("bad signature"); return;
    }
    if (!io_.otaFinish()) { abortUpdate("could not activate image"); return; }
    uint8_t out[HEADER_SIZE + 1 + VERSION_MAX];
    size_t n = encodeUpdateResult(true, offerVersion_, out, sizeof out);
    if (n) io_.send(out, n);
    state_ = State::Idle;
    io_.reboot();
  }

  void abortUpdate(const char* reason) {
    io_.otaAbort();
    uint8_t out[HEADER_SIZE + 64];
    size_t n = encodeUpdateResult(false, reason, out, sizeof out);
    if (n) io_.send(out, n);
    fail(reason);
  }

  void fail(const char* message) {
    io_.showText(message, strlen(message));
    state_ = State::Showing;
    started_ = io_.nowMs();
  }

  Io& io_;
  Parser parser_;
  State state_ = State::Idle;
  uint32_t started_ = 0;
  char runId_[RUN_ID_MAX] = {0};
  // pending / running update
  bool offer_ = false;
  char offerVersion_[VERSION_MAX] = {0};
  char offerSha_[65] = {0};
  uint32_t offerSize_ = 0, received_ = 0;
  Sha256 sha_;
};

}  // namespace watch
