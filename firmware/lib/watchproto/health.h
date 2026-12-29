// Steps of the day and of the week. No Arduino: src/health.cpp brings the count of the motion chip
// and keeps the Record in flash; the host tests cover the rest.
//
// The watch has a motion sensor and no heart rate sensor. Distance and calories are estimates from steps,
// height and weight, and the screens say so with "~".
#pragma once
#include <stdint.h>

namespace watch {

enum class Motion : uint8_t { Unknown, Still, Walking, Running, Cycling, Vehicle };

struct Profile { uint16_t height = 170, weight = 70, goal = 8000; };  // cm, kg, steps per day

// What survives a restart. Written to flash as it is: change VERSION when the layout changes.
struct Record {
  static constexpr uint32_t VERSION = 1;
  uint32_t version = VERSION;
  int32_t day = 0;           // days since 1970, local time; 0 = the clock was never right
  uint32_t steps = 0, runSteps = 0;
  uint32_t before[6] = {0, 0, 0, 0, 0, 0};  // yesterday first
};

inline float metersOf(const Profile& p, uint32_t steps, bool run) { return steps * p.height * (run ? .0065f : .00414f); }
inline float kcalOf(const Profile& p, float meters, bool run) { return meters / 1000 * p.weight * (run ? 1.03f : .73f); }

class Health {
 public:
  Profile profile;
  Motion motion = Motion::Unknown;

  const Record& record() const { return r_; }
  void restore(const Record& r) { if (r.version == Record::VERSION) r_ = r; }
  void erase() { r_ = Record(); }

  // `total` is the chip's own counter, which goes back to zero when the chip restarts.
  void count(uint32_t total) {
    uint32_t more = total >= chip_ ? total - chip_ : total;
    chip_ = total;
    r_.steps += more;
    if (motion == Motion::Running) r_.runSteps += more;
  }

  // Call often, with day 0 while the clock is not set.
  void tick(int32_t day) {
    if (day <= 0) return;
    if (!r_.day || day < r_.day - 1) r_.day = day;    // first good clock, or it had been far in the future
    for (; r_.day < day; ++r_.day) {
      if (day - r_.day > 7) r_.day = day - 7;
      for (int i = 5; i > 0; --i) r_.before[i] = r_.before[i - 1];
      r_.before[0] = r_.steps;
      r_.steps = r_.runSteps = 0;
    }
  }

  float meters() const { return metersOf(profile, r_.steps - r_.runSteps, false) + metersOf(profile, r_.runSteps, true); }
  float kcal() const {
    return kcalOf(profile, metersOf(profile, r_.steps - r_.runSteps, false), false) +
           kcalOf(profile, metersOf(profile, r_.runSteps, true), true);
  }
 private:
  Record r_;
  uint32_t chip_ = 0;
};

}  // namespace watch
