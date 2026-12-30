// Steps of the day and of the week. No Arduino: src/health.cpp brings the count of the motion chip
// and keeps the Record in flash; the host tests cover the rest.
//
// The watch has a motion sensor and no heart rate sensor. Distance and calories are estimates from steps,
// height and weight, and the screens say so with "~".
#pragma once
#include <stddef.h>
#include <stdint.h>
#include <string.h>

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

// The numbers of the iPhone's Health app. The watch cannot read that app: a shortcut on the iPhone shows them in a
// notification, titled "Invi Saude", with a text such as "passos 6482 km 4,6 kcal 310 treino 35". -1 = not given.
struct PhoneHealth {
  int32_t day = 0;           // the watch's, when they arrived
  uint32_t at = 0;           // UTC
  int32_t steps = -1, meters = -1, kcal = -1, workout = -1;   // workout in minutes
};

// 6482, "6.482" and "6482,73" are the same steps; in "4,567 km" the last mark is always the decimal one.
inline bool readNumber(const char*& p, const char* end, bool decimals, double& out) {
  const char* s = p;
  const char* mark = nullptr;
  int digits = 0, after = 0, marks = 0;
  for (; s < end && ((*s >= '0' && *s <= '9') || ((*s == '.' || *s == ',') && digits)); ++s) {
    if (*s == '.' || *s == ',') { mark = s; after = 0; ++marks; }
    else { ++digits; ++after; }
  }
  if (!digits) return false;
  int before = mark ? (int)(mark - p) : 0;
  bool thousands = mark && !decimals && after == 3 && (marks > 1 || before <= 3);
  double whole = 0, part = 0, scale = 1;
  for (const char* q = p; q < s; ++q) {
    if (*q == '.' || *q == ',') continue;
    if (mark && !thousands && q > mark) { scale /= 10; part += (*q - '0') * scale; }
    else whole = whole * 10 + (*q - '0');
  }
  p = s;
  out = whole + part;
  return true;
}

// False when the notification is not ours. Takes what makes sense and leaves the rest as "not given".
inline bool parsePhoneHealth(const char* title, const char* text, PhoneHealth& out) {
  const char* t = title;
  for (const char* want = "invi sa"; *want; ++want, ++t) if ((*t | 0x20) != *want) return false;
  if (*t == 'u' || *t == 'U') ++t;                                              // "Saude" and "Saúde"
  else if ((uint8_t)t[0] == 0xC3 && ((uint8_t)t[1] == 0xBA || (uint8_t)t[1] == 0x9A)) t += 2;
  else return false;
  if ((t[0] | 0x20) != 'd' || (t[1] | 0x20) != 'e' || t[2]) return false;

  out = PhoneHealth();
  static const char* const NAMES[] = {"passos", "km", "kcal", "treino"};
  const char *p = text, *end = text + strlen(text);
  for (int key = -1; p < end;) {
    double n;
    if (key >= 0 && readNumber(p, end, key == 1, n)) {
      static const double MOST[] = {200000, 300, 20000, 1440};
      if (n <= MOST[key]) {
        int32_t v = (int32_t)(n * (key == 1 ? 1000 : 1) + .5);
        (key == 0 ? out.steps : key == 1 ? out.meters : key == 2 ? out.kcal : out.workout) = v;
      }
      key = -1;
      continue;
    }
    const char* word = p;
    while (p < end && ((*p | 0x20) >= 'a' && (*p | 0x20) <= 'z')) ++p;
    if (p == word) { ++p; continue; }
    for (int i = 0; i < 4; ++i) {
      size_t n1 = strlen(NAMES[i]);
      bool same = (size_t)(p - word) == n1;
      for (size_t k = 0; same && k < n1; ++k) same = (word[k] | 0x20) == NAMES[i][k];
      if (same) key = i;
    }
  }
  return true;
}

inline float metersOf(const Profile& p, uint32_t steps, bool run) { return steps * p.height * (run ? .0065f : .00414f); }
inline float kcalOf(const Profile& p, float meters, bool run) { return meters / 1000 * p.weight * (run ? 1.03f : .73f); }

class Health {
 public:
  Profile profile;
  Motion motion = Motion::Unknown;

  const Record& record() const { return r_; }
  void restore(const Record& r) { if (r.version == Record::VERSION) r_ = r; }
  void erase() { r_ = Record(); phone_ = PhoneHealth(); }

  // The iPhone's number replaces ours, and we go on counting from there until the next one.
  const PhoneHealth& phone() const { return phone_; }
  bool fromPhone() const { return phone_.day && phone_.day == r_.day; }
  void restore(const PhoneHealth& p) { phone_ = p; }
  void hear(PhoneHealth p, uint32_t at) {
    if (!r_.day) return;                          // without a date there is no "today"
    p.day = r_.day;
    p.at = at;
    if (p.steps >= 0) { r_.steps = (uint32_t)p.steps; if (r_.runSteps > r_.steps) r_.runSteps = r_.steps; }
    else p.steps = (int32_t)r_.steps;
    phone_ = p;
  }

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

  float meters() const {
    if (fromPhone() && phone_.meters >= 0) return phone_.meters + metersOf(profile, sincePhone(), false);
    return metersOf(profile, r_.steps - r_.runSteps, false) + metersOf(profile, r_.runSteps, true);
  }
  float kcal() const {
    if (fromPhone() && phone_.kcal >= 0) return phone_.kcal + kcalOf(profile, metersOf(profile, sincePhone(), false), false);
    return kcalOf(profile, metersOf(profile, r_.steps - r_.runSteps, false), false) +
           kcalOf(profile, metersOf(profile, r_.runSteps, true), true);
  }
 private:
  uint32_t sincePhone() const { return r_.steps > (uint32_t)phone_.steps ? r_.steps - (uint32_t)phone_.steps : 0; }

  Record r_;
  PhoneHealth phone_;
  uint32_t chip_ = 0;
};

}  // namespace watch
