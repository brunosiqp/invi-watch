// The watch's own settings, kept in flash (NVS). They are written once over USB by
// tools/setup_watch.py and survive every update.
//
// They are NOT compiled in: the firmware is published in public GitHub Releases, so an image must
// never carry a Wi-Fi password or a token.
#pragma once
#include <Arduino.h>

constexpr int WIFI_SLOTS = 3;

struct Settings {
  String ssid[WIFI_SLOTS], pass[WIFI_SLOTS];  // tried by signal strength: iPhone, office, home...
  String host;           // gateway name or address
  uint16_t port = 443;
  String path;           // "/watch" = WebSocket (Cloudflare). Empty = raw TLS on the local network
  String cert;           // PEM of the gateway to pin. Empty = public certificate authorities
  String token;
  String device = "pulso-01";
  uint8_t volume = 80;   // 0-100
  uint8_t micGain = 18;  // dB added to the microphone: a voice near the wrist peaks around 80%

  bool hasWifi() const { return ssid[0].length() || ssid[1].length() || ssid[2].length(); }
  bool hasGateway() const { return host.length() && token.length(); }
};

extern Settings settings;

void settingsLoad();
// Reads commands from the USB serial port. Call from the UI loop.
void consoleLoop();
