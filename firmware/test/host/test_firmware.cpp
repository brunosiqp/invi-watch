// Host tests for the firmware library. Build and run: python tools/run_firmware_tests.py
#include <stdio.h>
#include <string>
#include <vector>

#include "../../lib/watchproto/session.h"
#include "../../lib/watchproto/ws.h"
#include "../../lib/watchproto/ancs.h"
#include "../../lib/watchproto/app.h"
#include "../../lib/watchproto/frames.h"
#include "../../lib/watchproto/journal.h"
#include "../../lib/watchproto/mic.h"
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

  // update hooks
  std::vector<std::string> offers;           // "version size notes"
  std::vector<uint8_t> flashed;
  std::vector<uint8_t> signedMsg, signature;
  uint32_t progressDone = 0;
  bool begun = false, finished = false, aborted = false, rebooted = false;
  bool signatureOk = true, writeOk = true;
  void offerUpdate(const char* v, uint32_t size, const char* n, size_t nl) override {
    offers.push_back(std::string(v) + " " + std::to_string(size) + " " + std::string(n, nl));
  }
  void updateProgress(uint32_t done, uint32_t) override { progressDone = done; }
  bool otaBegin(uint32_t) override { begun = true; return true; }
  bool otaWrite(const uint8_t* d, size_t n) override {
    if (!writeOk) return false;
    flashed.insert(flashed.end(), d, d + n);
    return true;
  }
  bool verifySignature(const uint8_t* m, size_t ml, const uint8_t* s, size_t sl) override {
    signedMsg.assign(m, m + ml); signature.assign(s, s + sl);
    return signatureOk;
  }
  bool otaFinish() override { finished = true; return true; }
  void otaAbort() override { aborted = true; }
  void reboot() override { rebooted = true; }
  bool speaking = false, stopped = false;
  bool playing() override { return speaking; }
  void stopPlaying() override { stopped = true; speaking = false; }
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

static void feedAll(Session& s, const uint8_t* d, size_t n) {
  for (size_t i = 0; i < n; i += 7) s.onBytes(d + i, std::min((size_t)7, n - i));  // awkward splits
}

static std::vector<uint8_t> frame(uint8_t type, const uint8_t* p, size_t n) {
  std::vector<uint8_t> out(HEADER_SIZE + n);
  encode(type, p, (uint32_t)n, out.data(), out.size());
  return out;
}

static void testSha256() {
  uint8_t d[32]; char hex[65];
  Sha256 h; h.update((const uint8_t*)"abc", 3); h.final(d); toHex(d, 32, hex);
  CHECK(std::string(hex) == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
  Sha256 e; e.final(d); toHex(d, 32, hex);   // empty input
  CHECK(std::string(hex) == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
  std::vector<uint8_t> big(1000, 'a');       // crosses block boundaries, fed in odd pieces
  Sha256 f; for (size_t i = 0; i < big.size(); i += 37) f.update(&big[i], std::min((size_t)37, big.size() - i));
  f.final(d); toHex(d, 32, hex);
  Sha256 g; g.update(big.data(), big.size()); uint8_t d2[32]; g.final(d2);
  CHECK(memcmp(d, d2, 32) == 0);
}

static void testHelloWithVersion() {
  uint8_t out[64];
  size_t n = encodeHello("w1", "tok-123", out, sizeof out, "1.0.0");
  CHECK(same(out, n, GOLDEN_HELLO_V));
  n = encodeHello("w1", "tok-123", out, sizeof out);       // old callers still produce the old frame
  CHECK(same(out, n, GOLDEN_HELLO));
}

static void testUpdateHappyPath() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  feedAll(s, GOLDEN_UPDATE_OFFER, sizeof GOLDEN_UPDATE_OFFER);
  CHECK(s.updateOffered());
  CHECK(io.offers.size() == 1 && io.offers[0] == "1.2.0 3 Novo visual");
  CHECK(!io.begun);                                        // nothing happens until the person taps
  CHECK(s.acceptUpdate());
  CHECK(io.begun && s.state() == State::Updating);
  CHECK(same(io.sent.back().data(), io.sent.back().size(), GOLDEN_UPDATE_ACCEPT));
  auto c1 = frame(UPDATE_CHUNK, GOLDEN_IMAGE, 2), c2 = frame(UPDATE_CHUNK, GOLDEN_IMAGE + 2, 1);
  feedAll(s, c1.data(), c1.size()); feedAll(s, c2.data(), c2.size());
  CHECK(io.flashed.size() == 3 && io.progressDone == 3);
  const uint8_t sig[] = {0x30, 0x45, 0x02};
  auto end = frame(UPDATE_END, sig, sizeof sig);
  feedAll(s, end.data(), end.size());
  CHECK(io.signedMsg.size() == sizeof GOLDEN_SIGNED_MESSAGE &&
        memcmp(io.signedMsg.data(), GOLDEN_SIGNED_MESSAGE, io.signedMsg.size()) == 0);
  CHECK(io.signature == std::vector<uint8_t>(sig, sig + sizeof sig));
  CHECK(io.finished && io.rebooted && !io.aborted);
  CHECK(same(io.sent.back().data(), io.sent.back().size(), GOLDEN_UPDATE_RESULT_OK));
}

static void runUpdate(FakeIo& io, Session& s, const uint8_t* image, size_t n, bool withEnd = true) {
  feedAll(s, GOLDEN_UPDATE_OFFER, sizeof GOLDEN_UPDATE_OFFER);
  CHECK(s.acceptUpdate());
  auto c = frame(UPDATE_CHUNK, image, n);
  feedAll(s, c.data(), c.size());
  if (withEnd) { const uint8_t sig[] = {1, 2}; auto e = frame(UPDATE_END, sig, sizeof sig); feedAll(s, e.data(), e.size()); }
  (void)io;
}

static void testUpdateRefusesBadImages() {
  uint8_t storage[8200];
  {   // tampered bytes: same size, different hash
    FakeIo io; Session s(io, storage, sizeof storage);
    runUpdate(io, s, (const uint8_t*)"abd", 3);
    CHECK(io.aborted && !io.finished && !io.rebooted && s.state() == State::Showing);
    CHECK(io.sent.back()[HEADER_SIZE] == 0);               // UPDATE_RESULT: failed
  }
  {   // right image, signature rejected
    FakeIo io; io.signatureOk = false; Session s(io, storage, sizeof storage);
    runUpdate(io, s, GOLDEN_IMAGE, 3);
    CHECK(io.aborted && !io.finished && !io.rebooted);
  }
  {   // more bytes than announced
    FakeIo io; Session s(io, storage, sizeof storage);
    runUpdate(io, s, (const uint8_t*)"abcd", 4, false);
    CHECK(io.aborted && !io.rebooted);
  }
  {   // image ends early
    FakeIo io; Session s(io, storage, sizeof storage);
    runUpdate(io, s, GOLDEN_IMAGE, 2);
    CHECK(io.aborted && !io.rebooted);
  }
  {   // flash write fails
    FakeIo io; io.writeOk = false; Session s(io, storage, sizeof storage);
    runUpdate(io, s, GOLDEN_IMAGE, 3);
    CHECK(io.aborted && !io.rebooted);
  }
  {   // gateway goes silent mid-download
    FakeIo io; Session s(io, storage, sizeof storage);
    runUpdate(io, s, GOLDEN_IMAGE, 2, false);
    io.now += UPDATE_TIMEOUT_MS + 1; s.tick();
    CHECK(io.aborted && s.state() == State::Showing);
  }
}

static void testUpdateNeedsATapAndAnOffer() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  CHECK(!s.acceptUpdate());                                // no offer: nothing to accept
  auto c = frame(UPDATE_CHUNK, GOLDEN_IMAGE, 3);           // unsolicited bytes are ignored
  feedAll(s, c.data(), c.size());
  CHECK(io.flashed.empty() && !io.begun);
  feedAll(s, GOLDEN_UPDATE_OFFER, sizeof GOLDEN_UPDATE_OFFER);
  s.declineUpdate();
  CHECK(!s.updateOffered() && !s.acceptUpdate() && !io.begun);
  s.trigger();                                             // talking: an offer must not interrupt
  feedAll(s, GOLDEN_UPDATE_OFFER, sizeof GOLDEN_UPDATE_OFFER);
  CHECK(!s.updateOffered());
  const uint8_t bad[] = {UPDATE_OFFER, 0, 0, 0, 3, 'x', 0, 'y'};   // malformed: ignored
  FakeIo io2; Session t(io2, storage, sizeof storage);
  t.onBytes(bad, sizeof bad);
  CHECK(!t.updateOffered());
}

