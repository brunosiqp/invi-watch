// Invi Watch on the LILYGO T-Watch Ultra.
//
//   this file      screen, touch, buttons, battery, vibration (Arduino loop, core 1). It owns the I2C
//                  bus and LVGL: nothing else may touch them.
//   net.cpp        Wi-Fi, gateway, updates (own task, core 0)
//   audio.cpp      microphone and speaker
//   health.cpp     steps and "raise to look"
//   diary.cpp      battery and use every few minutes, kept in flash
//   picture.cpp    the person's own pictures for the idle screen
//   animation.cpp  their animations, played when a picture is touched
//   sound.cpp      and their sound, played with the animation
//   ble.cpp        Bluetooth pairing with the iPhone and its notifications
//   settings.cpp   what is stored in flash, and the USB console
//   lib/watchproto protocol, conversation, updates and navigation, with host tests
//   lib/watchui    the drawing, also rendered on a PC by tools/render_screens.py
#include <Arduino.h>
#include <LV_Helper.h>
#include <LilyGoLib.h>
#include <SPI.h>
#include <app.h>
#include <sys/time.h>
#include <watchui.h>

#include "animation.h"
#include "audio.h"
#include "ble.h"
#include "device.h"
#include "diary.h"
#include "health.h"
#include "net.h"
#include "picture.h"
#include "settings.h"
#include "sound.h"

using namespace watch;

constexpr uint8_t BRIGHTNESS = 170;
constexpr uint32_t HOLD_MS = 650;
constexpr int SLIP_PX = 45;          // a finger that moved more than this was not a tap
constexpr int SWIPE_PX = 80;
constexpr time_t TIME_IS_REAL = 1782864000;  // 2026-07-01: anything earlier is an unset clock

static App app;
static View view;
static uint32_t loopAt;   // the instant of this turn of the loop: every gesture must use it
static Snapshot snap;
static Power power;
static int pretendPercent;  // a test over the cable, for two minutes: 0 = the real battery
static uint32_t pretendUntil, powerNext;
static lv_indev_t* touch;
static bool bootPressed, powerPressed, onCable, screenOn = true;
static Presses presses;

static void onEvent(const DeviceEvent& e, void*) {
  if (e.type == BUTTON_EVENT && e.payload.button.event == BUTTON_EVENT_CLICK) { bootPressed = true; ++presses.side; }
  if (e.type == POWER_EVENT && e.payload.pmu == PMU_EVENT_KEY_CLICKED) { powerPressed = true; ++presses.power; }
}

static void vibrate(uint8_t effect) {  // DRV2605 library: 1 strong click, 7 soft bump, 14 strong buzz, 47 long buzz
  instance.setHapticEffects(effect);
  instance.vibrator();
}

static void readTouch(uint32_t now) {
  static bool down, held;
  static uint32_t since;
  static lv_point_t start, last;
  if (!touch) return;
  bool pressed = lv_indev_get_state(touch) == LV_INDEV_STATE_PRESSED;
  if (pressed) lv_indev_get_point(touch, &last);
  if (pressed && !down) { start = last; since = now; held = false; ++presses.touch; }
  bool still = abs(last.x - start.x) < SLIP_PX && abs(last.y - start.y) < SLIP_PX;
  if (pressed && down && !held && still && now - since >= HOLD_MS) {
    held = true;
    app.hold(now);
  }
  if (!pressed && down && !held && still) app.tap(now, start.x, start.y, snap);
  int dx = last.x - start.x, dy = last.y - start.y;
  if (!pressed && down && !held && abs(dx) >= SWIPE_PX && abs(dx) > abs(dy)) app.swipe(now);
  else if (!pressed && down && !held && abs(dy) >= SWIPE_PX && abs(dy) > abs(dx)) app.swipeAway(now);
  down = pressed;
}

static void readPower(uint32_t now) {
  static bool lit;
  bool woke = screenOn && !lit;      // shows a fresh number, and the right colour
  lit = screenOn;
  if (!woke && (int32_t)(now - powerNext) < 0) return;
  powerNext = now + (screenOn ? 5000 : 30000);
  float percent = instance.getBatteryPercent();
  power.percent = percent >= 0 && percent <= 100 ? (int)percent : -1;
  power.charging = instance.isCharging();
  onCable = instance.isAdapterConnected();
  if ((int32_t)(now - pretendUntil) >= 0) pretendPercent = 0;
  if (pretendPercent) { power.percent = pretendPercent; power.charging = false; }
}

