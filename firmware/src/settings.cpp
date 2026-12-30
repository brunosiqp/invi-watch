#include "settings.h"

#include <Preferences.h>
#include <WiFi.h>
#include <esp_system.h>

#include "animation.h"
#include "audio.h"
#include "ble.h"
#include "device.h"
#include "diary.h"
#include "health.h"
#include "health_sync.h"
#include "net.h"
#include "picture.h"
#include "sound.h"

Settings settings;
static const char* const SPACE = "invi";

void settingsLoad() {
  Preferences p;
  if (!p.begin(SPACE, true)) return;  // never configured
  for (int i = 0; i < WIFI_SLOTS; ++i) {
    settings.ssid[i] = p.getString(("ssid" + String(i + 1)).c_str(), "");
    settings.pass[i] = p.getString(("pass" + String(i + 1)).c_str(), "");
  }
  settings.host = p.getString("host", "");
  settings.port = p.getUShort("port", 443);
  settings.path = p.getString("path", "");
  settings.cert = p.getString("cert", "");
  settings.token = p.getString("token", "");
  settings.device = p.getString("device", "pulso-01");
  settings.volume = min<int>(p.getUChar("volume", 80), 100);
  settings.micGain = min<int>(p.getUChar("mic", 18), 40);
  p.end();
}

// ---- Console. One command per line; values travel as hex so any name or password is safe.
// Every answer ends with "ok" or "erro: ...". Secrets can be written but are never printed.

static int digit(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  return -1;
}

static bool fromHex(const String& hex, String& out) {
  if (hex.length() % 2) return false;
  out = "";
  out.reserve(hex.length() / 2);
  for (size_t i = 0; i < hex.length(); i += 2) {
    int a = digit(hex[i]), b = digit(hex[i + 1]);
    if (a < 0 || b < 0 || (a == 0 && b == 0)) return false;
    out += (char)(a << 4 | b);
  }
  return true;
}

static bool store(const String& key, const String& value) {
  if (key == "altura" || key == "peso" || key == "meta" || key == "levantar") return healthStore(key, value.toInt());
  static const char* const TEXT_KEYS[] = {"ssid1", "pass1", "ssid2", "pass2", "ssid3", "pass3",
                                          "host", "path", "cert", "token", "device"};
  Preferences p;
  if (!p.begin(SPACE, false)) return false;
  bool ok = false;
  for (const char* k : TEXT_KEYS)
    if (key == k) {
      if (value.length()) ok = p.putString(k, value) == value.length();
      else { p.remove(k); ok = true; }
    }
  long n = value.toInt();
  if (key == "port") ok = n > 0 && n < 65536 && p.putUShort("port", (uint16_t)n) == 2;
  if (key == "volume") ok = n >= 0 && n <= 100 && p.putUChar("volume", (uint8_t)n) == 1;
  if (key == "volume" && ok) settings.volume = (uint8_t)n;  // heard from the next answer on, no restart needed
  if (key == "mic") ok = n >= 0 && n <= 40 && p.putUChar("mic", (uint8_t)n) == 1;
  p.end();
  return ok;
}

static void info() {
  netPrintStatus(Serial);
  Serial.printf("dispositivo=%s\nredes=%d\ngateway=%s:%u%s\ntoken=%s\ncertificado=%s\nvolume=%u\nmicrofone=%u\n",
                settings.device.c_str(), !!settings.ssid[0].length() + !!settings.ssid[1].length() + !!settings.ssid[2].length(),
                settings.host.c_str(), settings.port, settings.path.c_str(), settings.token.length() ? "sim" : "nao",
                settings.cert.length() ? "fixado" : "publico", settings.volume, settings.micGain);
  for (int i = 0; i < WIFI_SLOTS; ++i) {  // names only, never the passwords
    Serial.printf("rede%d=", i + 1);
    for (char c : settings.ssid[i]) Serial.printf("%02x", (uint8_t)c);
    Serial.println();
  }
  const watch::Power& power = devicePower();
  Serial.printf("bateria=%d\ncarregando=%s\nhora=%lld\n", power.percent, power.charging ? "sim" : "nao", (long long)time(nullptr));
  Serial.printf("partes_sem_uso=%s\n", deviceUnusedOff() ? "desligadas" : "ligadas");
  Serial.printf("cabo=%s\nligado_ha=%lu\nmotivo=%d\nanotacoes=%u\n", deviceOnCable() ? "sim" : "nao", millis() / 1000,
                (int)esp_reset_reason(), (unsigned)diaryLast());
  const Presses& n = devicePresses();
  Serial.printf("toques=%u\nbotao_lateral=%u\nbotao_liga=%u\navisos=%u\n", (unsigned)n.touch, (unsigned)n.side,
                (unsigned)n.power, (unsigned)n.notices);
  Serial.printf("bluetooth=%s\navisos_iphone=%s\n", bleStatus(), bleNotifications() ? "sim" : "nao");
  healthReport(Serial);
  Serial.printf("imagem=%s\nimagem_fraca=%s\n", pictureOn(PICTURE_USUAL) ? "sim" : "nao", pictureOn(PICTURE_LOW) ? "sim" : "nao");
  animationReport(Serial);
  Serial.printf("som=%s\nsom_ms=%u\ntocando=%s\n", soundOn() ? "sim" : "nao", (unsigned)soundMs(), audioPlaying() ? "sim" : "nao");
  for (int i = 0; i < 6; ++i) Serial.printf("pausa_%s=%u\n", deviceStalls()[i].part, (unsigned)deviceStalls()[i].ms);
  Serial.printf("memoria_livre=%u\nmemoria_minima=%u\npsram_livre=%u\n", (unsigned)ESP.getFreeHeap(),
                (unsigned)ESP.getMinFreeHeap(), (unsigned)ESP.getFreePsram());
}