static void testConnection() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  s.onConnected();
  CHECK(same(io.sent.back().data(), io.sent.back().size(), GOLDEN_PING));  // asks "did you accept me?"
  CHECK(!s.online());
  feedAll(s, GOLDEN_PING, sizeof GOLDEN_PING);
  CHECK(s.online() && !s.denied());

  // The hotspot drops with half a frame in the buffer: the next connection must start clean.
  s.trigger();
  s.onBytes(GOLDEN_TEXT, 7);
  s.onDisconnected();
  CHECK(s.state() == State::Showing && io.texts.back() == "connection lost" && !s.online());
  CHECK(!s.thumbs(true));
  s.onConnected();
  feedAll(s, GOLDEN_PING, sizeof GOLDEN_PING);
  CHECK(s.online() && !s.linkDead());

  // Idle: one PING every PING_MS keeps the gateway from dropping us; silence means a dead link.
  s.dismiss();
  size_t before = io.sent.size();
  io.now += PING_MS; s.tick();
  CHECK(io.sent.size() == before + 1 && io.sent.back()[0] == PING);
  CHECK(!s.linkDead());
  io.now += DEAD_MS; s.tick();
  CHECK(s.linkDead());

  // Refused credential: reported as denied, so the firmware backs off instead of being locked out.
  const char* no = "access denied";
  auto err = frame(ERROR, (const uint8_t*)no, strlen(no));
  s.onConnected();
  feedAll(s, err.data(), err.size());
  CHECK(s.denied() && !s.online() && !s.linkDead());

  // A broken stream asks for a new connection.
  s.onConnected();
  const uint8_t garbage[] = {0x63, 0, 0, 0, 0};
  s.onBytes(garbage, sizeof garbage);
  CHECK(s.linkDead());
  s.onDisconnected(); s.onConnected();
  CHECK(!s.linkDead());
}

static void testLateAnswerIsDropped() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  s.onConnected();
  s.trigger(); s.trigger();
  io.now += WAIT_TIMEOUT_MS; s.tick();
  CHECK(io.texts.back() == "timeout" && s.linkDead());
  size_t shown = io.texts.size();
  feedAll(s, GOLDEN_TEXT, sizeof GOLDEN_TEXT);
  feedAll(s, GOLDEN_DONE, sizeof GOLDEN_DONE);
  CHECK(io.texts.size() == shown && !s.thumbs(true));
}

static void testThumbsOutliveTheVoice() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  s.trigger(); s.trigger();
  io.speaking = true;                      // 11 s of speech, longer than SHOW_MS
  feedAll(s, GOLDEN_DONE, sizeof GOLDEN_DONE);
  for (int i = 0; i < 110; ++i) { io.now += 100; s.tick(); }
  CHECK(s.state() == State::Showing && s.thumbs(true));
  io.speaking = false;
  io.now += SHOW_MS - 200; s.tick();
  CHECK(s.state() == State::Showing);      // the full time counts from the end of the voice
  io.now += 300; s.tick();
  CHECK(s.state() == State::Idle);

  s.trigger(); s.trigger();
  feedAll(s, GOLDEN_DONE, sizeof GOLDEN_DONE);
  io.speaking = true;
  s.trigger();                             // interrupting the answer with a new question
  CHECK(io.stopped && s.state() == State::Recording);
}

static void testUpdateDiesWithTheConnection() {
  FakeIo io;
  uint8_t storage[8200];
  Session s(io, storage, sizeof storage);
  s.onConnected();
  runUpdate(io, s, GOLDEN_IMAGE, 2, false);
  s.onDisconnected();
  CHECK(io.aborted && !io.finished && !io.rebooted && s.state() == State::Showing);
}