// The RTC keeps the hour while the watch is off; the network corrects it when there is one.
static void clockFromRtc() {
  setenv("TZ", "<-03>3", 1);
  tzset();
  struct tm t = {};
  instance.rtc.getDateTime(&t);
  t.tm_isdst = 0;
  time_t at = mktime(&t);
  if (at < TIME_IS_REAL) return;
  timeval tv = {at, 0};
  settimeofday(&tv, nullptr);
}

// The longest time each part of the loop held the screen. Shown by "info": a frozen watch explains itself.
static Stall stalls[6] = {{"aparelho", 0}, {"console", 0}, {"bluetooth", 0}, {"movimento", 0}, {"gestos", 0}, {"tela", 0}};
static uint32_t markAt;
static void mark(int part) {
  uint32_t now = millis();
  if (now - markAt > stalls[part].ms) stalls[part].ms = now - markAt;
  markAt = now;
}
const Stall* deviceStalls() { return stalls; }

const Power& devicePower() { return power; }
bool deviceOnCable() { return onCable; }
const Presses& devicePresses() { return presses; }
void deviceVibrate() { vibrate(47); }

const char* deviceScreen() {
  static const char* const NAMES[] = {"iniciando", "configurar", "relogio", "invi", "ouvindo", "pensando", "falando", "resposta",
                                      "conectando", "sem_conexao", "carregando", "bateria_baixa", "atualizacao", "atualizando",
                                      "pareando", "apagada", "imagem"};
  static_assert(sizeof NAMES / sizeof *NAMES == (size_t)Screen::Picture + 1, "one name per screen");
  return NAMES[(size_t)view.screen];
}

bool deviceGesture(const String& name) {
  uint32_t now = loopAt;
  int x, y;
  if (sscanf(name.c_str(), "toque %d %d", &x, &y) == 2) app.tap(now, x, y, snap);
  else if (sscanf(name.c_str(), "bateria %d", &x) == 1 && x >= 0 && x <= 100) {
    pretendPercent = x;
    pretendUntil = now + 120000;
    powerNext = now;
  }
  else if (name == "lateral") app.swipe(now);
  else if (name == "baixo") app.swipeAway(now);
  else if (name == "segurar") app.hold(now);
  else if (name == "lado") bootPressed = true;
  else if (name == "liga") powerPressed = true;
  else return false;
  return true;
}

bool deviceSetClock(time_t utc) {
  if (utc < TIME_IS_REAL) return false;
  timeval tv = {utc, 0};
  settimeofday(&tv, nullptr);
  struct tm t;
  localtime_r(&utc, &t);
  instance.rtc.setDateTime(t);
  return true;
}

static UiClock readClock(uint32_t now) {
  static uint32_t saveAt;
  time_t at = time(nullptr);
  UiClock c = {};
  if (at < TIME_IS_REAL) return c;
  struct tm t;
  localtime_r(&at, &t);
  if (snap.wifi && (int32_t)(now - saveAt) >= 0) {
    instance.rtc.setDateTime(t);
    saveAt = now + (saveAt ? 6 * 3600 * 1000 : 60000);  // once soon after connecting, then rarely
  }
  c = {true, t.tm_hour, t.tm_min, t.tm_sec, t.tm_mday, t.tm_mon, t.tm_wday};
  return c;
}

// Each picture has its animation. True = it has the screen now, and nothing else may be drawn.
static bool animate(uint32_t now) {
  static uint32_t played;
  static bool before;
  static PictureSlot shown;
  PictureSlot slot = view.low && pictureOn(PICTURE_LOW) ? PICTURE_LOW : PICTURE_USUAL;   // the same choice as uiUpdate
  bool there = view.screen == Screen::Picture && !view.notice && slot == shown;
  shown = slot;                                                    // the battery changed the picture: that stops it
  if (view.plays != played) { played = view.plays; if (there) { animationStart(slot, now); soundPlay(); } }
  if (!there) { animationStop(); soundStop(); }
  bool playing = animationTurn(now);
  if (before && !playing) lv_obj_invalidate(lv_screen_active());   // back to the still picture, with the hour
  return before = playing;
}

static void screenPower(bool on) {
  if (on == screenOn) return;
  screenOn = on;
  if (on) {
    setCpuFrequencyMhz(240);
    instance.wakeupDisplay();
    delay(120);                      // the panel needs this after leaving sleep
    lv_obj_invalidate(lv_screen_active());
    lv_refr_now(nullptr);
    instance.setBrightness(BRIGHTNESS);
  } else {
    lv_refr_now(nullptr);
    instance.setBrightness(0);
    instance.sleepDisplay();
    setCpuFrequencyMhz(80);          // the lowest the Wi-Fi accepts
  }
}

