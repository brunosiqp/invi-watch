// Conversation state machine of the watch, independent of the hardware.
// All hardware goes through the Io interface, so this exact code runs in host tests today and
// on the T-Watch Ultra once an Io implementation exists for it.
//
//   Idle --trigger--> Recording --trigger / max time--> Waiting --DONE--> Showing --timeout--> Idle
//                                                          \--ERROR / timeout--> Showing (message)
#pragma once
#include "protocol.h"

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
};

enum class State : uint8_t { Idle, Recording, Waiting, Showing };

constexpr size_t MIC_CHUNK = 3200;             // 100 ms of audio per AUDIO frame
constexpr uint32_t MAX_RECORD_MS = 15000;
constexpr uint32_t WAIT_TIMEOUT_MS = 60000;
constexpr uint32_t SHOW_MS = 8000;
constexpr size_t RUN_ID_MAX = 32;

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
      case ERROR:
        io_.showText((const char*)parser_.payload(), parser_.size());
        state_ = State::Showing;
        started_ = io_.nowMs();
        break;
      default: break;
    }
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
};

}  // namespace watch