static void testVersions() {
  CHECK(isNewer("1.2.0", "1.1.9") && isNewer("0.10.0", "0.9.0") && isNewer("v2.0.0", "1.99.99"));
  CHECK(!isNewer("1.2.0", "1.2.0") && !isNewer("1.1.0", "1.2.0"));
  CHECK(!isNewer("1.2", "1.0.0") && !isNewer("1.2.0-beta", "1.0.0") && !isNewer("", "1.0.0") && !isNewer("1.2.0", "dev"));
}

static bool parses(const std::string& s, Manifest& m) { return parseManifest(s.data(), s.size(), m); }

static void testManifest() {
  Manifest m;
  std::string good((const char*)GOLDEN_MANIFEST, sizeof GOLDEN_MANIFEST);  // written like tools/release.py
  CHECK(parses(good, m));
  CHECK(std::string(m.version) == "1.2.0" && m.size == 3 && std::string(m.file) == "invi-watch-1.2.0.bin");
  CHECK(std::string(m.notes) == "Correção do \"microfone\" ⌚");     // \u escapes and quotes
  CHECK(m.signatureLen == 3 && m.signature[0] == 0x30 && m.signature[2] == 0x02);

  // The whole path the GitHub download takes, down to the bytes that get signed.
  FakeIo io; Updater u(io);
  CHECK(!u.begin(m.version, m.size, m.sha256) && !u.write(GOLDEN_IMAGE, 3) && !u.finish(m.signature, m.signatureLen));
  CHECK(io.finished && io.signedMsg.size() == sizeof GOLDEN_SIGNED_MESSAGE &&
        !memcmp(io.signedMsg.data(), GOLDEN_SIGNED_MESSAGE, io.signedMsg.size()));

  for (size_t cut = 0; cut < good.size() - 2; ++cut) CHECK(!parses(good.substr(0, cut), m));  // truncated anywhere
  auto with = [&](const char* from, const char* to) {
    std::string s = good; size_t at = s.find(from); CHECK(at != std::string::npos);
    return s.replace(at, strlen(from), to);
  };
  CHECK(!parses(with("invi-watch-1.2.0.bin", "../../evil.bin"), m));  // the name goes into a URL
  CHECK(!parses(with("\"1.2.0\"", "\"1.2\""), m));
  CHECK(!parses(with("\"size\": 3", "\"size\": 99999999999"), m));
  CHECK(!parses(with("\"size\": 3", "\"size\": -3"), m));
  CHECK(!parses(with("304502", "30450"), m));
  CHECK(parses(with("\"size\": 3", "\"size\": 3, \"minimum\": \"0.1.0\", \"beta\": false"), m));  // future keys
  CHECK(!parses("<html>Not Found</html>", m));
  std::string longNotes = with("Corre", std::string(400, 'x').c_str());
  CHECK(parses(longNotes, m) && strlen(m.notes) == NOTES_MAX - 1);
}

struct WsSink : WsDecoder::Sink {
  std::string data, pings; int pingCount = 0;
  void wsData(const uint8_t* d, size_t n) override { data.append((const char*)d, n); }
  void wsPing(const uint8_t* d, size_t n) override { pings.append((const char*)d, n); ++pingCount; }
};

static void testWebSocket() {
  // Our frames are byte-identical to watchgw.websocket.build_frame.
  std::vector<uint8_t> small(GOLDEN_IMAGE, GOLDEN_IMAGE + 3), big(300, 'a');
  uint8_t head[WS_HEADER_MAX]; uint32_t mask; const uint8_t key[4] = {1, 2, 3, 4}; memcpy(&mask, key, 4);
  size_t h = wsFrame(WS_BINARY, small.data(), small.size(), mask, head);
  std::vector<uint8_t> f(head, head + h); f.insert(f.end(), small.begin(), small.end());
  CHECK(same(f.data(), f.size(), GOLDEN_WS_CLIENT_SMALL));
  h = wsFrame(WS_BINARY, big.data(), big.size(), mask, head);
  f.assign(head, head + h); f.insert(f.end(), big.begin(), big.end());
  CHECK(same(f.data(), f.size(), GOLDEN_WS_CLIENT_BIG));

  // A ping in the middle, a 300 byte message and one over 64 KiB, in every kind of split.
  for (size_t step : {(size_t)1, (size_t)7, (size_t)1460, sizeof GOLDEN_WS_SERVER}) {
    WsDecoder d; WsSink sink; d.reset();
    std::vector<uint8_t> in(GOLDEN_WS_SERVER, GOLDEN_WS_SERVER + sizeof GOLDEN_WS_SERVER);
    for (size_t i = 0; i < in.size(); i += step) CHECK(d.feed(&in[i], std::min(step, in.size() - i), sink));
    CHECK(sink.data == "abc" + std::string(300, 'b') && sink.pings == "hi" && sink.pingCount == 1);
    std::vector<uint8_t> huge = {0x82, 127, 0, 0, 0, 0, 0, 1, 0x11, 0x70};
    huge.resize(10 + 70000, 'z');
    for (size_t i = 0; i < huge.size(); i += 1000) CHECK(d.feed(&huge[i], std::min((size_t)1000, huge.size() - i), sink));
    CHECK(sink.data.size() == 303 + 70000);
    uint8_t close[] = {0x88, 2, 3, 0xe8};
    CHECK(!d.feed(close, sizeof close, sink));
  }
  char req[512]; uint8_t nonce[16]; memcpy(nonce, "the sample nonce", 16);
  size_t n = wsRequest("relogio.example.com", "/watch", nonce, req, sizeof req);
  CHECK(n == strlen(req) && strstr(req, "Host: relogio.example.com\r\n") &&
        strstr(req, "Sec-WebSocket-Key: dGhlIHNhbXBsZSBub25jZQ==\r\n"));   // RFC 6455's example
  CHECK(wsRequest("h", "/watch", nonce, req, 40) == 0);
  CHECK(wsAccepted("HTTP/1.1 101 Switching Protocols\r\n") && !wsAccepted("HTTP/1.1 530 \r\n"));
}

// ---- Navigation. `ui` walks the clock the way the firmware loop does.
struct Ui {
  App app; Snapshot s; Power p; uint32_t now = 1000; View v;
  Ui() { s.configured = s.gateway = s.wifi = s.online = true; p.percent = 80; run(BOOT_MS + 100); }
  void run(uint32_t ms) { for (uint32_t end = now + ms; now < end; now += 20) v = app.update(now, s, p); }
  void tap(int x = 200, int y = 200) { app.tap(now, x, y, s); }
  void settle() { run(DOUBLE_TAP_MS + 40); }
  void openInvi() { tap(); run(100); tap(); run(40); }
  bool on(Screen x) const { return v.screen == x; }
};

