// The firmware's own protocol, WebSocket, conversation, update and signature code, running on a PC
// against the real Python gateway. Built and driven by tools/run_e2e_tests.py.
//
//   watch_client HOST PORT ws|tcp TOKEN VERSION PUBLIC_KEY_HEX
//
// One visit of the watch: connect, ask, rate the answer, take a notice, install the update on offer.
// Prints one line per event; the driver compares them.
#ifdef _WIN32
#define NOGDI  // its ERROR macro collides with the protocol's
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET Socket;
#else
typedef int Socket;
#include <arpa/inet.h>
#include <signal.h>
#include <sys/select.h>
#include <sys/socket.h>
#include <unistd.h>
#endif
#include <stdio.h>
#include <stdlib.h>

#include <chrono>
#include <string>
#include <vector>

#include "../../lib/watchproto/session.h"
#include "../../lib/watchproto/ws.h"
#include "../../src/release_verify.h"

using namespace watch;

static uint32_t now() {
  using namespace std::chrono;
  return (uint32_t)duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count();
}

struct Client : Io, WsDecoder::Sink {
  Socket fd = 0;
  bool ws = false, spoke = false, rebooted = false, offered = false;
  uint8_t key[65];
  Session* session = nullptr;
  std::string text, offer;
  std::vector<uint8_t> image;
  size_t voice = 0;

  bool raw(const uint8_t* d, size_t n) {
    while (n) {
      int k = (int)::send(fd, (const char*)d, (int)n, 0);
      if (k <= 0) return false;
      d += k; n -= (size_t)k;
    }
    return true;
  }
  bool frame(uint8_t op, const uint8_t* d, size_t n) {
    std::vector<uint8_t> body(d, d + n);
    uint8_t head[WS_HEADER_MAX];
    size_t h = wsFrame(op, body.data(), n, (uint32_t)rand() * 2654435761u, head);
    return raw(head, h) && raw(body.data(), n);
  }
  bool send(const uint8_t* d, size_t n) override { return ws ? frame(WS_BINARY, d, n) : raw(d, n); }
  void wsData(const uint8_t* d, size_t n) override { session->onBytes(d, n); }
  void wsPing(const uint8_t* d, size_t n) override { frame(WS_PONG, d, n); }

  size_t readMic(uint8_t* pcm, size_t) override {  // the gateway's test engine reads text as "audio"
    if (spoke) return 0;
    spoke = true;
    memcpy(pcm, "que horas sao", 13);
    return 13;
  }
  void showText(const char* t, size_t n) override { text.assign(t, n); }
  void playPcm(const uint8_t*, size_t n) override { voice += n; }
  void showNotice(uint8_t s, const char* t, size_t n) override { printf("notice %u %s\n", s, std::string(t, n).c_str()); }
  uint32_t nowMs() override { return now(); }
  void offerUpdate(const char* v, uint32_t, const char* notes, size_t n) override {
    offered = true;
    offer = std::string(v) + " " + std::string(notes, n);
  }
  bool otaBegin(uint32_t) override { image.clear(); return true; }
  bool otaWrite(const uint8_t* d, size_t n) override { image.insert(image.end(), d, d + n); return true; }
  bool verifySignature(const uint8_t* m, size_t n, const uint8_t* s, size_t k) override { return verifyRelease(key, m, n, s, k); }
  bool otaFinish() override { return true; }
  void otaAbort() override { image.clear(); }
  void reboot() override { rebooted = true; }
};

int main(int argc, char** argv) {
#ifndef _WIN32
  signal(SIGPIPE, SIG_IGN);  // a gateway that hangs up is an error to report, not the end of the program
#endif
  if (argc != 7 || strlen(argv[6]) != 130) return 2;
#ifdef _WIN32
  WSADATA data;
  WSAStartup(MAKEWORD(2, 2), &data);
#endif
  setvbuf(stdout, nullptr, _IONBF, 0);
  Client io;
  io.ws = !strcmp(argv[3], "ws");
  for (int i = 0; i < 65; ++i) { unsigned b; sscanf(argv[6] + i * 2, "%2x", &b); io.key[i] = (uint8_t)b; }
  static uint8_t storage[8200];
  Session session(io, storage, sizeof storage);
  io.session = &session;

  io.fd = socket(AF_INET, SOCK_STREAM, 0);
  sockaddr_in to = {};
  to.sin_family = AF_INET;
  to.sin_port = htons((uint16_t)atoi(argv[2]));
  to.sin_addr.s_addr = inet_addr(argv[1]);
  if (connect(io.fd, (sockaddr*)&to, sizeof to)) { printf("cannot connect\n"); return 1; }
  if (io.ws) {
    char req[512];
    uint8_t nonce[16] = {7};
    size_t n = wsRequest(argv[1], "/watch", nonce, req, sizeof req), have = 0;
    io.raw((const uint8_t*)req, n);
    char answer[1024];
    while (have < sizeof answer - 1 && recv(io.fd, answer + have, 1, 0) == 1) {
      answer[++have] = 0;
      if (have > 3 && !strcmp(answer + have - 4, "\r\n\r\n")) break;
    }
    if (!wsAccepted(answer)) { printf("no websocket\n"); return 1; }
  }
  uint8_t hello[512];
  io.send(hello, encodeHello("pulso-e2e", argv[4], hello, sizeof hello, argv[5]));
  session.onConnected();

  WsDecoder decoder;
  decoder.reset();
  int step = 0;
  uint32_t start = now(), rated = 0;
  static uint8_t rx[1500];  // about one network packet, so frames arrive cut in pieces
  while (now() - start < 20000) {
    fd_set set;
    FD_ZERO(&set);
    FD_SET(io.fd, &set);
    timeval tv = {0, 10000};
    if (select((int)io.fd + 1, &set, nullptr, nullptr, &tv) > 0) {
      int n = (int)recv(io.fd, (char*)rx, sizeof rx, 0);
      if (n <= 0) { printf("closed by the gateway\n"); return 1; }
      if (io.ws) { if (!decoder.feed(rx, (size_t)n, io)) { printf("websocket closed\n"); return 1; } }
      else session.onBytes(rx, (size_t)n);
    }
    session.tick();
    if (session.denied()) { printf("denied: %s\n", io.text.c_str()); return 0; }
    if (step == 0 && session.online()) { printf("online\n"); session.trigger(); step = 1; }
    else if (step == 1 && io.spoke) { session.trigger(); step = 2; }
    else if (step == 2 && session.state() == State::Showing) {
      printf("answer %s\nvoice %s\nrated %d\n", io.text.c_str(), io.voice ? "yes" : "no", session.thumbs(true));
      session.dismiss();
      rated = now();
      step = 3;
    } else if (step == 3 && now() - rated > 500) {  // room for the notice
      if (!io.offered) { printf("no update\n"); return 0; }
      printf("offer %s\naccepted %d\n", io.offer.c_str(), session.acceptUpdate());
      step = 4;
    } else if (step == 4 && io.rebooted) {
      uint8_t digest[32];
      char hex[65];
      Sha256 h;
      h.update(io.image.data(), io.image.size());
      h.final(digest);
      toHex(digest, 32, hex);
      printf("installed %s\n", hex);
      return 0;
    } else if (step == 4 && session.state() == State::Showing) { printf("refused: %s\n", io.text.c_str()); return 0; }
  }
  printf("timeout at step %d\n", step);
  return 1;
}
