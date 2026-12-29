// What the watch shows and what a gesture means. No LVGL, no Arduino: the drawing (lib/watchui) and the
// hardware (src/) only follow the View decided here, and the host tests cover every transition.
//
// Navigation (design/watch-ui.html): one tap = clock, double tap = Invi, hold = screen off.
// On the Invi screen one tap talks. The side button (BOOT) talks from any screen.
#pragma once
#include <stdint.h>
#include <string.h>

#include "session.h"

namespace watch {

enum class Screen : uint8_t {
  Boot, Setup, Clock, Calm, Listening, Thinking, Speaking, Answer,
  Connecting, Offline, Charging, LowBattery, UpdateOffer, Updating, Pairing, Sleep
};

enum class Cmd : uint8_t { None, Talk, Dismiss, ThumbUp, ThumbDown, Install, Later, Retry };

// Everything the screen needs to know, written by the network task.
struct Snapshot {
  bool configured = false;   // at least one Wi-Fi network was provisioned
  bool gateway = false;      // and so were the gateway and its token
  bool wifi = false;
  bool online = false;       // the gateway accepted us
  bool denied = false;
  State session = State::Idle;
  bool speaking = false;
  bool canRate = false;      // the text is an answer, not an error: offer the thumbs
  char text[1024] = {0};     // last answer or message (UTF-8)
  uint32_t noticeSeq = 0;    // grows by one per notice
  uint8_t noticeSeverity = 0;
  char notice[256] = {0};
  bool offer = false;
  bool installing = false;   // downloading or checking a new version
  char offerVersion[VERSION_MAX] = {0};
  char offerNotes[NOTES_MAX] = {0};
  uint32_t updateDone = 0, updateTotal = 0;
  bool pairing = false;      // waiting for the iPhone (Bluetooth)
  uint32_t passkey = 0;      // six digits to type on it, once it asked
};

struct Power {
  int percent = -1;          // -1 = unknown
  bool charging = false;
};

struct View {
  Screen screen = Screen::Boot;
  bool notice = false;       // draw the notice over the screen
};

constexpr uint32_t DOUBLE_TAP_MS = 300;
constexpr uint32_t CALM_TO_CLOCK_MS = 25000;
constexpr uint32_t CLOCK_TO_SLEEP_MS = 20000;   // the design proposes 60 s; the AMOLED is the main drain
constexpr uint32_t BOOT_MS = 1500;
constexpr uint32_t CONNECTING_MS = 20000;       // after this the wait becomes "no connection"
constexpr uint32_t CHARGING_MS = 6000;
constexpr uint32_t OFFER_MS = 30000;            // untouched: ask again later, install nothing
constexpr uint32_t STATUS_MS = 6000;
constexpr int LOW_BATTERY = 8;
constexpr int SCREEN_W = 410, SCREEN_H = 502;
constexpr int THUMBS_Y = 424;                   // the answer screen: below this line are the thumbs

class App {
 public:
  Screen screen() const { return screen_; }