static void testNavigation() {
  { Ui u; CHECK(u.on(Screen::Clock));
    u.openInvi(); CHECK(u.on(Screen::Calm) && u.app.take() == Cmd::None);
    u.tap(); u.settle(); CHECK(u.app.take() == Cmd::Talk && u.app.take() == Cmd::None);
    u.s.session = State::Recording; u.run(20); CHECK(u.on(Screen::Listening));
    u.tap(); CHECK(u.app.take() == Cmd::Talk);                     // finishes at once, no double tap wait
    u.s.session = State::Waiting; u.run(20); CHECK(u.on(Screen::Thinking));
    u.tap(); u.settle(); CHECK(u.app.take() == Cmd::None);         // nothing to do but wait
    u.s.speaking = true; u.run(20); CHECK(u.on(Screen::Speaking));
    u.s.session = State::Showing; u.s.canRate = true; u.run(60000); CHECK(u.on(Screen::Speaking));
    u.s.speaking = false; u.run(20); CHECK(u.on(Screen::Answer));
    u.tap(100, 460); CHECK(u.app.take() == Cmd::ThumbUp);
    u.tap(300, 460); CHECK(u.app.take() == Cmd::ThumbDown);
    u.tap(200, 200); CHECK(u.app.take() == Cmd::Dismiss);
    u.s.canRate = false; u.tap(100, 460); CHECK(u.app.take() == Cmd::Dismiss);  // an error has no thumbs
    u.s.session = State::Idle; u.run(20); CHECK(u.on(Screen::Calm));
    u.run(CALM_TO_CLOCK_MS + 40); CHECK(u.on(Screen::Clock));
    u.run(CLOCK_TO_SLEEP_MS + 40); CHECK(u.on(Screen::Sleep));
    u.tap(); u.settle(); CHECK(u.on(Screen::Clock));               // one tap wakes it
    u.app.hold(u.now); u.run(20); CHECK(u.on(Screen::Sleep));
    u.openInvi(); CHECK(u.on(Screen::Calm));                       // double tap goes straight to Invi
    u.app.powerKey(u.now); u.run(20); CHECK(u.on(Screen::Sleep));
    u.app.powerKey(u.now); u.run(20); CHECK(u.on(Screen::Clock));
    u.app.button(u.now, u.s); CHECK(u.app.take() == Cmd::Talk); }
  { Ui u; u.s.online = u.s.wifi = false;                           // away from the iPhone
    u.app.button(u.now, u.s); u.run(20); CHECK(u.on(Screen::Connecting) && u.app.take() == Cmd::Retry);
    u.run(CONNECTING_MS + 40); CHECK(u.on(Screen::Offline));
    u.tap(); u.settle(); CHECK(u.on(Screen::Connecting) && u.app.take() == Cmd::Retry);
    u.s.online = true; u.run(20); CHECK(u.on(Screen::Calm)); }
  { Ui u; u.s.online = false; u.s.denied = true;
    u.openInvi(); CHECK(u.on(Screen::Offline));
    u.run(STATUS_MS + 40); CHECK(u.on(Screen::Clock)); }
  { Ui u; u.s.configured = false; u.run(20); CHECK(u.on(Screen::Setup));
    u.tap(); u.settle(); CHECK(u.on(Screen::Setup) && u.app.take() == Cmd::None);
    u.app.button(u.now, u.s); u.run(20); CHECK(u.on(Screen::Setup) && u.app.take() == Cmd::None);
    u.run(120100); CHECK(u.on(Screen::Sleep));
    u.tap(); u.settle(); CHECK(u.on(Screen::Setup)); }
}

static void testNoticeScreen() {
  Ui u; u.run(CLOCK_TO_SLEEP_MS + 40); CHECK(u.on(Screen::Sleep));
  strcpy(u.s.notice, "servidor_xml"); u.s.noticeSeverity = 2; u.s.noticeSeq = 1; u.run(20);
  CHECK(u.on(Screen::Clock) && u.v.notice);                         // lights a sleeping screen
  u.tap(); u.settle(); CHECK(!u.v.notice && u.on(Screen::Clock) && u.app.take() == Cmd::None);
  u.s.noticeSeq = 2; u.run(20); CHECK(u.v.notice);
  u.run(14000); CHECK(!u.v.notice);                                 // and leaves by itself
  u.s.noticeSeq = 3; u.run(20); u.app.hold(u.now); u.run(20); CHECK(u.on(Screen::Sleep) && !u.v.notice);
  u.tap(); u.settle(); CHECK(u.on(Screen::Clock));                  // turned off over a notice: one tap lights it
  u.s.session = State::Recording; u.s.noticeSeq = 4; u.run(20);
  CHECK(u.on(Screen::Listening) && u.v.notice);                     // never interrupts a conversation
  u.tap(); CHECK(u.app.take() == Cmd::Talk);
}

static void testNoticesDoNotKeepItLit() {
  Ui u; u.s.picture = true; u.app.swipe(u.now); u.run(20); u.tap(); u.settle();
  for (int i = 0; i < 5; ++i) { u.run(20000); ++u.s.noticeSeq; u.run(20); CHECK(u.v.notice); }   // the iPhone keeps talking
  u.run(PICTURE_TO_SLEEP_MS - 5 * 20020 - 1000); CHECK(!u.on(Screen::Sleep));
  u.run(1000); CHECK(u.on(Screen::Sleep));                          // and it still ends 120 s after the touch
  ++u.s.noticeSeq; u.run(20); CHECK(u.on(Screen::Picture) && u.v.notice);
  u.run(9000); CHECK(u.on(Screen::Sleep));                          // lit by a notice: dark when it leaves
  ++u.s.noticeSeq; u.run(20); u.tap(); u.run(20000); CHECK(u.on(Screen::Picture) && !u.v.notice);  // touched: stays
}

