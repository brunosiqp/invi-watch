// Cleans what the PDM microphone delivers: the chip adds a large constant offset (about 600 at 0 dB), which
// would read as loudness and, multiplied by the gain, would clip before any voice did.
#pragma once
#include <math.h>
#include <stddef.h>
#include <stdint.h>

namespace watch {

class MicFilter {
 public:
  void setGain(float db) { factor_ = powf(10.f, db / 20.f); }

  void run(int16_t* s, size_t n) {
    if (!n) return;
    if (!started_) {  // start from the average, so the first instants are not a loud click
      float sum = 0;
      for (size_t i = 0; i < n; ++i) sum += s[i];
      offset_ = sum / n;
      started_ = true;
    }
    for (size_t i = 0; i < n; ++i) {
      offset_ += (s[i] - offset_) / 128;  // follows only what is slower than about 20 Hz at 16 kHz
      float v = (s[i] - offset_) * factor_;
      s[i] = v > 32767 ? 32767 : v < -32768 ? -32768 : (int16_t)v;
    }
  }

 private:
  float factor_ = 1, offset_ = 0;
  bool started_ = false;
};

}  // namespace watch