void deviceShowColors() {
  screenPower(true);
  lv_obj_t* sheet = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(sheet);
  lv_obj_set_size(sheet, SCREEN_W, SCREEN_H);
  lv_obj_set_style_bg_opa(sheet, LV_OPA_COVER, 0);
  for (uint32_t color : {0xFF0000u, 0x00FF00u, 0x0000FFu, 0xFFFFFFu, 0x000000u}) {
    lv_obj_set_style_bg_color(sheet, lv_color_hex(color), 0);
    lv_refr_now(nullptr);
    delay(800);
  }
  lv_obj_delete(sheet);
}

// What the wrist should feel. One place, so nothing vibrates twice for the same event.
static void feel(Screen screen) {
  static Screen before = Screen::Boot;
  static uint32_t notice;
  if (snap.noticeSeq != notice) {
    notice = snap.noticeSeq;
    if (snap.noticeSeverity == 1) vibrate(14);
    if (snap.noticeSeverity == 2) vibrate(47);
  } else if (screen != before) {
    if (screen == Screen::Listening) vibrate(1);
    if (screen == Screen::Thinking) vibrate(7);
    if (screen == Screen::UpdateOffer) vibrate(14);
  }
  before = screen;
}

// begin() powers every part of the board, and skipping its start leaves it on: the GPS alone searches for satellites all day.
static void cutUnused() {
  for (PowerCtrlChannel part : {POWER_GPS, POWER_RADIO, POWER_NFC, POWER_SD_CARD}) instance.powerControl(part, false);
  SPI.end();                         // only those parts use this bus; the screen has its own
  const uint8_t pins[] = {NFC_CS, LORA_CS, LORA_RST, SD_CS, GPS_TX, GPS_RX};
  for (uint8_t pin : pins) pinMode(pin, INPUT);   // a high pin would keep feeding them
}

bool deviceUnusedOff() {               // asked to the power chip itself
  for (auto part : {AXP2101Channel::CH_BLDO1, AXP2101Channel::CH_ALDO3, AXP2101Channel::CH_DLDO1, AXP2101Channel::CH_ALDO1})
    if (instance.pmic.getChannel()->isEnabled(part)) return false;
  return true;
}

void setup() {
  Serial.setRxBufferSize(4096);      // a pinned certificate arrives as one long line
  Serial.setTxBufferSize(4096);      // the default 256 bytes lose text in the longer answers
  Serial.begin(115200);
  settingsLoad();

  LilyGoDeviceInitOptions o = instance.getDefaultInitOptions();
  o.initFatfs = o.initNfc = o.initGps = o.initRadio = o.initSd = o.initSensor = false;  // unused here: saves battery; the motion chip starts in healthBegin()
  instance.begin(o);
  cutUnused();
  beginLvglHelper(instance);
  for (lv_indev_t* i = lv_indev_get_next(nullptr); i; i = lv_indev_get_next(i))
    if (lv_indev_get_type(i) == LV_INDEV_TYPE_POINTER) touch = i;
  instance.onEvent(BUTTON_EVENT, onEvent);
  instance.onEvent(POWER_EVENT, onEvent);
  clockFromRtc();

  uiBegin();
  uiPictures(pictureLoad(PICTURE_USUAL), pictureLoad(PICTURE_LOW));
  animationBegin();
  soundBegin();
  uiUpdate(View(), snap, power, UiClock(), millis(), 0, FIRMWARE_VERSION);
  lv_refr_now(nullptr);
  instance.setBrightness(BRIGHTNESS);
  healthBegin();
  diaryBegin();

  audioBegin();
  netBegin();
  bleBegin();
}

void loop() {
  uint32_t now = loopAt = markAt = millis();
  instance.loop();
  mark(0);
  consoleLoop();
  mark(1);
  readPower(now);
  netSnapshot(snap);
  mark(0);
  bleLoop(now);
  bleSnapshot(snap);
  mark(2);
  healthLoop(now);
  mark(3);
  healthSnapshot(snap);
  snap.picture = pictureOn(PICTURE_USUAL);
  presses.notices = snap.noticeSeq;

  view = app.update(now, snap, power);
  readTouch(now);
  if (bootPressed) { bootPressed = false; app.button(now, snap); }
  if (powerPressed) { powerPressed = false; app.powerKey(now); }
  if (healthRaised()) { ++presses.raises; app.raise(now); }
  netCommand(app.take());
  mark(4);

  if (view.screen != Screen::Sleep) screenPower(true);
  feel(view.screen);
  bool playing = animate(now);
  if (!playing) uiUpdate(view, snap, power, readClock(now), now, audioLevel(), FIRMWARE_VERSION);
  lv_timer_handler();
  if (view.screen == Screen::Sleep) screenPower(false);
  diaryLoop(now, snap, screenOn, onCable);
  mark(5);
  delay(playing ? 1 : screenOn ? 5 : 40);
}