static void testUpdateScreen() {
  Ui u; u.run(CLOCK_TO_SLEEP_MS + 40);
  u.s.offer = true; u.run(20); CHECK(u.on(Screen::UpdateOffer));    // asks even with the screen off
  u.tap(200, 200); u.settle(); CHECK(u.on(Screen::UpdateOffer) && u.app.take() == Cmd::None);  // only the buttons count
  u.app.button(u.now, u.s); CHECK(u.app.take() == Cmd::None);
  u.tap(300, 460); CHECK(u.app.take() == Cmd::Install);
  u.s.installing = true; u.run(20); CHECK(u.on(Screen::Updating));
  u.tap(); u.app.hold(u.now); u.app.powerKey(u.now); u.app.button(u.now, u.s); u.settle();
  CHECK(u.on(Screen::Updating) && u.app.take() == Cmd::None);       // nothing interrupts it
  u.s.installing = false; u.s.offer = false; u.run(20); CHECK(u.on(Screen::Clock));

  Ui w; w.s.offer = true; w.run(20); w.tap(100, 460); w.run(20);
  CHECK(w.app.take() == Cmd::Later && w.on(Screen::Clock));
  Ui x; x.s.offer = true; x.run(OFFER_MS + 60);
  CHECK(x.app.take() == Cmd::Later && !x.on(Screen::UpdateOffer));  // silence never installs
  Ui y; y.s.session = State::Waiting; y.s.offer = true; y.run(2000); CHECK(y.on(Screen::Thinking));
  y.s.session = State::Idle; y.run(40); CHECK(y.on(Screen::UpdateOffer));  // waits for the conversation
}

static void testBattery() {
  Ui u; u.p.charging = true; u.run(20); CHECK(u.on(Screen::Charging));
  u.run(CHARGING_MS + 40); CHECK(u.on(Screen::Clock));
  u.p.charging = false; u.run(20); u.p.percent = LOW_BATTERY; u.run(20); CHECK(u.on(Screen::LowBattery));
  u.run(STATUS_MS + 40); CHECK(u.on(Screen::Clock));
  u.p.percent = LOW_BATTERY + 1; u.run(40); u.p.percent = LOW_BATTERY; u.run(40);
  CHECK(u.on(Screen::Clock));                                        // a flickering gauge warns once
  Ui v; v.p.percent = -1; v.run(200); CHECK(v.on(Screen::Clock));
}

static void testMessages() {
  CHECK(std::string(inPortuguese("connection lost")) == "A conexão caiu. Estou reconectando.");
  const char* answer = "São 9 horas."; CHECK(inPortuguese(answer) == answer);
  FakeIo io; uint8_t storage[8200]; Session s(io, storage, sizeof storage);
  s.report("download failed"); CHECK(s.state() == State::Showing && !s.canRate());
  s.trigger(); s.trigger(); feedAll(s, GOLDEN_DONE, sizeof GOLDEN_DONE); CHECK(s.canRate());
}

static void testMicFilter() {
  // A quiet voice (300) on the real offset (600), in two reads, at 40 dB: the offset alone used to clip.
  for (float db : {0.f, 20.f, 40.f}) {
    MicFilter f;
    f.setGain(db);
    std::vector<int16_t> s(16000);
    for (size_t i = 0; i < s.size(); ++i) s[i] = (int16_t)(600 + 300 * sinf(2 * 3.14159265f * 500 * i / 16000));
    f.run(s.data(), 1600);
    f.run(s.data() + 1600, s.size() - 1600);
    f.run(s.data(), 0);
    double sum = 0;
    int top = 0, first = 0;
    for (size_t i = 0; i < s.size(); ++i) {
      sum += s[i];
      if (abs(s[i]) > top) top = abs(s[i]);
      if (i < 160 && abs(s[i]) > first) first = abs(s[i]);
    }
    float factor = powf(10, db / 20), expected = 300 * factor > 32767 ? 32767 : 300 * factor;
    CHECK(fabs(sum / s.size()) < 10 * factor);
    CHECK(top > expected * 0.9f && top <= expected * 1.1f + 1);
    CHECK(first <= expected * 1.2f + 1);  // no click at the start
  }
}

static void testPairingScreen() {
  Ui u; u.run(CLOCK_TO_SLEEP_MS + 40); CHECK(u.on(Screen::Sleep));
  u.s.pairing = true; u.run(20); CHECK(u.on(Screen::Pairing));          // wakes the screen to show the code
  u.run(CLOCK_TO_SLEEP_MS * 3); CHECK(u.on(Screen::Pairing));           // and stays while the person types it
  u.tap(); u.app.hold(u.now); u.app.powerKey(u.now); u.app.button(u.now, u.s); u.settle();
  CHECK(u.on(Screen::Pairing) && u.app.take() == Cmd::None);
  u.s.session = State::Recording; u.run(20); CHECK(u.on(Screen::Listening));
  u.s.session = State::Idle; u.s.pairing = false; u.run(20); CHECK(!u.on(Screen::Pairing));
  Ui n; n.s.configured = false; n.s.pairing = true; n.run(20); CHECK(n.on(Screen::Pairing));
  n.s.pairing = false; n.run(20); CHECK(n.on(Screen::Setup));
}

static void testWifiWithoutGateway() {
  Ui u; u.s.gateway = u.s.online = false; u.run(20); CHECK(u.on(Screen::Clock));   // still a watch
  u.openInvi(); CHECK(u.on(Screen::Offline) && u.app.take() == Cmd::None);          // says what is missing at once
  u.tap(); u.settle(); CHECK(u.on(Screen::Offline) && u.app.take() == Cmd::None);
}

static void testSlidesAndWrist() {
  Ui u; u.app.swipe(u.now); u.run(20); CHECK(u.on(Screen::Clock));       // without a picture there is nowhere to go
  u.openInvi(); u.app.swipe(u.now); u.run(20); CHECK(u.on(Screen::Clock));
  u.openInvi(); u.app.swipeAway(u.now); u.run(20); CHECK(u.on(Screen::Clock));
  u.run(CLOCK_TO_SLEEP_MS + 40); u.app.raise(u.now); u.run(20); CHECK(u.on(Screen::Clock));
  u.run(RAISE_MS + 40); CHECK(u.on(Screen::Sleep));                      // a raised wrist lights it only for a while
  u.app.raise(u.now); u.run(20); u.tap(); u.settle(); u.run(RAISE_MS); CHECK(u.on(Screen::Clock));  // touching it means staying
}