  // The view for this instant. Call it at every refresh, before handling gestures.
  View update(uint32_t now, const Snapshot& s, const Power& p) {
    if (!started_) { started_ = true; bootAt_ = lastAct_ = since_ = now; }
    if (tapPending_ && now - tapAt_ >= DOUBLE_TAP_MS) { tapPending_ = false; single(now, s); }

    if (s.noticeSeq != noticeSeen_) {
      noticeSeen_ = s.noticeSeq;
      noticeUntil_ = now + (s.noticeSeverity == 2 ? 12000 : 8000) + (uint32_t)strlen(s.notice) * 40;
      noticeOn_ = true;
      if (screen_ == Screen::Sleep) go(Screen::Clock, now);
      lastAct_ = now;
    }
    if (noticeOn_ && (int32_t)(now - noticeUntil_) >= 0) noticeOn_ = false;

    bool plugged = p.charging && !wasCharging_;
    bool emptied = !p.charging && p.percent >= 0 && p.percent <= LOW_BATTERY && !wasLow_;
    wasCharging_ = p.charging;
    wasLow_ = !p.charging && p.percent >= 0 && (p.percent <= LOW_BATTERY || (wasLow_ && p.percent <= LOW_BATTERY + 3));

    // What is happening wins over where the person was.
    if (s.installing) { hold(Screen::Updating, now); return view(); }
    if (screen_ == Screen::Updating) go(Screen::Clock, now);
    if (s.session == State::Recording) { hold(Screen::Listening, now); return view(); }
    if (s.session == State::Waiting) { hold(s.speaking ? Screen::Speaking : Screen::Thinking, now); return view(); }
    if (s.session == State::Showing) { hold(s.speaking ? Screen::Speaking : Screen::Answer, now); return view(); }
    if (busy(screen_)) go(Screen::Calm, now);  // the answer's time ran out
    if (s.pairing) { hold(Screen::Pairing, now); return view(); }
    if (screen_ == Screen::Pairing) go(Screen::Clock, now);

    if (screen_ == Screen::Boot) {
      if (now - bootAt_ < BOOT_MS) return view();
      go(s.configured ? Screen::Clock : Screen::Setup, now);
    }
    if (!s.configured) { if (screen_ != Screen::Sleep) go(Screen::Setup, now); }
    else if (screen_ == Screen::Setup) go(Screen::Clock, now);

    if (s.offer && !offerShown_ && idle(screen_)) { offerShown_ = true; go(Screen::UpdateOffer, now); }
    if (!s.offer) { offerShown_ = false; if (screen_ == Screen::UpdateOffer) go(Screen::Clock, now); }
    if (screen_ == Screen::UpdateOffer && now - since_ >= OFFER_MS) { pending_ = Cmd::Later; go(Screen::Clock, now); }

    if (plugged && idle(screen_)) go(Screen::Charging, now);
    else if (emptied && idle(screen_)) go(Screen::LowBattery, now);
    if (screen_ == Screen::Charging && (!p.charging || now - since_ >= CHARGING_MS)) go(Screen::Clock, now);
    if (screen_ == Screen::LowBattery && (p.charging || now - since_ >= STATUS_MS)) go(Screen::Clock, now);

    if (screen_ == Screen::Connecting) {
      if (s.online) go(Screen::Calm, now);
      else if (s.denied || now - since_ >= CONNECTING_MS) go(Screen::Offline, now);
    }
    if (screen_ == Screen::Offline) {
      if (s.online) go(Screen::Calm, now);
      else if (now - lastAct_ >= STATUS_MS) go(Screen::Clock, now);
    }
    if (screen_ == Screen::Calm && now - lastAct_ >= CALM_TO_CLOCK_MS) go(Screen::Clock, now);
    if ((screen_ == Screen::Clock || screen_ == Screen::Setup) && !noticeOn_ && now - lastAct_ >= limit()) go(Screen::Sleep, now);
    return view();
  }

  // ---- Gestures. They may leave a command to be taken with take().
  void tap(uint32_t now, int x, int y, const Snapshot& s) {
    lastAct_ = now;
    if (noticeOn_ && !busy(screen_)) { noticeOn_ = false; return; }  // the first tap closes the alert
    switch (screen_) {
      case Screen::Listening: pending_ = Cmd::Talk; return;          // "I am done talking"
      case Screen::Speaking: pending_ = Cmd::Dismiss; return;
      case Screen::Answer:
        if (s.canRate && y >= THUMBS_Y - 20) pending_ = x < SCREEN_W / 2 ? Cmd::ThumbUp : Cmd::ThumbDown;
        else pending_ = Cmd::Dismiss;
        return;
      case Screen::UpdateOffer:                                      // two buttons, never the whole screen
        if (y < THUMBS_Y - 40) return;
        pending_ = x < SCREEN_W / 2 ? Cmd::Later : Cmd::Install;
        if (pending_ == Cmd::Later) go(Screen::Clock, now);
        return;
      case Screen::Thinking: case Screen::Updating: case Screen::Boot: case Screen::Pairing: return;
      default: break;
    }
    if (tapPending_ && now - tapAt_ < DOUBLE_TAP_MS) { tapPending_ = false; openInvi(now, s); return; }
    tapPending_ = true;
    tapAt_ = now;
  }

  void hold(uint32_t now) {
    tapPending_ = false;
    if (idle(screen_)) go(Screen::Sleep, now);
  }

  // Side button: talk now, from anywhere; while talking, send.
  void button(uint32_t now, const Snapshot& s) {
    lastAct_ = now;
    tapPending_ = false;
    if (screen_ == Screen::Updating || screen_ == Screen::UpdateOffer || screen_ == Screen::Thinking ||
        screen_ == Screen::Boot || screen_ == Screen::Pairing) return;
    talk(now, s);
  }

