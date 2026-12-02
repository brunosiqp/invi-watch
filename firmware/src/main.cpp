// SKELETON, not tested on hardware. It only fixes the shape of the firmware:
// idle -> record -> send -> show/play -> idle, following docs/PROTOCOL.md.
// Hardware access (microphone, speaker, display, touch) is left as TODO until we
// have the device and its verified pin map.
#include <Arduino.h>

enum class State { Idle, Recording, Waiting, Showing };
static State state = State::Idle;

// Frame types, same ids as watchgw/protocol.py
enum FrameType : uint8_t {
  HELLO = 1, AUDIO = 2, AUDIO_END = 3, FEEDBACK = 4,
  TEXT = 5, AUDIO_REPLY = 6, DONE = 7, ERROR = 8
};

void setup() {
  Serial.begin(115200);
  // TODO: init display, touch, microphone, speaker, Wi-Fi + TLS to the gateway, send HELLO.
}

void loop() {
  switch (state) {
    case State::Idle:      /* TODO: wait for the trigger (touch / button / wake word) */ break;
    case State::Recording: /* TODO: read PCM 16 kHz mono, send AUDIO frames, then AUDIO_END */ break;
    case State::Waiting:   /* TODO: read TEXT, AUDIO_REPLY until DONE (or ERROR) */ break;
    case State::Showing:   /* TODO: show text, play audio, offer thumbs up/down -> FEEDBACK */ break;
  }
}