static void testRedWhenLow() {
  Ui u; u.run(20); CHECK(!u.v.low);
  u.p.percent = RED_BATTERY; u.run(20); CHECK(u.v.low && u.on(Screen::Clock));
  u.p.percent = RED_BATTERY + 2; u.run(20); CHECK(u.v.low);              // the reading wavers
  u.p.percent = -1; u.run(20); CHECK(u.v.low);                           // and sometimes fails
  u.p.percent = RED_BATTERY + 4; u.run(20); CHECK(!u.v.low);
  u.p.percent = RED_BATTERY + 1; u.run(20); CHECK(!u.v.low);
  u.p.percent = 5; u.run(20); CHECK(u.v.low);
  u.p.charging = true; u.run(20); CHECK(!u.v.low);
  Ui w; w.p.percent = 15; w.s.picture = true; w.run(CLOCK_TO_SLEEP_MS + 40); CHECK(w.on(Screen::Picture) && w.v.low);
  w.app.swipe(w.now); w.run(20); CHECK(w.on(Screen::Clock) && w.v.low);
}

static void testPictureScreen() {
  Ui u; u.s.picture = true; u.app.powerKey(u.now); u.run(20); u.app.powerKey(u.now); u.run(20);
  CHECK(u.on(Screen::Picture));                                          // the watch wakes on it
  u.app.swipe(u.now); u.run(20); CHECK(u.on(Screen::Clock));
  u.app.swipe(u.now); u.run(20); CHECK(u.on(Screen::Picture));
  u.app.swipe(u.now); u.tap(); u.settle(); CHECK(u.on(Screen::Clock));   // a tap does not leave the clock
  u.run(CLOCK_TO_SLEEP_MS); CHECK(u.on(Screen::Picture));                // idle: back to it
  u.run(PICTURE_TO_SLEEP_MS - CLOCK_TO_SLEEP_MS - 1000); CHECK(u.on(Screen::Picture));
  u.run(1000); CHECK(u.on(Screen::Sleep));                               // 120 s since the last touch, not since the change
  u.tap(); u.settle(); CHECK(u.on(Screen::Picture));
  u.run(PICTURE_TO_SLEEP_MS - 1000); u.tap(); u.settle(); u.run(PICTURE_TO_SLEEP_MS - 1000); CHECK(u.on(Screen::Picture));
  u.run(1040); CHECK(u.on(Screen::Sleep));
  u.app.raise(u.now); u.run(RAISE_MS - 1000); CHECK(u.on(Screen::Picture));
  u.run(1040); CHECK(u.on(Screen::Sleep));                               // the raised wrist is still a short look

  u.s.online = false; u.openInvi(); CHECK(u.on(Screen::Picture) && u.app.take() == Cmd::Retry);  // never "no connection"
  u.app.swipe(u.now); u.app.button(u.now, u.s); u.run(20); CHECK(u.on(Screen::Picture) && u.app.take() == Cmd::Retry);
  u.s.denied = true; u.openInvi(); u.run(CONNECTING_MS); CHECK(u.on(Screen::Picture)); u.app.take();
  u.s.denied = u.s.gateway = false; u.openInvi(); CHECK(u.on(Screen::Picture) && u.app.take() == Cmd::None);
  u.s.online = u.s.gateway = true; u.openInvi(); CHECK(u.on(Screen::Calm));
  u.run(CALM_TO_CLOCK_MS + 40); CHECK(u.on(Screen::Picture));
}

static void testAnimationAsked() {   // only by a person's touch, and at once
  Ui u; u.s.picture = true; u.run(20); u.app.swipe(u.now); u.run(20); CHECK(u.on(Screen::Picture) && u.v.plays == 0);
  u.tap(); u.run(20); CHECK(u.v.plays == 1); u.settle(); CHECK(u.v.plays == 1);
  ++u.s.noticeSeq; u.run(20); CHECK(u.v.notice); u.tap(); u.run(20); CHECK(!u.v.notice && u.v.plays == 2);   // closes the notice and plays
  u.app.swipe(u.now); u.tap(); u.settle(); CHECK(u.on(Screen::Clock) && u.v.plays == 2);
  u.app.hold(u.now); u.run(20); u.tap(); u.settle(); CHECK(u.on(Screen::Picture) && u.v.plays == 3);
  u.app.hold(u.now); u.run(20); u.app.powerKey(u.now); u.run(20); CHECK(u.v.plays == 4);
  u.app.hold(u.now); u.run(20); u.app.raise(u.now); u.run(20); CHECK(u.on(Screen::Picture) && u.v.plays == 4);
}

static void testAnimationFile() {
  std::vector<uint8_t> good(Animation::HEADER + 2 * Animation::ENTRY + Animation::COLORS + 10, 0);
  auto put = [](std::vector<uint8_t>& d, size_t at, uint32_t v, int n) { for (int i = 0; i < n; ++i) d[at + i] = (uint8_t)(v >> 8 * i); };
  memcpy(good.data(), "INVIANI1", 8);
  put(good, 8, 410, 2); put(good, 10, 502, 2); put(good, 12, 2, 2); put(good, 14, 40, 2);
  put(good, 16, (uint32_t)(good.size() - Animation::HEADER), 4); put(good, 20, 0x12345678, 4);
  size_t first = Animation::HEADER, second = first + Animation::ENTRY, data = 2 * Animation::ENTRY;
  put(good, first + 8, (uint32_t)data, 4); put(good, first + 12, Animation::COLORS, 4);     // nothing changed
  put(good, first + data + 2, 0xF800, 2);
  put(good, second, 100, 2); put(good, second + 2, 200, 2); put(good, second + 4, 310, 2); put(good, second + 6, 302, 2);
  put(good, second + 8, (uint32_t)data, 4); put(good, second + 12, Animation::COLORS + 10, 4);
  Animation a;
  CHECK(a.open(good.data(), good.size(), 410, 502) && a.frames == 2 && a.frameMs == 40 && a.crc == 0x12345678 && a.frame(1).color(1) == 0xF800);
  CHECK(a.frame(1).x == 100 && a.frame(1).h == 302 && a.frame(1).size == 10 && a.frame(1).data == good.data() + good.size() - 10);
  CHECK(!a.open(good.data(), good.size() - 1, 410, 502) && !a.body && !a.open(good.data(), 10, 410, 502) && !a.open(good.data(), good.size(), 502, 410));
  // field, value: bad magic, no frames, too many, no time, off the screen, odd, data past the end, and past 32 bits
  const uint32_t bad[][3] = {{0, 'X', 1}, {12, 0, 2}, {12, 3, 2}, {14, 0, 2}, {(uint32_t)second, 102, 2}, {(uint32_t)second + 6, 304, 2},
                             {(uint32_t)second + 2, 199, 2}, {(uint32_t)second + 12, Animation::COLORS + 11, 4}, {(uint32_t)second + 12, Animation::COLORS - 1, 4}, {(uint32_t)second + 8, 0xFFFFFFFF, 4}};
  for (auto& b : bad) { std::vector<uint8_t> d = good; put(d, b[0], b[1], (int)b[2]); CHECK(!a.open(d.data(), d.size(), 410, 502) && !a.body); }
}