static void run(const String& line) {
  int a = line.indexOf(' ');
  String cmd = a < 0 ? line : line.substring(0, a), rest = a < 0 ? String() : line.substring(a + 1);
  bool ok = true;
  if (cmd == "info") info();
  else if (cmd == "redes") {
    // The watch lists what IT sees: a 5 GHz-only hotspot will not be here.
    netPause(true);
    int n = WiFi.scanNetworks();
    for (int i = 0; i < n; ++i) {
      Serial.printf("rede %ld ", (long)WiFi.RSSI(i));
      String name = WiFi.SSID(i);
      for (char c : name) Serial.printf("%02x", (uint8_t)c);
      Serial.println();
    }
    WiFi.scanDelete();
    netPause(false);
    ok = n >= 0;
  } else if (cmd == "gravar") {
    int b = rest.indexOf(' ');
    String value;
    ok = fromHex(b < 0 ? String() : rest.substring(b + 1), value) && store(b < 0 ? rest : rest.substring(0, b), value);
  } else if (cmd == "apagar") {
    Preferences p;
    ok = p.begin(SPACE, false) && p.clear();
    p.end();
    healthErase();
  } else if (cmd == "reiniciar") {
    Serial.println("ok");
    Serial.flush();
    delay(200);
    ESP.restart();
  } else if (cmd == "tom") audioTestTone();
  else if (cmd == "som") { ok = soundOn(); soundPlay(); }
  else if (cmd == "microfone") ok = audioTestMic(Serial);
  else if (cmd == "assinatura") ok = netTestSignature();
  else if (cmd == "atualizar") netCheckUpdateNow();
  else if (cmd == "internet") netTestInternet(Serial);
  else if (cmd == "vibrar") deviceVibrate();
  else if (cmd == "cores") deviceShowColors();
  else if (cmd == "tela") Serial.printf("tela=%s\n", deviceScreen());
  else if (cmd == "gesto") ok = deviceGesture(rest);
  else if (cmd == "diario") diaryPrint(Serial, (uint32_t)strtoul(rest.c_str(), nullptr, 10));
  else if (cmd == "saude") {         // the same text the iPhone's shortcut sends, over the cable
    String text;
    watch::PhoneHealth numbers;
    ok = fromHex(rest, text) && watch::parsePhoneHealth("Invi Saude", text.c_str(), numbers);
    if (ok) healthFromPhone(numbers);
  }
  else if (cmd == "sensores") healthSensors(Serial);
  else if (cmd == "bluetooth" && rest == "estado") bleReport(Serial);
  else if (cmd == "bluetooth") ok = rest == "parear" ? blePair() : rest == "esquecer" && bleForget();
  else if (cmd == "hora") ok = deviceSetClock((time_t)atoll(rest.c_str()));
  else if (cmd == "aviso") {
    String text;
    ok = fromHex(rest, text) && text.length();
    if (ok) netShowNotice(1, text.c_str(), text.length());
  }
  else ok = false;
  Serial.println(ok ? "ok" : "erro: comando ou valor invalido");
}

void consoleLoop() {
  static String line;
  while (Serial.available()) {
    char c = (char)Serial.read();
    if (c == '\r') continue;
    if (c != '\n') {
      if (line.length() < 8192) line += c;
      continue;
    }
    line.trim();
    if (line.length()) run(line);
    line = "";
  }
}
