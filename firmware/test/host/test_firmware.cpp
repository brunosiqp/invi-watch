// Host tests for the firmware library. Build and run: python tools/run_firmware_tests.py
#include <stdio.h>
#include <string>
#include <vector>

#include "../../lib/watchproto/session.h"
#include "golden.h"

using namespace watch;

static int failures = 0;
#define CHECK(cond) do { if (!(cond)) { printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #cond); ++failures; } } while (0)

template <size_t N>
static bool same(const uint8_t* a, size_t n, const uint8_t (&golden)[N]) {
  return n == N && memcmp(a, golden, N) == 0;
}

struct FakeIo : Io {
  uint32_t now = 0;
  std::vector<std::vector<uint8_t>> sent;
  std::vector<std::string> texts;
  size_t played = 0;
  std::vector<std::pair<int, std::string>> notices;
  size_t micBytes = 0;
  bool sendOk = true;
  void showNotice(uint8_t sev, const char* t, size_t n) override { notices.emplace_back(sev, std::string(t, n)); }
  bool send(const uint8_t* d, size_t n) override {
    if (!sendOk) return false;
    sent.emplace_back(d, d + n);
    return true;
  }
  size_t readMic(uint8_t* pcm, size_t max) override {
    memset(pcm, 0x11, max);
    micBytes += max;
    return max;
  }
  void showText(const char* t, size_t n) override { texts.emplace_back(t, n); }
  void playPcm(const uint8_t*, size_t n) override { played += n; }
  uint32_t nowMs() override { return now; }
};

static void testGoldenEncoding() {
  uint8_t out[64];
  size_t n = encodeHello("w1", "tok-123", out, sizeof out);
  CHECK(same(out, n, GOLDEN_HELLO));
  n = encode(AUDIO_END, nullptr, 0, out, sizeof out);
  CHECK(same(out, n, GOLDEN_AUDIO_END));
  n = encodeFeedback(true, "abc123", out, sizeof out);
  CHECK(same(out, n, GOLDEN_FEEDBACK_UP));
  n = encodeFeedback(false, "abc123", out, sizeof out);
  CHECK(same(out, n, GOLDEN_FEEDBACK_DOWN));
  CHECK(encode(AUDIO, out, 100, out, 10) == 0);  // does not fit
}

static void testParserHandlesAnySplit() {
  // Feed a TEXT frame and a DONE frame one byte at a time, then all at once.
  std::vector<uint8_t> stream(GOLDEN_TEXT, GOLDEN_TEXT + sizeof GOLDEN_TEXT);
  stream.insert(stream.end(), GOLDEN_DONE, GOLDEN_DONE + sizeof GOLDEN_DONE);
  for (size_t step : {(size_t)1, (size_t)3, stream.size()}) {
    uint8_t storage[64];
    Parser p(storage, sizeof storage);
    int frames = 0;
    std::string text, run;
    for (size_t i = 0; i < stream.size(); i += step) {
      size_t chunk = std::min(step, stream.size() - i), off = 0;
      while (off < chunk) {
        size_t used = 0;
        Parser::Result r = p.feed(&stream[i] + off, chunk - off, used);
        off += used;
        if (r == Parser::GotFrame) {
          ++frames;
          std::string body((const char*)p.payload(), p.size());
          if (p.type() == TEXT) text = body;
          if (p.type() == DONE) run = body;
        }
        CHECK(r != Parser::Error);
      }
    }
    CHECK(frames == 2);
    CHECK(text == "Ol\xc3\xa1, mundo");
    CHECK(run == "run42");
  }
}

static void testParserRejectsBadStreams() {
  uint8_t storage[16];
  Parser p(storage, sizeof storage);
  size_t used;
  const uint8_t unknown[] = {0x63, 0, 0, 0, 0};
  CHECK(p.feed(unknown, sizeof unknown, used) == Parser::Error);
  Parser q(storage, sizeof storage);
  const uint8_t huge[] = {AUDIO_REPLY, 0, 0, 1, 0};  // 256 bytes > 16 byte buffer
  CHECK(q.feed(huge, sizeof huge, used) == Parser::Error);
}