static void testHealth() {
  Health h;
  h.count(10); h.tick(0); CHECK(h.record().steps == 10);       // counts before the clock is right
  h.tick(20000); CHECK(h.record().steps == 10 && h.record().day == 20000);
  h.count(110); h.count(110); CHECK(h.record().steps == 110);
  h.count(5); CHECK(h.record().steps == 115);                       // the chip restarted from zero
  h.tick(20001); CHECK(h.record().steps == 0 && h.record().before[0] == 115);
  h.count(25); h.tick(20000); CHECK(h.record().steps == 20 && h.record().day == 20001);  // a clock set back a little
  h.tick(20004); CHECK(h.record().before[2] == 20 && h.record().before[3] == 115 && h.record().before[0] == 0);
  h.count(30); h.tick(30000);
  for (uint32_t v : h.record().before) CHECK(v == 0);                    // a long time in a drawer
  h.tick(20010); CHECK(h.record().day == 20010);                    // the year was wrong and got fixed

  h.motion = Motion::Walking; h.count(1030);
  CHECK(h.record().steps == 1000 && fabs(h.meters() - 703.8f) < 1 && fabs(h.kcal() - 36) < 1);
  h.motion = Motion::Running; h.count(2030); CHECK(h.record().runSteps == 1000 && fabs(h.meters() - 1808.8f) < 1);

  Health k; k.restore(h.record()); CHECK(k.record().steps == h.record().steps);
  Record old = h.record(); old.version = 99; Health m; m.restore(old); CHECK(m.record().steps == 0);
  k.erase(); CHECK(k.record().steps == 0);
}

static void testIphoneNotifications() {
  AncsEvent e;
  const uint8_t added[] = {0, 2, 4, 1, 0x78, 0x56, 0x34, 0x12};
  CHECK(parseAncsEvent(added, 8, e) && e.worthIt && !e.call && e.uid == 0x12345678);
  CHECK(!parseAncsEvent(added, 7, e));
  uint8_t other[8]; memcpy(other, added, 8);
  other[1] = 1; parseAncsEvent(other, 8, e); CHECK(!e.worthIt && e.quiet);          // silenced
  other[1] = 5; parseAncsEvent(other, 8, e); CHECK(!e.worthIt && !e.quiet);
  other[1] = 4; parseAncsEvent(other, 8, e); CHECK(!e.worthIt && !e.quiet);          // already there when we connected
  other[1] = 0; other[0] = 2; parseAncsEvent(other, 8, e); CHECK(!e.worthIt);   // removed
  other[0] = 0; other[2] = 1; parseAncsEvent(other, 8, e); CHECK(e.worthIt && e.call);

  uint8_t request[ANCS_REQUEST];
  ancsRequest(0x12345678, request);
  const uint8_t expected[] = {0, 0x78, 0x56, 0x34, 0x12, 1, 64, 0, 3, 200, 0};
  CHECK(!memcmp(request, expected, sizeof expected));

  std::string title = "Ana \xF0\x9F\x98\x80", message = "J\xC3\xA1 chego\nem \xE2\x80\x9C" "5\xE2\x80\x9D min\xE2\x80\xA6";
  std::string r("\0\x78\x56\x34\x12\x01", 6);
  r += (char)title.size(); r += '\0'; r += title; r += '\x03'; r += (char)message.size(); r += '\0'; r += message;
  for (size_t piece = 1; piece <= r.size(); ++piece) {                    // however the radio cuts it
    AncsReply reply; reply.begin(0x12345678);
    AncsReply::Result got = AncsReply::More;
    for (size_t i = 0; i < r.size(); i += piece) {
      CHECK(got == AncsReply::More);
      got = reply.feed((const uint8_t*)r.data() + i, r.size() - i < piece ? r.size() - i : piece);
    }
    CHECK(got == AncsReply::Done);
    char text[256];
    reply.text(text, sizeof text);
    char ti[65], me[201]; reply.parts(ti, sizeof ti, me, sizeof me);
    CHECK(std::string(ti) == "Ana" && std::string(me).substr(0, 3) == "J\xC3\xA1");
    CHECK(std::string(text) == "Ana: J\xC3\xA1 chego em \"5\" min...");
    for (size_t cap = 1; cap < 40; ++cap) {                               // small screens never get half a letter
      char small[40]; memset(small, 'x', sizeof small);
      size_t n = reply.text(small, cap);
      CHECK(n < cap && small[n] == 0 && (n == 0 || (uint8_t)small[n - 1] != 0xC3));
    }
  }
  AncsReply bad; bad.begin(7);
  CHECK(bad.feed((const uint8_t*)r.data(), r.size()) == AncsReply::Bad);  // an answer to something else
  std::string longer = r; longer[6] = (char)0xFF; longer[7] = (char)0xFF;
  bad.begin(0x12345678); CHECK(bad.feed((const uint8_t*)longer.data(), longer.size()) == AncsReply::Bad);
  std::vector<uint8_t> flood(400, 0);
  bad.begin(0); CHECK(bad.feed(flood.data(), flood.size()) == AncsReply::Bad);
}

