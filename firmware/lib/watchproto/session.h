// Conversation state machine of the watch, independent of the hardware.
// All hardware goes through the Io interface, so this exact code runs in host tests and on the
// T-Watch Ultra (firmware/src/).
//
//   Idle --trigger--> Recording --trigger / max time--> Waiting --DONE--> Showing --timeout--> Idle
//                                                          \--ERROR / timeout--> Showing (message)
//   Idle --acceptUpdate--> Updating --UPDATE_END (size, sha256, signature ok)--> reboot
//
// The connection may drop at any moment (the phone's hotspot does): the owner of the socket calls
// onConnected() / onDisconnected() and the conversation always lands in a sane state.
#pragma once
#include "protocol.h"
#include "update.h"

namespace watch {

struct Io : Flash {
  virtual bool send(const uint8_t* data, size_t len) = 0;       // to the gateway
  virtual size_t readMic(uint8_t* pcm, size_t maxBytes) = 0;     // PCM s16le 16 kHz mono; 0 = none yet
  virtual void showText(const char* text, size_t len) = 0;       // not NUL terminated
  virtual void playPcm(const uint8_t* pcm, size_t len) = 0;      // queue an answer audio chunk
  virtual bool playing() { return false; }                       // the queued answer is still being spoken
  virtual void stopPlaying() {}                                  // drop what is left of it
  // Unprompted alert from the gateway. severity: 0 info, 1 warning, 2 critical. Show it (and
  // vibrate for 1 and 2) without disturbing a conversation in progress; text is not NUL terminated.
  virtual void showNotice(uint8_t severity, const char* text, size_t len) = 0;
  virtual uint32_t nowMs() = 0;

  // A new version is available: show it ("tap to install"); `notes` is not NUL terminated.
  virtual void offerUpdate(const char* version, uint32_t size, const char* notes, size_t notesLen) {
    (void)version; (void)size; (void)notes; (void)notesLen;
  }
  virtual void updateProgress(uint32_t done, uint32_t total) { (void)done; (void)total; }
  virtual void reboot() {}
};

enum class State : uint8_t { Idle, Recording, Waiting, Showing, Updating };

constexpr size_t MIC_CHUNK = 3200;             // 100 ms of audio per AUDIO frame
constexpr uint32_t MAX_RECORD_MS = 15000;
constexpr uint32_t WAIT_TIMEOUT_MS = 90000;   // a model running on a notebook can take 40 s or more
constexpr uint32_t SHOW_MS = 8000;             // counted from the end of the spoken answer
constexpr size_t RUN_ID_MAX = 32;
constexpr uint32_t UPDATE_TIMEOUT_MS = 120000;  // no chunk for this long: give up
constexpr uint32_t PING_MS = 45000;            // the gateway drops a watch that is silent for 120 s
constexpr uint32_t DEAD_MS = 100000;           // nothing received for this long: the link is gone

class Session {
 public:
  Session(Io& io, uint8_t* parserStorage, size_t parserCap)
      : io_(io), parser_(parserStorage, parserCap), updater_(io) {}
  void useStorage(uint8_t* storage, size_t capacity) { parser_.use(storage, capacity); }  // before connecting

  State state() const { return state_; }

  // ---- The connection. `onConnected` right after HELLO was sent on a new one.
  void onConnected() {
    parser_.reset();
    connected_ = true; online_ = false; denied_ = false; dead_ = false; offer_ = false;
    lastRx_ = lastPing_ = io_.nowMs();
    ping();  // its echo is how we learn that HELLO was accepted
  }

  void onDisconnected() {
    if (!connected_) return;
    connected_ = online_ = false; offer_ = false;
    parser_.reset();
    if (state_ == State::Updating) { updater_.abort(); fail("connection lost"); }
    else if (state_ == State::Recording || state_ == State::Waiting) fail("connection lost");
  }

  bool online() const { return online_; }    // the gateway accepted this watch
  bool denied() const { return denied_; }    // it refused the credential: do not hammer it
  bool linkDead() const { return connected_ && dead_; }  // drop the socket and connect again

  // User pressed the talk trigger (touch / button). While an answer is on screen it asks the next one.
  void trigger() {
    if (state_ == State::Recording) { finishRecording(); return; }
    if (state_ != State::Idle && state_ != State::Showing) return;
    io_.stopPlaying();
    state_ = State::Recording;
    started_ = io_.nowMs();
  }

  // Leave the answer on screen without waiting for its time to run out.
  void dismiss() {
    if (state_ != State::Showing) return;
    io_.stopPlaying();
    state_ = State::Idle;
  }

  // A real answer is on screen (not an error message), so it can be rated.
  bool canRate() const { return state_ == State::Showing && runId_[0]; }

  // Shows a message that did not come from the conversation (a GitHub download that failed).
  void report(const char* message) {
    if (state_ == State::Idle || state_ == State::Showing) fail(message);
  }

  // User rated the last answer. Only valid while it is on screen.
  bool thumbs(bool positive) {
    if (!canRate()) return false;
    uint8_t out[HEADER_SIZE + 1 + RUN_ID_MAX];
    size_t n = encodeFeedback(positive, runId_, out, sizeof out);
    return n && io_.send(out, n);
  }

  // A version is on offer (UPDATE_OFFER arrived and nothing else is going on).
  bool updateOffered() const { return offer_; }

