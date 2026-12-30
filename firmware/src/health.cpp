#include "health.h"

#include "health_sync.h"

#include <LilyGoLib.h>
#include <Preferences.h>
#include <esp_system.h>
#include <time.h>

using namespace watch;

static const char* const SPACE = "saude";
constexpr uint32_t SAVE_MS = 5 * 60 * 1000;       // the most that a dead battery can lose
constexpr time_t TIME_IS_REAL = 1782864000;       // the same limit as main.cpp

static Health health;
static Record saved;
static PhoneHealth savedPhone;
static QueueHandle_t fromPhone;
static bool sensorOk, raiseOk, raiseOn = true, raised;
static uint32_t total, events, saveAt;

static void onSteps(uint8_t, const uint8_t* data, uint32_t size, uint64_t*, void*) {
  if (size < 4) return;
  total = (uint32_t)data[0] | (uint32_t)data[1] << 8 | (uint32_t)data[2] << 16 | (uint32_t)data[3] << 24;
  ++events;
}

static void onActivity(uint8_t, const uint8_t* data, uint32_t size, uint64_t*, void*) {
  if (size < 2) return;
  ++events;
  // Low byte: what ended. High byte: what started, from "still" in the first bit.
  if (data[0] & 0x1F) health.motion = Motion::Unknown;
  for (int i = 0; i < 5; ++i)
    if (data[1] & 1 << i) health.motion = (Motion)((int)Motion::Still + i);
}

static void onRaise(uint8_t, const uint8_t*, uint32_t, uint64_t*, void*) { raised = true; ++events; }

static void save() {
  bool phone = memcmp(&savedPhone, &health.phone(), sizeof savedPhone);
  if (!phone && !memcmp(&saved, &health.record(), sizeof saved)) return;
  Preferences p;
  if (!p.begin(SPACE, false)) return;
  if (phone && p.putBytes("iphone", &health.phone(), sizeof savedPhone) == sizeof savedPhone) savedPhone = health.phone();
  if (p.putBytes("dados", &health.record(), sizeof(Record)) == sizeof(Record)) saved = health.record();
  p.end();
}

static bool enable(uint8_t id, SensorDataParseCallback callback) {
  return instance.sensor.onResultEvent(id, callback) && instance.sensor.configure(id, 1.0f, 0);
}

void healthFromPhone(const PhoneHealth& numbers) { if (fromPhone) xQueueOverwrite(fromPhone, &numbers); }

void healthBegin() {
  fromPhone = xQueueCreate(1, sizeof(PhoneHealth));
  Preferences p;
  if (p.begin(SPACE, true)) {
    uint8_t kept[64];                          // may be longer than Record: older versions kept more at the end
    Record r;
    if (p.getBytes("dados", kept, sizeof kept) >= sizeof r) { memcpy(&r, kept, sizeof r); health.restore(r); saved = health.record(); }
    PhoneHealth heard;
    if (p.getBytesLength("iphone") == sizeof heard && p.getBytes("iphone", &heard, sizeof heard) == sizeof heard) { health.restore(heard); savedPhone = heard; }
    health.profile.height = p.getUShort("altura", health.profile.height);
    health.profile.weight = p.getUShort("peso", health.profile.weight);
    health.profile.goal = p.getUShort("meta", health.profile.goal);
    raiseOn = p.getBool("levantar", true);
    p.end();
  }
  esp_register_shutdown_handler(save);         // every restart on purpose, updates included
  if (!instance.initSensor()) return;
  sensorOk = enable(BoschSensorID::STEP_COUNTER, onSteps);          // each one is refused if the chip does not have it
  enable(BoschSensorID::ACTIVITY_RECOGNITION, onActivity);
  raiseOk = enable(BoschSensorID::WRIST_TILT_GESTURE, onRaise);
}