// Flash as it really is: a write only clears bits, and only a whole sector can be erased.
struct FakeFlash {
  std::vector<uint8_t> d = std::vector<uint8_t>(65536, 0xFF);
  size_t cut = 1000;      // bytes that still reach the flash when the power goes away
  int erased = 0;
  bool read(size_t at, void* to, size_t n) { memcpy(to, &d[at], n); return true; }
  bool write(size_t at, const void* from, size_t n) {
    for (size_t i = 0; i < n && i < cut; ++i) d[at + i] &= ((const uint8_t*)from)[i];
    return n <= cut;
  }
  bool erase(size_t at) { memset(&d[at], 0xFF, 4096); ++erased; return true; }
};

static void testJournal() {
  using J = Journal<FakeFlash>;
  FakeFlash flash;
  auto all = [&](uint32_t after) {
    std::vector<JournalEntry> v;
    J j(flash);
    j.begin();
    j.each(after, [&](const JournalEntry& e) { v.push_back(e); });
    return v;
  };
  JournalEntry e;
  CHECK(all(0).empty());
  { J j(flash); j.begin(); CHECK(j.last() == 0); for (int i = 1; i <= 3; ++i) { e.steps = (uint16_t)i; CHECK(j.append(e)); } CHECK(j.last() == 3); }
  CHECK(all(0).size() == 3 && all(0)[2].steps == 3 && all(2).size() == 1);

  // The battery dies in the middle of the 4th: it is lost alone, and the next start goes on after it.
  { J j(flash); j.begin(); flash.cut = 10; e.steps = 4; CHECK(!j.append(e)); flash.cut = 1000; }
  CHECK(all(0).size() == 3);
  { J j(flash); j.begin(); e.steps = 5; CHECK(j.append(e)); CHECK(j.last() == 4); }
  CHECK(all(0).size() == 4 && all(3)[0].steps == 5);

  // Round the ring twice, restarting now and then: always the latest ones, in order, without a gap.
  flash.erased = 0;
  for (int n = 0; n < 4200;) { J j(flash); j.begin(); for (int i = 0; i < 100; ++i, ++n) { e.steps = (uint16_t)n; CHECK(j.append(e)); } }
  auto v = all(0);
  CHECK(v.size() >= J::SLOTS - J::SECTOR && v.back().steps == 4199);
  for (size_t i = 1; i < v.size(); ++i) CHECK(v[i].seq == v[i - 1].seq + 1);
  CHECK(flash.erased <= 34);                       // one erase per 128 entries: the flash lasts for centuries

  flash.d[J::ENTRY * 20 + 5] ^= 1;                 // one flipped bit: that entry is refused, not believed
  CHECK(all(0).size() == v.size() - 1);
}

static void testPhoneHealth() {
  PhoneHealth p;
  auto is = [&](const char* text, int steps, int meters, int kcal, int workout) {
    return parsePhoneHealth("Invi Saude", text, p) && p.steps == steps && p.meters == meters && p.kcal == kcal && p.workout == workout;
  };
  CHECK(is("passos 6482 km 4,6 kcal 310 treino 35", 6482, 4600, 310, 35));
  CHECK(is("Passos: 6.482 / km 4.567 km / kcal 1.310,5 kcal / treino 35 min", 6482, 4567, 1311, 35));   // written another way
  CHECK(is("passos 812,333333", 812, -1, -1, -1) && is("passos 6482,731", 6483, -1, -1, -1) && is("passos 12,345", 12345, -1, -1, -1));
  CHECK(is("passos km kcal 200 treino", -1, -1, 200, -1));                 // Health had nothing to say about the others
  CHECK(is("passos 0 treino 0", 0, -1, -1, 0) && is("", -1, -1, -1, -1) && is("passos 99999999999999999999 km 999", -1, -1, -1, -1));
  CHECK(is("meus passos 10 kmh 3 xkcal 5", 10, -1, -1, -1));
  CHECK(parsePhoneHealth("INVI SA\xC3\x9A" "DE", "passos 5", p) && parsePhoneHealth("Invi Sa\xC3\xBA" "de", "passos 5", p) && p.steps == 5);
  for (const char* other : {"", "Invi", "Invi Sa", "Invi Sa\xC3", "Ana", "Invi Saudex", "Invi Saud"}) CHECK(!parsePhoneHealth(other, "passos 5", p));

  Health h;
  parsePhoneHealth("Invi Saude", "passos 6000 km 4 kcal 300 treino 35", p);
  h.hear(p, 1); CHECK(!h.fromPhone() && h.record().steps == 0);            // no date yet
  h.tick(20000); h.count(100); h.hear(p, 77);
  CHECK(h.record().steps == 6000 && h.fromPhone() && h.phone().at == 77 && fabs(h.meters() - 4000) < 1 && fabs(h.kcal() - 300) < 1);
  h.count(1100); CHECK(h.record().steps == 7000 && fabs(h.meters() - 4703.8f) < 1 && fabs(h.kcal() - 336) < 1);   // the watch goes on
  parsePhoneHealth("Invi Saude", "treino 50", p); h.hear(p, 78);
  CHECK(h.record().steps == 7000 && h.phone().workout == 50 && fabs(h.meters() - 7000 * .7038f) < 1);   // the rest is ours again
  Health k; k.restore(h.record()); k.restore(h.phone()); CHECK(k.fromPhone() && k.phone().workout == 50);
  h.tick(20001); CHECK(!h.fromPhone() && h.record().before[0] == 7000 && h.record().steps == 0 && h.meters() == 0);
}

int main() {
  testPairingScreen();
  testWifiWithoutGateway();
  testSlidesAndWrist();
  testRedWhenLow();
  testPictureScreen();
  testAnimationAsked();
  testAnimationFile();
  testHealth();
  testJournal();
  testPhoneHealth();
  testIphoneNotifications();
  testMicFilter();
  testNavigation();
  testNoticeScreen();
  testNoticesDoNotKeepItLit();
  testUpdateScreen();
  testBattery();
  testMessages();
  testConnection();
  testLateAnswerIsDropped();
  testThumbsOutliveTheVoice();
  testUpdateDiesWithTheConnection();
  testVersions();
  testManifest();
  testWebSocket();
  testSha256();
  testHelloWithVersion();
  testUpdateHappyPath();
  testUpdateRefusesBadImages();
  testUpdateNeedsATapAndAnOffer();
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