  // The person tapped "install". Asks the gateway for the image; the rest happens in onBytes().
  bool acceptUpdate() {
    if (!offer_ || state_ != State::Idle) return false;
    offer_ = false;
    uint8_t out[HEADER_SIZE + VERSION_MAX];
    size_t n = encodeUpdateAccept(offerVersion_, out, sizeof out);
    if (!n || updater_.begin(offerVersion_, offerSize_, offerSha_)) return false;
    if (!io_.send(out, n)) { updater_.abort(); return false; }
    state_ = State::Updating; started_ = io_.nowMs();
    io_.updateProgress(0, offerSize_);
    return true;
  }

  void declineUpdate() { offer_ = false; }

  // Call often from the main loop.
  void tick() {
    uint32_t now = io_.nowMs();
    switch (state_) {
      case State::Recording: {
        size_t got = io_.readMic(chunk_ + HEADER_SIZE, MIC_CHUNK);
        if (got) {
          encodeHeader(AUDIO, (uint32_t)got, chunk_);
          if (!io_.send(chunk_, HEADER_SIZE + got)) fail("send failed");
        }
        if (state_ == State::Recording && now - started_ >= MAX_RECORD_MS) finishRecording();
        break;
      }
      case State::Waiting:
        if (now - started_ >= WAIT_TIMEOUT_MS) {
          fail("timeout");
          lastRx_ = now - DEAD_MS;  // reconnect, so a late answer never lands on the next question
        }
        break;
      case State::Showing:
        if (io_.playing()) started_ = now;  // the thumbs stay available until the voice ends
        else if (now - started_ >= SHOW_MS) state_ = State::Idle;
        break;
      case State::Updating:
        if (now - started_ >= UPDATE_TIMEOUT_MS) abortUpdate("update timeout");
        break;
      default: break;
    }
    if (connected_) {
      dead_ = now - lastRx_ >= DEAD_MS && state_ != State::Waiting;
      if (state_ != State::Recording && now - lastPing_ >= PING_MS) ping();
    }
  }

  // Bytes arriving from the gateway.
  void onBytes(const uint8_t* data, size_t len) {
    if (len) lastRx_ = io_.nowMs();
    while (len) {
      size_t used = 0;
      Parser::Result r = parser_.feed(data, len, used);
      data += used;
      len -= used;
      if (r == Parser::Error) {  // cannot resynchronize: the owner must reconnect
        updater_.abort();
        fail("protocol error");
        lastRx_ = io_.nowMs() - DEAD_MS;
        dead_ = true;
        return;
      }
      if (r == Parser::GotFrame) handle();
      if (r == Parser::NeedMore) break;
    }
  }

 private:
  void ping() {
    uint8_t out[HEADER_SIZE];
    encode(PING, nullptr, 0, out, sizeof out);
    lastPing_ = io_.nowMs();
    io_.send(out, sizeof out);
  }

  void finishRecording() {
    uint8_t out[HEADER_SIZE];
    encode(AUDIO_END, nullptr, 0, out, sizeof out);
    if (!io_.send(out, sizeof out)) { fail("send failed"); return; }
    state_ = State::Waiting;
    started_ = io_.nowMs();
    runId_[0] = 0;
  }

  void handle() {
    if (parser_.type() != ERROR) online_ = true;
    switch (parser_.type()) {
      case TEXT:
        if (state_ == State::Waiting) io_.showText((const char*)parser_.payload(), parser_.size());
        break;
      case AUDIO_REPLY:
        if (state_ == State::Waiting) io_.playPcm(parser_.payload(), parser_.size());
        break;
      case DONE: {
        if (state_ != State::Waiting) break;  // a late answer to a question we gave up on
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
        if (!online_) denied_ = true;
        updater_.abort();
        runId_[0] = 0;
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
    const char* error = updater_.write(parser_.payload(), parser_.size());
    if (error) { abortUpdate(error); return; }
    started_ = io_.nowMs();
    io_.updateProgress(updater_.received(), updater_.size());
  }

  void finishUpdate() {
    if (state_ != State::Updating) return;
    const char* error = updater_.finish(parser_.payload(), parser_.size());
    if (error) { abortUpdate(error); return; }
    uint8_t out[HEADER_SIZE + 1 + VERSION_MAX];
    size_t n = encodeUpdateResult(true, offerVersion_, out, sizeof out);
    if (n) io_.send(out, n);
    state_ = State::Idle;
    io_.reboot();
  }

  void abortUpdate(const char* reason) {
    updater_.abort();
    uint8_t out[HEADER_SIZE + 64];
    size_t n = encodeUpdateResult(false, reason, out, sizeof out);
    if (n) io_.send(out, n);
    fail(reason);
  }

  void fail(const char* message) {
    runId_[0] = 0;  // nothing here can be rated
    io_.showText(message, strlen(message));
    state_ = State::Showing;
    started_ = io_.nowMs();
  }

  Io& io_;
  Parser parser_;
  Updater updater_;
  State state_ = State::Idle;
  uint32_t started_ = 0;
  char runId_[RUN_ID_MAX] = {0};
  uint8_t chunk_[HEADER_SIZE + MIC_CHUNK];
  // connection
  bool connected_ = false, online_ = false, denied_ = false, dead_ = false;
  uint32_t lastRx_ = 0, lastPing_ = 0;
  // update offered by the gateway
  bool offer_ = false;
  char offerVersion_[VERSION_MAX] = {0};
  char offerSha_[65] = {0};
  uint32_t offerSize_ = 0;
};

}  // namespace watch
