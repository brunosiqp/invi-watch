#include "audio.h"

#include <LilyGoLib.h>
#include <freertos/idf_additions.h>
#include <freertos/stream_buffer.h>
#include <mic.h>
#include <ws.h>

#include "settings.h"

constexpr size_t RATE = 16000, QUEUE_BYTES = RATE * 2 * 20;  // 20 s; answers are cut near 10 s
static StreamBufferHandle_t queue;
static volatile bool active, discard;
static volatile float level;
static watch::MicFilter mic;

static float loudness(const int16_t* s, size_t n) {
  if (!n) return 0;
  float sum = 0;
  for (size_t i = 0; i < n; ++i) sum += (float)s[i] * s[i];
  float rms = sqrtf(sum / n);
  return constrain(rms / 5000.f, 0.f, 1.f);
}

static void player(void*) {
  static int16_t mono[256], stereo[512];
  AudioOutputIf* out = instance.getAudioOutput();
  for (;;) {
    size_t got = xStreamBufferReceive(queue, mono, sizeof mono, active ? pdMS_TO_TICKS(150) : portMAX_DELAY);
    if (discard) {
      while (xStreamBufferReceive(queue, mono, sizeof mono, 0)) {}
      discard = false;
      continue;            // what comes next starts at once; if nothing comes, the turn below closes the speaker
    }
    if (!got) {
      if (!active) continue;
      memset(stereo, 0, sizeof stereo);  // push the last words out of the DMA buffers before cutting power
      for (size_t i = 0; i < RATE / 5; i += 256) out->write((const uint8_t*)stereo, sizeof stereo);
      out->close();
      level = 0;
      active = false;
      continue;
    }
    if (!active) {
      active = true;
      out->setVolume(settings.volume);
      out->open(16, 2, RATE);
    }
    size_t n = got / 2;
    level = loudness(mono, n);
    for (size_t i = 0; i < n; ++i) stereo[i * 2] = stereo[i * 2 + 1] = mono[i];  // same voice on both channels
    out->write((const uint8_t*)stereo, n * 4);
  }
}

void audioBegin() {
  instance.getAudioInput()->setMicGain(0);  // the gain is ours, applied after the offset is gone
  mic.setGain(settings.micGain);
  queue = xStreamBufferCreateWithCaps(QUEUE_BYTES, 2, MALLOC_CAP_SPIRAM);
  assert(queue);
  xTaskCreatePinnedToCore(player, "player", 6144, nullptr, 6, nullptr, 1);
}

size_t audioReadMic(uint8_t* pcm, size_t maxBytes) {
  int got = instance.getAudioInput()->read(pcm, maxBytes & ~(size_t)1);
  if (got <= 0) return 0;
  mic.run((int16_t*)pcm, got / 2);
  level = loudness((const int16_t*)pcm, got / 2);
  return (size_t)got;
}

void audioPlay(const uint8_t* pcm, size_t len) {
  while (len && !discard) {
    size_t sent = xStreamBufferSend(queue, pcm, len, pdMS_TO_TICKS(1000));
    if (!sent) return;  // the speaker is stuck: lose sound, never the connection
    pcm += sent;
    len -= sent;
  }
}

bool audioPlaying() { return active || xStreamBufferBytesAvailable(queue) > 0; }

void audioStop() {
  if (audioPlaying()) discard = true;
}

bool audioStopping() { return discard; }

float audioLevel() { return level; }

void audioTestTone() {
  static int16_t tone[RATE / 100];
  for (size_t i = 0; i < RATE / 100; ++i) tone[i] = (int16_t)(12000 * sinf(2 * PI * 1000 * i / RATE));
  for (int i = 0; i < 100; ++i) audioPlay((const uint8_t*)tone, sizeof tone);
}

bool audioTestMic(Print& out) {
  constexpr size_t TOTAL = RATE * 2 * 3;
  uint8_t* pcm = (uint8_t*)ps_malloc(TOTAL);
  if (!pcm) return false;
  size_t have = 0;
  uint32_t start = millis();
  while (have < TOTAL && millis() - start < 6000) have += audioReadMic(pcm + have, min<size_t>(3200, TOTAL - have));
  char line[69];
  for (size_t i = 0; i < have; i += 48) {
    // The core throws queued bytes away when it takes a hiccup for an unplugged cable: never leave it short of room.
    for (uint32_t since = millis(); out.availableForWrite() < 128 && millis() - since < 2000;) delay(1);
    watch::base64(pcm + i, min<size_t>(48, have - i), line);
    out.printf("pcm %s\n", line);
  }
  out.printf("gravado %u\n", (unsigned)have);  // the computer checks that everything arrived
  free(pcm);
  return have == TOTAL;
}
