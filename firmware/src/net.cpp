#include "net.h"

#include <HTTPClient.h>
#include <esp_heap_caps.h>
#include <mbedtls/platform.h>
#include <NetworkClientSecure.h>
#include <WiFi.h>
#include <esp_ota_ops.h>
#include <session.h>
#include <ws.h>

#include "audio.h"
#include "release_key.h"
#include "release_verify.h"
#include "settings.h"

using namespace watch;

extern const uint8_t caBundleStart[] asm("_binary_x509_crt_bundle_start");
extern const uint8_t caBundleEnd[] asm("_binary_x509_crt_bundle_end");

static const char* const RELEASES = "https://github.com/brunosiqp/invi-watch/releases/";
constexpr uint32_t CHECK_EVERY_MS = 6 * 3600 * 1000, CHECK_RETRY_MS = 30 * 60 * 1000;
constexpr uint32_t LATER_MS = 24 * 3600 * 1000;
constexpr uint32_t DENIED_MS = 120000;       // the gateway locks a source after 5 refusals in 60 s
constexpr uint32_t DOWNLOAD_STALL_MS = 30000;
constexpr size_t MANIFEST_MAX = 4096;

// The Arduino core confirms a new firmware before setup() unless this says otherwise. We confirm it
// only after it proved it can still reach the outside world (see healthy()); if it cannot, the next
// reset goes back to the previous version by itself.
extern "C" bool verifyRollbackLater() { return true; }

static SemaphoreHandle_t mutex;
static QueueHandle_t commands;
static Snapshot snap;
static volatile bool pauseWanted, paused, checkWanted, probeWanted;
static char probeResult[48];

struct Lock {
  Lock() { xSemaphoreTake(mutex, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(mutex); }
};

static void copyText(char* out, size_t cap, const char* in, size_t len) {
  size_t n = min(len, cap - 1);
  if (n < len) while (n && ((uint8_t)in[n] & 0xC0) == 0x80) --n;  // never cut a character in half
  memcpy(out, in, n);
  out[n] = 0;
}

static bool passed(uint32_t at) { return (int32_t)(millis() - at) >= 0; }

// ---- The conversation's view of the hardware.
class WatchIo : public Io, public WsDecoder::Sink {
 public:
  NetworkClientSecure* client = nullptr;
  bool websocket = false;

  bool send(const uint8_t* data, size_t len) override {
    return websocket ? sendWs(WS_BINARY, data, len) : raw(data, len);
  }
  size_t readMic(uint8_t* pcm, size_t cap) override { return audioReadMic(pcm, cap); }
  void showText(const char* text, size_t len) override {
    Lock l;
    copyText(snap.text, sizeof snap.text, text, len);
  }
  void playPcm(const uint8_t* pcm, size_t len) override { audioPlay(pcm, len); }
  bool playing() override { return audioPlaying(); }
  void stopPlaying() override { audioStop(); }
  void showNotice(uint8_t severity, const char* text, size_t len) override {
    Lock l;
    copyText(snap.notice, sizeof snap.notice, text, len);
    snap.noticeSeverity = severity;
    ++snap.noticeSeq;
  }
  uint32_t nowMs() override { return millis(); }

  void offerUpdate(const char* version, uint32_t, const char* notes, size_t len) override;
  void updateProgress(uint32_t done, uint32_t total) override {
    Lock l;
    snap.updateDone = done;
    snap.updateTotal = total;
  }

  bool otaBegin(uint32_t size) override {
    slot = esp_ota_get_next_update_partition(nullptr);
    // Sequential: erases as it goes, instead of stopping everything for seconds at the start.
    return slot && size <= slot->size && esp_ota_begin(slot, OTA_WITH_SEQUENTIAL_WRITES, &ota) == ESP_OK;
  }
  bool otaWrite(const uint8_t* data, size_t len) override { return esp_ota_write(ota, data, len) == ESP_OK; }
  bool verifySignature(const uint8_t* msg, size_t n, const uint8_t* sig, size_t sigLen) override {
    return verifyRelease(RELEASE_PUBLIC_KEY, msg, n, sig, sigLen);
  }
  bool otaFinish() override { return esp_ota_end(ota) == ESP_OK && esp_ota_set_boot_partition(slot) == ESP_OK; }
  void otaAbort() override { esp_ota_abort(ota); }
  void reboot() override { delay(600); ESP.restart(); }

