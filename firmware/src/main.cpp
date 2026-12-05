// NOT TESTED ON HARDWARE (the T-Watch Ultra arrives in January 2027).
//
// What is verified: lib/watchproto (protocol + conversation state machine) builds with
// -Wall -Wextra -Werror and passes the host tests (python tools/run_firmware_tests.py).
// What is NOT verified: everything in WatchIo below. Each TODO needs the manufacturer's pin map
// and a real device. Do not trust it until it has run on the watch.
#include <Arduino.h>

#include "session.h"

class WatchIo : public watch::Io {
 public:
  bool send(const uint8_t*, size_t) override {
    return false;  // TODO: write to the TLS socket (WiFiClientSecure, pinned gateway certificate)
  }
  size_t readMic(uint8_t*, size_t) override {
    return 0;  // TODO: read PCM s16le 16 kHz mono from the microphone (I2S / PDM)
  }
  void showText(const char*, size_t) override {
    // TODO: draw on the display
  }
  void playPcm(const uint8_t*, size_t) override {
    // TODO: write to the speaker (I2S), queue chunks so playback does not stutter
  }
  void showNotice(uint8_t, const char*, size_t) override {
    // TODO: draw the alert (red for 2, amber for 1) and vibrate for severity 1 and 2
  }
  uint32_t nowMs() override { return millis(); }
};

static WatchIo io;
static uint8_t parserStorage[8200];  // gateway sends AUDIO_REPLY chunks of at most 8192 bytes
static watch::Session session(io, parserStorage, sizeof parserStorage);

void setup() {
  Serial.begin(115200);
  // TODO: init display, touch/button, audio, Wi-Fi and TLS connection; send HELLO
  //       (watch::encodeHello(deviceId, credential, ...)) once connected.
}

void loop() {
  session.tick();
  // TODO: if the socket has bytes, session.onBytes(data, len)
  // TODO: on the talk trigger, session.trigger(); on a thumbs gesture, session.thumbs(up)
}