  // Power button, short press: screen on / off.
  void powerKey(uint32_t now) {
    lastAct_ = now;
    if (screen_ == Screen::Sleep) go(Screen::Clock, now);
    else if (idle(screen_)) go(Screen::Sleep, now);
  }

  Cmd take() { Cmd c = pending_; pending_ = Cmd::None; return c; }

 private:
  static bool busy(Screen s) {
    return s == Screen::Listening || s == Screen::Thinking || s == Screen::Speaking || s == Screen::Answer;
  }
  static bool idle(Screen s) {
    return s == Screen::Clock || s == Screen::Calm || s == Screen::Sleep || s == Screen::Setup ||
           s == Screen::Offline || s == Screen::Connecting || s == Screen::Charging || s == Screen::LowBattery;
  }
  uint32_t limit() const { return screen_ == Screen::Setup ? 120000 : CLOCK_TO_SLEEP_MS; }

  void go(Screen s, uint32_t now) {
    if (s == screen_) return;
    screen_ = s;
    since_ = lastAct_ = now;
  }
  void hold(Screen s, uint32_t now) { go(s, now); lastAct_ = now; }
  View view() const { View v; v.screen = screen_; v.notice = noticeOn_; return v; }

  void openInvi(uint32_t now, const Snapshot& s) {
    if (!s.configured) { go(Screen::Setup, now); return; }
    if (s.online) { go(Screen::Calm, now); return; }
    retry(now, s);
  }

  void retry(uint32_t now, const Snapshot& s) {
    if (!s.gateway) { go(Screen::Offline, now); return; }  // nobody to call: say so at once
    pending_ = Cmd::Retry;
    go(Screen::Connecting, now);
  }

  void talk(uint32_t now, const Snapshot& s) {
    if (s.online && s.configured) pending_ = Cmd::Talk;
    else openInvi(now, s);
  }

  void single(uint32_t now, const Snapshot& s) {
    if (screen_ == Screen::Calm) talk(now, s);
    else if (screen_ == Screen::Offline) retry(now, s);
    else if (screen_ != Screen::Setup && idle(screen_)) go(Screen::Clock, now);
    else if (screen_ == Screen::Sleep) go(Screen::Clock, now);
  }

  Screen screen_ = Screen::Boot;
  Cmd pending_ = Cmd::None;
  bool started_ = false, tapPending_ = false, noticeOn_ = false, offerShown_ = false;
  bool wasCharging_ = false, wasLow_ = false;
  uint32_t bootAt_ = 0, since_ = 0, lastAct_ = 0, tapAt_ = 0, noticeUntil_ = 0, noticeSeen_ = 0;
};

// The gateway and the state machine speak English; the wrist speaks Portuguese.
inline const char* inPortuguese(const char* text) {
  static const char* const table[][2] = {
      {"timeout", "O Invi demorou demais. Tente de novo."},
      {"send failed", "A conexão caiu enquanto você falava. Tente de novo."},
      {"connection lost", "A conexão caiu. Estou reconectando."},
      {"protocol error", "Recebi algo que não entendi. Estou reconectando."},
      {"access denied", "Acesso negado: o token deste relógio não vale mais."},
      {"too many attempts, try again later", "Muitas tentativas. Tente de novo em 5 minutos."},
      {"internal error", "O gateway teve um problema. Tente de novo."},
      {"no such update", "Essa atualização não está mais disponível."},
      {"update timeout", "A atualização parou no meio. Nada foi instalado."},
      {"hash mismatch", "O arquivo veio com erro. Nada foi instalado."},
      {"bad signature", "A assinatura não confere. Nada foi instalado."},
      {"image incomplete", "O download ficou incompleto. Nada foi instalado."},
      {"image larger than announced", "O arquivo veio com erro. Nada foi instalado."},
      {"flash write failed", "Falha ao gravar. Nada foi instalado."},
      {"could not open flash", "Não há espaço para a atualização."},
      {"could not activate image", "Falha ao ativar. A versão atual continua."},
      {"download failed", "O download falhou. Nada foi instalado."},
  };
  for (const auto& row : table)
    if (!strcmp(text, row[0])) return row[1];
  return text;
}

}  // namespace watch