  void wsData(const uint8_t* data, size_t len) override;
  void wsPing(const uint8_t* data, size_t len) override { sendWs(WS_PONG, data, len); }

 private:
  bool raw(const uint8_t* data, size_t len) {
    return client && client->connected() && client->write(data, len) == len;
  }
  bool sendWs(uint8_t opcode, const uint8_t* data, size_t len) {
    if (len > sizeof out - WS_HEADER_MAX) return false;
    uint8_t head[WS_HEADER_MAX], *body = out + WS_HEADER_MAX;
    memcpy(body, data, len);
    size_t h = wsFrame(opcode, body, len, esp_random(), head);
    memcpy(body - h, head, h);  // header and body in one TLS record
    return raw(body - h, h + len);
  }
  uint8_t out[WS_HEADER_MAX + HEADER_SIZE + MIC_CHUNK];
  const esp_partition_t* slot = nullptr;
  esp_ota_handle_t ota = 0;
};

static WatchIo io;
static Session session(io, nullptr, 0);   // netBegin() gives it the buffer
static WsDecoder decoder;
constexpr size_t FRAME = 8200, CHUNK = 4096;  // the gateway sends frames of at most 8192 bytes
static uint8_t* rx;

void WatchIo::wsData(const uint8_t* data, size_t len) { session.onBytes(data, len); }

// ---- Offers: one at a time, from GitHub or from the gateway, and "later" silences both.
static Manifest latest;
static bool fromGitHub;
static uint32_t laterUntil;
static bool later;

static bool offerAllowed(const char* version) {
  if (later && passed(laterUntil)) later = false;
  return !later && isNewer(version, FIRMWARE_VERSION);
}

static void publishOffer(const char* version, const char* notes, size_t len) {
  Lock l;
  copyText(snap.offerVersion, sizeof snap.offerVersion, version, strlen(version));
  copyText(snap.offerNotes, sizeof snap.offerNotes, notes, len);
  snap.offer = true;
}

static void clearOffer() {
  Lock l;
  snap.offer = false;
}

static void snooze(uint32_t ms) {
  later = true;
  laterUntil = millis() + ms;
  session.declineUpdate();
  clearOffer();
}

void WatchIo::offerUpdate(const char* version, uint32_t, const char* notes, size_t len) {
  if (!offerAllowed(version) || snap.offer) return;
  fromGitHub = false;
  publishOffer(version, notes, len);
}

// ---- Gateway link.
static uint32_t nextTry, backoff = 2000;

static void secure(NetworkClientSecure& c, bool pinned) {
  if (pinned) c.setCACert(settings.cert.c_str());  // trusts exactly this certificate
  else c.setCACertBundle(caBundleStart, caBundleEnd - caBundleStart);
  c.setHandshakeTimeout(20);
  c.setTimeout(10000);
}

static void disconnect() {
  session.onDisconnected();
  delete io.client;
  io.client = nullptr;
}

static bool upgrade() {
  char text[512];
  uint8_t nonce[16];
  esp_fill_random(nonce, sizeof nonce);
  size_t n = wsRequest(settings.host.c_str(), settings.path.c_str(), nonce, text, sizeof text);
  if (!n || io.client->write((const uint8_t*)text, n) != n) return false;
  // Byte by byte, so nothing after the blank line (the first frames) is swallowed.
  size_t have = 0, tail = 0, total = 0;
  uint32_t start = millis();
  while (millis() - start < 10000 && total < 4096) {
    int c = io.client->available() ? io.client->read() : -1;
    if (c < 0) {
      if (!io.client->connected()) return false;
      delay(5);
      continue;
    }
    ++total;
    if (have < sizeof text - 1) text[have++] = (char)c;
    const char* end = "\r\n\r\n";
    tail = c == end[tail] ? tail + 1 : (c == '\r' ? 1 : 0);
    if (tail == 4) {
      text[have] = 0;
      return wsAccepted(text);
    }
  }
  return false;
}

static void connectGateway() {
  io.client = new NetworkClientSecure();
  io.websocket = settings.path.length() > 0;
  secure(*io.client, settings.cert.length() > 0);
  decoder.reset();
  uint8_t hello[512];
  size_t n = encodeHello(settings.device.c_str(), settings.token.c_str(), hello, sizeof hello, FIRMWARE_VERSION);
  bool ok = n && io.client->connect(settings.host.c_str(), settings.port);
  if (ok) io.client->setNoDelay(true);
  if (ok && io.websocket) ok = upgrade();
  if (ok) ok = io.send(hello, n);
  memset(hello, 0, sizeof hello);
  if (ok) { session.onConnected(); return; }
  delete io.client;
  io.client = nullptr;
  nextTry = millis() + backoff;
  backoff = min<uint32_t>(backoff * 2, 60000);
}

// Reads what arrived and drops the link when it is gone.
static void serveGateway() {
  bool alive = true;
  int waiting = io.client->available();
  while (alive && waiting > 0) {
    int got = io.client->read(rx, min<int>(waiting, CHUNK));
    if (got <= 0) break;
    if (io.websocket) alive = decoder.feed(rx, (size_t)got, io);
    else session.onBytes(rx, (size_t)got);
    if (session.linkDead()) break;
    waiting = io.client->available();
  }
  session.tick();
  if (session.online()) backoff = 2000;
  bool refused = session.denied();
  if (alive && !refused && !session.linkDead() && io.client->connected()) return;
  disconnect();
  nextTry = millis() + (refused ? DENIED_MS : backoff);
  if (!refused) backoff = min<uint32_t>(backoff * 2, 60000);
  Lock l;
  snap.denied = refused;
}

// ---- Updates straight from GitHub Releases. Works without the gateway.
static uint32_t nextCheck;
static bool healthDone;

static void healthy() {
  if (healthDone) return;
  healthDone = true;
  esp_ota_mark_app_valid_cancel_rollback();  // harmless when there is nothing to confirm
}

static bool get(HTTPClient& http, NetworkClientSecure& client, const String& url) {
  secure(client, false);
  http.setFollowRedirects(HTTPC_STRICT_FOLLOW_REDIRECTS);  // GitHub sends the files from another host
  http.setUserAgent("invi-watch");
  http.setConnectTimeout(15000);
  http.setTimeout(15000);
  http.setReuse(false);
  return http.begin(client, url) && http.GET() == HTTP_CODE_OK;
}

// Only one TLS connection fits comfortably in memory: the gateway one must be closed before.
static bool checkGitHub() {
  bool ok = false;
  {
    NetworkClientSecure client;
    HTTPClient http;
    if (get(http, client, String(RELEASES) + "latest/download/manifest.json")) {
      int size = http.getSize();
      if (size <= (int)MANIFEST_MAX) {
        String body = http.getString();
        static Manifest fresh;
        ok = body.length() <= MANIFEST_MAX && parseManifest(body.c_str(), body.length(), fresh);
        if (ok) latest = fresh;  // a broken answer never disturbs an offer already on the screen
      }
    }
    http.end();
  }
  if (!ok) return false;
  healthy();
  if (offerAllowed(latest.version)) {
    fromGitHub = true;
    publishOffer(latest.version, latest.notes, strlen(latest.notes));
  }
  return true;
}

// Can this network be used? Some companies answer for GitHub with a certificate of their own.
static void probe() {
  IPAddress ip;
  uint32_t start = millis();
  if (!WiFi.hostByName("github.com", ip)) { strcpy(probeResult, "sem dns"); return; }
  NetworkClientSecure client;
  secure(client, false);
  if (client.connect("github.com", 443)) {
    snprintf(probeResult, sizeof probeResult, "ok %u ms", (unsigned)(millis() - start));
    return;
  }
  char text[80];
  int error = client.lastError(text, sizeof text);
  bool untrusted = error == -0x2700 || error == -0x3000;  // certificate verification failed, or refused by the bundle
  snprintf(probeResult, sizeof probeResult, untrusted ? "certificado trocado (%d)" : "sem conexao (%d)", error);
}

static const char* download(Updater& updater) {
  NetworkClientSecure client;
  HTTPClient http;
  // By tag, not "latest": a release published in the middle must not mix with this manifest.
  if (!get(http, client, String(RELEASES) + "download/v" + latest.version + "/" + latest.file)) return "download failed";
  if (http.getSize() > 0 && (uint32_t)http.getSize() != latest.size) return "image incomplete";
  const char* error = updater.begin(latest.version, latest.size, latest.sha256);
  if (error) return error;
  NetworkClient* stream = http.getStreamPtr();
  uint32_t last = millis();
  while (!error && updater.received() < latest.size) {
    int waiting = stream->available();
    if (waiting <= 0) {
      if (!stream->connected() || millis() - last > DOWNLOAD_STALL_MS) error = "download failed";
      delay(5);
      continue;
    }
    int got = stream->read(rx, min<size_t>(min<size_t>(waiting, CHUNK), latest.size - updater.received()));
    if (got <= 0) continue;
    last = millis();
    error = updater.write(rx, (size_t)got);
    io.updateProgress(updater.received(), latest.size);
    delay(1);  // lets core 0 idle: its watchdog restarts the watch after 5 s without a pause
  }
  if (!error) error = updater.finish(latest.signature, latest.signatureLen);
  if (error) updater.abort();
  http.end();
  return error;
}

static void installFromGitHub() {
  disconnect();
  {
    Lock l;
    snap.updateDone = 0;
    snap.updateTotal = latest.size;
    snap.installing = true;
  }
  clearOffer();
  static Updater updater(io);
  const char* error = download(updater);
  if (!error) io.reboot();  // does not return
  {
    Lock l;
    snap.installing = false;
  }
  session.report(error);
  snooze(CHECK_RETRY_MS);
}

// ---- Wi-Fi: joins the strongest known network in range.
static uint32_t nextScan, scanWait = 3000;

static bool joinWifi() {
  int found = WiFi.scanNetworks(), best = -1, slot = -1;
  for (int i = 0; i < found; ++i)
    for (int k = 0; k < WIFI_SLOTS; ++k)
      if (settings.ssid[k].length() && WiFi.SSID(i) == settings.ssid[k] && (best < 0 || WiFi.RSSI(i) > WiFi.RSSI(best))) {
        best = i;
        slot = k;
      }
  WiFi.scanDelete();
  if (slot < 0) return false;
  WiFi.begin(settings.ssid[slot].c_str(), settings.pass[slot].c_str());
  for (uint32_t start = millis(); millis() - start < 15000 && !pauseWanted; delay(50))
    if (WiFi.status() == WL_CONNECTED) return true;
  WiFi.disconnect();
  return false;
}

static void handle(Cmd cmd) {
  switch (cmd) {
    case Cmd::Talk: if (session.state() == State::Recording || session.online()) session.trigger(); break;
    case Cmd::Dismiss: session.dismiss(); break;
    case Cmd::ThumbUp: session.thumbs(true); session.dismiss(); break;
    case Cmd::ThumbDown: session.thumbs(false); session.dismiss(); break;
    case Cmd::Later: snooze(LATER_MS); break;
    case Cmd::Install:
      if (session.state() != State::Idle) break;
      if (fromGitHub) installFromGitHub();
      else {
        clearOffer();
        if (!session.acceptUpdate()) session.report("download failed");
      }
      break;
    case Cmd::Retry:
      scanWait = 3000;
      nextScan = millis();
      if (!snap.denied) { backoff = 2000; nextTry = millis(); }  // refused: hurrying would lock us out
      break;
    case Cmd::None: break;
  }
}

static void publish() {
  Lock l;
  snap.wifi = WiFi.status() == WL_CONNECTED;
  snap.online = session.online() && io.client;
  if (snap.online) snap.denied = false;
  snap.session = session.state();
  snap.speaking = audioPlaying();
  snap.canRate = session.canRate();
  snap.installing = session.state() == State::Updating;
}

static void task(void*) {
  WiFi.persistent(false);  // the passwords live in our own settings only
  WiFi.mode(WIFI_STA);
  WiFi.setHostname("invi-watch");
  WiFi.setAutoReconnect(false);
  nextScan = nextCheck = nextTry = millis();
  bool hadWifi = false;
  for (;;) {
    Cmd cmd;
    while (xQueueReceive(commands, &cmd, 0)) handle(cmd);

    if (pauseWanted) {
      if (!paused) { disconnect(); WiFi.disconnect(); publish(); paused = true; }
      delay(20);
      continue;
    }
    paused = false;

    bool wifi = WiFi.status() == WL_CONNECTED;
    if (!wifi) {
      if (hadWifi) { hadWifi = false; disconnect(); scanWait = 3000; nextScan = millis(); }
      session.tick();
      publish();
      if (settings.hasWifi() && passed(nextScan) && !joinWifi()) {
        // The iPhone stops announcing its hotspot when nobody uses it: keep looking, ever less often.
        nextScan = millis() + scanWait;
        scanWait = min<uint32_t>(scanWait * 2, 60000);
      }
      delay(20);
      continue;
    }
    if (probeWanted) { disconnect(); probe(); nextTry = millis(); probeWanted = false; }
    if (!hadWifi) {
      hadWifi = true;
      backoff = 2000;
      nextTry = millis();
      configTzTime("<-03>3", "time.google.com", "pool.ntp.org");
    }

    if (session.state() == State::Idle && (checkWanted || passed(nextCheck))) {
      checkWanted = false;
      disconnect();
      nextCheck = millis() + (checkGitHub() ? CHECK_EVERY_MS : CHECK_RETRY_MS);
      nextTry = millis();
    }
    if (io.client) serveGateway();
    else {
      session.tick();
      if (settings.hasGateway() && passed(nextTry)) connectGateway();
    }
    if (session.online()) healthy();
    publish();
    if (session.state() != State::Recording) delay(10);  // recording already waits for the microphone
    else vTaskDelay(1);
  }
}

// Encryption asks for some 45 KB per connection. Bluetooth leaves little more than that of internal memory,
// and there are megabytes of PSRAM.
static void* psramCalloc(size_t count, size_t size) {
  return heap_caps_calloc_prefer(count, size, 2, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT);
}

void netBegin() {
  mbedtls_platform_set_calloc_free(psramCalloc, heap_caps_free);
  rx = (uint8_t*)psramCalloc(1, CHUNK);
  session.useStorage((uint8_t*)psramCalloc(1, FRAME), FRAME);
  mutex = xSemaphoreCreateMutex();
  commands = xQueueCreate(8, sizeof(Cmd));
  snap.configured = settings.hasWifi();
  snap.gateway = settings.hasGateway();
  xTaskCreatePinnedToCore(task, "net", 12288, nullptr, 3, nullptr, 0);
}

void netCommand(Cmd cmd) {
  if (cmd != Cmd::None) xQueueSend(commands, &cmd, 0);
}

void netSnapshot(Snapshot& out) {
  Lock l;
  out = snap;
}

void netPause(bool pause) {
  pauseWanted = pause;
  while (pause && !paused) delay(20);
}

void netPrintStatus(Print& out) {
  Snapshot s;
  netSnapshot(s);
  esp_ota_img_states_t state = ESP_OTA_IMG_UNDEFINED;
  const esp_partition_t* running = esp_ota_get_running_partition();
  esp_ota_get_state_partition(running, &state);
  out.printf("versao=%s\nparticao=%s%s\nwifi=%s", FIRMWARE_VERSION, running->label,
             state == ESP_OTA_IMG_PENDING_VERIFY ? " (em teste)" : "", s.wifi ? "sim" : "nao");
  if (s.wifi) out.printf(" %s %d dBm", WiFi.localIP().toString().c_str(), (int)WiFi.RSSI());
  out.printf("\nconectado=%s\nversao_nova=%s\n", s.online ? "sim" : s.denied ? "recusado" : "nao",
             s.offer ? s.offerVersion : "nenhuma");
}

void netShowNotice(uint8_t severity, const char* text, size_t len) { io.showNotice(severity, text, len); }

void netTestInternet(Print& out) {
  strcpy(probeResult, "sem wifi");
  if (WiFi.status() == WL_CONNECTED) {
    strcpy(probeResult, "sem resposta");
    probeWanted = true;
    for (uint32_t start = millis(); probeWanted && millis() - start < 45000;) delay(20);
  }
  out.printf("internet=%s\n", probeResult);
}

void netCheckUpdateNow() {
  later = false;
  checkWanted = true;
}

bool netTestSignature() {
  // RFC 6979, A.2.5: P-256, SHA-256, message "sample".
  static const uint8_t key[65] = {
      0x04, 0x60, 0xFE, 0xD4, 0xBA, 0x25, 0x5A, 0x9D, 0x31, 0xC9, 0x61, 0xEB, 0x74, 0xC6, 0x35, 0x6D, 0x68,
      0xC0, 0x49, 0xB8, 0x92, 0x3B, 0x61, 0xFA, 0x6C, 0xE6, 0x69, 0x62, 0x2E, 0x60, 0xF2, 0x9F, 0xB6,
      0x79, 0x03, 0xFE, 0x10, 0x08, 0xB8, 0xBC, 0x99, 0xA4, 0x1A, 0xE9, 0xE9, 0x56, 0x28, 0xBC, 0x64,
      0xF2, 0xF1, 0xB2, 0x0C, 0x2D, 0x7E, 0x9F, 0x51, 0x77, 0xA3, 0xC2, 0x94, 0xD4, 0x46, 0x22, 0x99};
  static const uint8_t sig[] = {
      0x30, 0x46, 0x02, 0x21, 0x00, 0xEF, 0xD4, 0x8B, 0x2A, 0xAC, 0xB6, 0xA8, 0xFD, 0x11, 0x40, 0xDD, 0x9C, 0xD4,
      0x5E, 0x81, 0xD6, 0x9D, 0x2C, 0x87, 0x7B, 0x56, 0xAA, 0xF9, 0x91, 0xC3, 0x4D, 0x0E, 0xA8, 0x4E, 0xAF, 0x37, 0x16,
      0x02, 0x21, 0x00, 0xF7, 0xCB, 0x1C, 0x94, 0x2D, 0x65, 0x7C, 0x41, 0xD4, 0x36, 0xC7, 0xA1, 0xB6, 0xE2, 0x9F, 0x65,
      0xF3, 0xE9, 0x00, 0xDB, 0xB9, 0xAF, 0xF4, 0x06, 0x4D, 0xC4, 0xAB, 0x2F, 0x84, 0x3A, 0xCD, 0xA8};
  return verifyRelease(key, (const uint8_t*)"sample", 6, sig, sizeof sig) &&
         !verifyRelease(key, (const uint8_t*)"sampl3", 6, sig, sizeof sig);
}