static int32_t today() {
  time_t at = time(nullptr);
  if (at < TIME_IS_REAL) return 0;
  struct tm t;
  localtime_r(&at, &t);
  // Days since 1970 of the local date, whatever the time zone (Howard Hinnant's civil calendar).
  int y = t.tm_year + 1900 - (t.tm_mon < 2), era = y / 400, yoe = y - era * 400;
  int doy = (153 * (t.tm_mon + (t.tm_mon > 1 ? -2 : 10)) + 2) / 5 + t.tm_mday - 1;
  return era * 146097 + yoe * 365 + yoe / 4 - yoe / 100 + doy - 719468;
}

void healthLoop(uint32_t now) {
  static uint32_t pollAt;
  if (sensorOk && (int32_t)(now - pollAt) >= 0) {   // instance.loop() reads on interrupt; this covers a lost one
    pollAt = now + 3000;
    instance.sensor.update();
  }
  health.tick(today());
  health.count(total);
  PhoneHealth heard;
  if (fromPhone && xQueueReceive(fromPhone, &heard, 0)) { health.hear(heard, (uint32_t)time(nullptr)); saveAt = now; }
  if ((int32_t)(now - saveAt) >= 0) { saveAt = now + SAVE_MS; save(); }
}

void healthSnapshot(Snapshot& out) {
  const Record& r = health.record();
  out.motionSensor = sensorOk;
  out.steps = r.steps;
}

bool healthRaised() {
  bool was = raised && raiseOn;
  raised = false;
  return was;
}

bool healthStore(const String& key, long value) {
  uint16_t* field = key == "altura" ? &health.profile.height : key == "peso" ? &health.profile.weight : key == "meta" ? &health.profile.goal : nullptr;
  long low = key == "altura" ? 100 : key == "peso" ? 25 : 500, high = key == "altura" ? 230 : key == "peso" ? 300 : 60000;
  if (key != "levantar" && (!field || value < low || value > high)) return false;
  if (key == "levantar" && value != 0 && value != 1) return false;
  Preferences p;
  if (!p.begin(SPACE, false)) return false;
  bool ok = field ? p.putUShort(key.c_str(), (uint16_t)value) == 2 : p.putBool("levantar", value) == 1;
  p.end();
  if (ok && field) *field = (uint16_t)value;
  if (ok && !field) raiseOn = value;
  return ok;
}

void healthErase() {
  health.erase();
  Preferences p;
  if (p.begin(SPACE, false)) { p.clear(); p.end(); }
  saved = health.record();
  savedPhone = health.phone();
}

void healthReport(Print& out) {
  const Record& r = health.record();
  static const char* const MOTION[] = {"nenhum", "parado", "andando", "correndo", "pedalando", "carro"};
  out.printf("sensor_movimento=%s\npassos=%u\nmetros=%u\nkcal=%u\naltura=%u\npeso=%u\nmeta=%u\nlevantar=%s\n",
             sensorOk ? "sim" : "nao", (unsigned)r.steps, (unsigned)health.meters(), (unsigned)health.kcal(),
             health.profile.height, health.profile.weight, health.profile.goal, !raiseOk ? "indisponivel" : raiseOn ? "sim" : "nao");
  bool phone = health.fromPhone();
  out.printf("saude_iphone=%u\ntreino=%d\n", phone ? (unsigned)health.phone().at : 0, phone ? (int)health.phone().workout : -1);
  out.print("semana=");
  for (int i = 5; i >= 0; --i) out.printf("%u,", (unsigned)r.before[i]);
  out.printf("%u\nmovimento=%s\neventos_sensor=%u\n", (unsigned)r.steps, MOTION[(int)health.motion], (unsigned)events);
}

void healthSensors(Print& out) {
  if (!sensorOk) return;
  BoschSensorInfo info = instance.sensor.getSensorInfo();
  for (uint8_t id : info.getAvailableSensors()) out.printf("sensor %u %s\n", id, BoschSensorInfo::getSensorName(id));
}