static void testConversation() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  CHECK(s.state() == State::Idle);
  CHECK(!s.thumbs(true));                 // nothing to rate yet

  s.trigger();                            // start recording
  CHECK(s.state() == State::Recording);
  for (int i = 0; i < 3; ++i) { io.now += 100; s.tick(); }
  CHECK(io.sent.size() == 3);             // three AUDIO frames
  CHECK(io.sent[0][0] == AUDIO);
  s.trigger();                            // stop: AUDIO_END, now waiting
  CHECK(s.state() == State::Waiting);
  CHECK(same(io.sent.back().data(), io.sent.back().size(), GOLDEN_AUDIO_END));

  // Server reply arrives in awkward pieces: TEXT, then DONE.
  std::vector<uint8_t> reply(GOLDEN_TEXT, GOLDEN_TEXT + sizeof GOLDEN_TEXT);
  reply.insert(reply.end(), GOLDEN_DONE, GOLDEN_DONE + sizeof GOLDEN_DONE);
  for (size_t i = 0; i < reply.size(); i += 4)
    s.onBytes(&reply[i], std::min((size_t)4, reply.size() - i));
  CHECK(io.texts.size() == 1 && io.texts[0] == "Ol\xc3\xa1, mundo");
  CHECK(s.state() == State::Showing);

  CHECK(s.thumbs(false));                 // goes out with the run id from DONE
  const std::vector<uint8_t>& fb = io.sent.back();
  CHECK(fb[0] == FEEDBACK && fb[5] == 0 && std::string(fb.begin() + 6, fb.end()) == "run42");

  io.now += SHOW_MS;
  s.tick();
  CHECK(s.state() == State::Idle);
}

static void testLimitsAndFailures() {
  FakeIo io;
  uint8_t storage[64];
  Session s(io, storage, sizeof storage);
  s.trigger();
  io.now = MAX_RECORD_MS;                 // recording stops by itself
  s.tick();
  CHECK(s.state() == State::Waiting);
  io.now += WAIT_TIMEOUT_MS;              // gateway never answers
  s.tick();
  CHECK(s.state() == State::Showing && io.texts.back() == "timeout");

  FakeIo bad;
  bad.sendOk = false;
  Session t(bad, storage, sizeof storage);
  t.trigger();
  t.tick();                               // sending audio fails
  CHECK(t.state() == State::Showing && bad.texts.back() == "send failed");

  FakeIo io2;
  Session u(io2, storage, sizeof storage);
  const uint8_t garbage[] = {0x63, 0, 0, 0, 0};
  u.onBytes(garbage, sizeof garbage);
  CHECK(u.state() == State::Showing && io2.texts.back() == "protocol error");
}

static void testNotices() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  s.trigger();                            // recording...
  std::vector<uint8_t> n(GOLDEN_NOTICE, GOLDEN_NOTICE + sizeof GOLDEN_NOTICE);
  for (size_t i = 0; i < n.size(); i += 3) s.onBytes(&n[i], std::min((size_t)3, n.size() - i));
  CHECK(io.notices.size() == 1);
  CHECK(io.notices[0].first == 2 && io.notices[0].second == "Disco cheio");
  CHECK(s.state() == State::Recording);   // an alert never ends or changes the conversation
  const uint8_t bad[] = {NOTICE, 0, 0, 0, 2, 9, 'x'};  // severity 9 is invalid: ignored
  s.onBytes(bad, sizeof bad);
  CHECK(io.notices.size() == 1);
}

int main() {
  testGoldenEncoding();
  testParserHandlesAnySplit();
  testParserRejectsBadStreams();
  testConversation();
  testLimitsAndFailures();
  testNotices();
  if (failures) { printf("%d check(s) FAILED\n", failures); return 1; }
  printf("all firmware host tests passed\n");
  return 0;
}
