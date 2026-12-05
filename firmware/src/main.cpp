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

  // ---- Updates (docs/UPDATES.md). Verified on the host with a fake; the real calls need the device.
  void offerUpdate(const char*, uint32_t, const char*, size_t) override {
    // TODO: show "update vX.Y.Z: tap to install" (design/watch-ui.html); on tap call
    //       session.acceptUpdate(), on dismiss session.declineUpdate()
  }
  void updateProgress(uint32_t, uint32_t) override {
    // TODO: draw the progress bar
  }
  bool otaBegin(uint32_t) override {
    return false;  // TODO: esp_ota_get_next_update_partition + esp_ota_begin(part, size, &handle)
  }
  bool otaWrite(const uint8_t*, size_t) override {
    return false;  // TODO: esp_ota_write(handle, data, len)
  }
  bool verifySignature(const uint8_t*, size_t, const uint8_t*, size_t) override {
    return false;  // TODO: mbedtls_sha256 of the message, mbedtls_pk_verify with the baked-in P-256
                   //       public key (tools/release.py prints it as a C array). Keep returning false
                   //       until it is implemented: that makes updates impossible, which is safe.
  }
  bool otaFinish() override {
    return false;  // TODO: esp_ota_end(handle) + esp_ota_set_boot_partition(part)
  }
  void otaAbort() override {
    // TODO: esp_ota_abort(handle)
  }
  void reboot() override {
    // TODO: esp_restart()
  }
  void confirmBoot() override {
    // TODO: esp_ota_mark_app_valid_cancel_rollback(); needs CONFIG_BOOTLOADER_APP_ROLLBACK_ENABLE.
    //       Without the confirmation the bootloader returns to the previous firmware on the next reset.
  }
};

static WatchIo io;
static uint8_t parserStorage[8200];  // gateway sends AUDIO_REPLY chunks of at most 8192 bytes
static watch::Session session(io, parserStorage, sizeof parserStorage);

void setup() {
  Serial.begin(115200);
  // TODO: init display, touch/button, audio, Wi-Fi and TLS connection; send HELLO
  //       (watch::encodeHello(deviceId, credential, buf, cap, FIRMWARE_VERSION)) once connected.
  //       After the first healthy connection of a new firmware: session.markHealthy().
}

// Screens and gestures (design/watch-ui.html): one tap = clock, double tap = Invi (calm),
// long press = screen off, 25 s idle on Invi -> clock, 60 s idle on the clock -> screen off.
// On the Invi screen one tap talks (session.trigger()). A NOTICE lights a sleeping screen.

void loop() {
  session.tick();
  // TODO: if the socket has bytes, session.onBytes(data, len)
  // TODO: on the talk trigger, session.trigger(); on a thumbs gesture, session.thumbs(up)
}
