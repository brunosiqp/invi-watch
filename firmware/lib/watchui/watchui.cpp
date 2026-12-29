#include "watchui.h"

#include <lvgl.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

using watch::Screen;

LV_FONT_DECLARE(ui_font_clock);
LV_FONT_DECLARE(ui_font_title);
LV_FONT_DECLARE(ui_font_mono);
LV_FONT_DECLARE(ui_font_body);
LV_FONT_DECLARE(ui_font_icons);

#define ICON_UP "\xEF\x85\xA4"    // U+F164
#define ICON_DOWN "\xEF\x85\xA5"  // U+F165
#define ICON_BOLT "\xEF\x83\xA7"  // U+F0E7
#define ICON_WIFI "\xEF\x87\xAB"  // U+F1EB

namespace {

constexpr int W = watch::SCREEN_W, H = watch::SCREEN_H, CX = W / 2;
// The green of `color a` in the Windows console, and lighter and darker steps of it.
// With little battery the same four steps are red. The person's picture is never recoloured:
// it may have a red version of its own.
struct Palette { lv_color_t main, pale, dim, faint; };
const Palette GREENS = {LV_COLOR_MAKE(22, 198, 12), LV_COLOR_MAKE(150, 240, 140), LV_COLOR_MAKE(17, 140, 10), LV_COLOR_MAKE(8, 62, 5)},
              REDS = {LV_COLOR_MAKE(255, 48, 32), LV_COLOR_MAKE(255, 176, 166), LV_COLOR_MAKE(186, 34, 24), LV_COLOR_MAKE(78, 12, 8)};
Palette ink = GREENS;
bool low = false;

// ---- The core: two geodesic spheres and two orbiting rings, drawn as plain lines.
struct Vec { float x, y, z; };
constexpr int OUTER = 42, INNER = 12;
Vec nodes[OUTER];
uint8_t outerEdge[120][2], innerEdge[30][2];
int outerEdges = 0, innerEdges = 0;
struct { float angle, scale, glow; int cy; } core = {0, 1, .6f, 200};
uint32_t lastFrame = 0;

Vec unit(Vec v) {
  float l = sqrtf(v.x * v.x + v.y * v.y + v.z * v.z);
  return {v.x / l, v.y / l, v.z / l};
}

float dist2(const Vec& a, const Vec& b) {
  float x = a.x - b.x, y = a.y - b.y, z = a.z - b.z;
  return x * x + y * y + z * z;
}

void buildCore() {
  const float t = 1.618034f;
  const Vec ico[INNER] = {{-1, t, 0}, {1, t, 0}, {-1, -t, 0}, {1, -t, 0}, {0, -1, t}, {0, 1, t},
                          {0, -1, -t}, {0, 1, -t}, {t, 0, -1}, {t, 0, 1}, {-t, 0, -1}, {-t, 0, 1}};
  int n = 0;
  for (const Vec& v : ico) nodes[n++] = unit(v);
  for (int a = 0; a < INNER; ++a)
    for (int b = a + 1; b < INNER; ++b)
      if (dist2(nodes[a], nodes[b]) < 1.2f && innerEdges < 30) {
        innerEdge[innerEdges][0] = (uint8_t)a; innerEdge[innerEdges++][1] = (uint8_t)b;
        nodes[n++] = unit({nodes[a].x + nodes[b].x, nodes[a].y + nodes[b].y, nodes[a].z + nodes[b].z});
      }
  for (int a = 0; a < OUTER; ++a)
    for (int b = a + 1; b < OUTER; ++b)
      if (dist2(nodes[a], nodes[b]) < 0.42f && outerEdges < 120) {
        outerEdge[outerEdges][0] = (uint8_t)a; outerEdge[outerEdges++][1] = (uint8_t)b;
      }
}

struct Projected { float x, y, z; };
Projected project(const Vec& v, float angle, float radius, int cx, int cy) {
  float c = cosf(angle), s = sinf(angle);
  float x = v.x * c + v.z * s, z = v.z * c - v.x * s;
  const float tc = .940f, ts = .342f;  // leaning 20 degrees
  float y = v.y * tc - z * ts;
  z = v.y * ts + z * tc;
  float p = 3.2f / (3.2f - z);
  return {cx + x * radius * p, cy + y * radius * p, z};
}

void drawCore(lv_event_t* e) {
  lv_layer_t* layer = lv_event_get_layer(e);
  lv_area_t area;
  lv_obj_get_coords((lv_obj_t*)lv_event_get_target(e), &area);
  int cx = (area.x1 + area.x2) / 2, cy = (area.y1 + area.y2) / 2;
  lv_draw_line_dsc_t line;
  lv_draw_line_dsc_init(&line);
  line.color = ink.main;
  auto edges = [&](const uint8_t (*edge)[2], int count, int points, float angle, float radius, int width, float glow) {
    Projected p[OUTER];
    for (int i = 0; i < points; ++i) p[i] = project(nodes[i], angle, radius, cx, cy);
    line.width = width;
    for (int i = 0; i < count; ++i) {
      const Projected &a = p[edge[i][0]], &b = p[edge[i][1]];
      float depth = (a.z + b.z) * .25f + .5f;  // 0 far, 1 near
      line.p1.x = (lv_value_precise_t)a.x; line.p1.y = (lv_value_precise_t)a.y;
      line.p2.x = (lv_value_precise_t)b.x; line.p2.y = (lv_value_precise_t)b.y;
      line.opa = (lv_opa_t)LV_CLAMP(12, (int)((30 + 210 * depth * depth) * glow), 255);
      lv_draw_line(layer, &line);
    }
  };
  edges(outerEdge, outerEdges, OUTER, core.angle, 92 * core.scale, 1, core.glow);
  edges(innerEdge, innerEdges, INNER, -core.angle * 1.7f, 44 * core.scale, 2, core.glow);
  line.width = 2;
  for (int ring = 0; ring < 2; ++ring) {
    float lean = ring ? 1.15f : -.8f, spin = core.angle * (ring ? 1.3f : -1.f), r = ring ? 1.28f : 1.18f;
    Projected before = {0, 0, 0};
    for (int i = 0; i <= 36; ++i) {
      float a = i * .174533f, x = cosf(a) * r, y = sinf(a) * r * cosf(lean), z = sinf(a) * r * sinf(lean);
      Projected now = project({x, y, z}, spin, 92 * core.scale, cx, cy);
      if (i) {
        line.p1.x = (lv_value_precise_t)before.x; line.p1.y = (lv_value_precise_t)before.y;
        line.p2.x = (lv_value_precise_t)now.x; line.p2.y = (lv_value_precise_t)now.y;
        line.opa = (lv_opa_t)LV_CLAMP(10, (int)((70 + 60 * now.z) * core.glow), 255);
        lv_draw_line(layer, &line);
      }
      before = now;
    }
  }
}

// ---- Widgets of the current screen. Rebuilt when the screen changes, then only updated.
lv_obj_t *root, *coreObj, *arc, *title, *big, *body, *hint, *foot, *bar, *noticeBox, *noticeText;
Screen shown = Screen::Sleep;
bool built = false;
int variant = 0;  // the same screen with other buttons
lv_image_dsc_t picture = {}, pictureLow = {};  // data == nullptr: there is none
uint32_t since = 0;

void setText(lv_obj_t* label, const char* text) {  // LVGL redraws on every set: skip when equal
  if (label && strcmp(lv_label_get_text(label), text)) lv_label_set_text(label, text);
}

lv_obj_t* label(const lv_font_t* font, lv_color_t color, int y, const char* text, int width = 370) {
  lv_obj_t* l = lv_label_create(root);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, color, 0);
  lv_obj_set_style_text_align(l, LV_TEXT_ALIGN_CENTER, 0);
  lv_obj_set_width(l, width);
  lv_obj_set_pos(l, (W - width) / 2, y);
  lv_label_set_text(l, text);
  return l;
}

void makeCore(int cy) {
  coreObj = lv_obj_create(root);
  lv_obj_remove_style_all(coreObj);
  lv_obj_set_size(coreObj, 330, 270);
  lv_obj_set_pos(coreObj, (W - 330) / 2, cy - 135);
  lv_obj_add_event_cb(coreObj, drawCore, LV_EVENT_DRAW_MAIN, nullptr);
}

void makeBar(int y, int height) {
  bar = lv_bar_create(root);
  lv_obj_set_size(bar, 306, height);
  lv_obj_set_pos(bar, 52, y);
  lv_bar_set_range(bar, 0, 1000);
  lv_obj_set_style_bg_color(bar, ink.faint, LV_PART_MAIN);
  lv_obj_set_style_bg_opa(bar, LV_OPA_COVER, LV_PART_MAIN);
  lv_obj_set_style_bg_color(bar, ink.main, LV_PART_INDICATOR);
}

void makeArc(int size, int cy, int width) {
  arc = lv_arc_create(root);
  lv_obj_set_size(arc, size, size);
  lv_obj_set_pos(arc, (W - size) / 2, cy - size / 2);
  lv_arc_set_rotation(arc, 270);
  lv_arc_set_bg_angles(arc, 0, 360);
  lv_arc_set_range(arc, 0, 600);
  lv_obj_remove_style(arc, nullptr, LV_PART_KNOB);
  lv_obj_set_style_arc_width(arc, width, LV_PART_MAIN);
  lv_obj_set_style_arc_width(arc, width, LV_PART_INDICATOR);
  lv_obj_set_style_arc_color(arc, ink.faint, LV_PART_MAIN);
  lv_obj_set_style_arc_color(arc, ink.main, LV_PART_INDICATOR);
  lv_obj_set_style_arc_rounded(arc, true, LV_PART_INDICATOR);
}

void button(int x, const char* text, const lv_font_t* font, bool strong) {
  lv_obj_t* b = lv_obj_create(root);
  lv_obj_remove_style_all(b);
  lv_obj_set_size(b, 166, 72);
  lv_obj_set_pos(b, x, watch::THUMBS_Y - 8);
  lv_obj_set_style_radius(b, 36, 0);
  lv_obj_set_style_border_width(b, 2, 0);
  lv_obj_set_style_border_color(b, strong ? ink.main : ink.dim, 0);
  if (strong) { lv_obj_set_style_bg_color(b, ink.faint, 0); lv_obj_set_style_bg_opa(b, LV_OPA_COVER, 0); }
  lv_obj_t* l = lv_label_create(b);
  lv_obj_set_style_text_font(l, font, 0);
  lv_obj_set_style_text_color(l, strong ? ink.pale : ink.main, 0);
  lv_label_set_text(l, text);
  lv_obj_center(l);
}

// Where we are among the two pages: the picture and the clock.
void makePages(int here) {
  if (!picture.data) return;
  for (int i = 0; i < 2; ++i) {
    lv_obj_t* dot = lv_obj_create(root);
    lv_obj_remove_style_all(dot);
    lv_obj_set_size(dot, i == here ? 22 : 7, 7);
    lv_obj_set_pos(dot, CX - 18 + i * 14 + (i > here ? 15 : 0), 487);
    lv_obj_set_style_radius(dot, 4, 0);
    lv_obj_set_style_bg_opa(dot, LV_OPA_COVER, 0);
    lv_obj_set_style_bg_color(dot, i == here ? ink.main : ink.dim, 0);
  }
}

void build(Screen s) {
  lv_obj_clean(root);
  coreObj = arc = title = big = body = hint = foot = bar = nullptr;
  switch (s) {
    case Screen::Sleep: break;
    case Screen::Boot:
      title = label(&ui_font_title, ink.main, 210, "INVI");
      hint = label(&ui_font_mono, ink.dim, 268, "iniciando");
      foot = label(&ui_font_mono, ink.faint, 440, "");
      break;
    case Screen::Setup:
      title = label(&ui_font_title, ink.main, 96, "INVI");
      body = label(&ui_font_body, ink.pale, 164, "Este relógio ainda não foi configurado.\n\nLigue o cabo USB no computador e rode o programa de configuração.", 340);
      foot = label(&ui_font_mono, ink.dim, 432, "");
      break;
    case Screen::Picture:
      lv_image_set_src(lv_image_create(root), low ? &pictureLow : &picture);
      big = label(&ui_font_title, ink.main, 18, "", 170);
      lv_obj_set_style_bg_color(big, lv_color_black(), 0);   // the hour stays readable over any picture
      lv_obj_set_style_bg_opa(big, LV_OPA_COVER, 0);
      makePages(0);
      break;
    case Screen::Clock:
      makeArc(384, 251, 3);
      big = label(&ui_font_clock, ink.main, 168, "", 400);
      body = label(&ui_font_mono, ink.main, 300, "");
      hint = label(&ui_font_mono, ink.dim, 336, "");
      makePages(1);
      break;
    case Screen::Calm:
      makeCore(225);
      title = label(&ui_font_mono, ink.main, 44, "INVI");
      hint = label(&ui_font_mono, ink.main, 414, "toque para falar");
      break;
    case Screen::Listening:
      makeCore(225);
      title = label(&ui_font_title, ink.main, 36, "OUVINDO");
      hint = label(&ui_font_mono, ink.dim, 402, "toque de novo\nquando terminar");
      break;
    case Screen::Thinking:
      makeCore(225);
      title = label(&ui_font_title, ink.main, 36, "PENSANDO");
      hint = label(&ui_font_mono, ink.dim, 414, "");
      break;
    case Screen::Speaking:
    case Screen::Answer:
      title = label(&ui_font_mono, s == Screen::Speaking ? ink.main : ink.dim, 18, s == Screen::Speaking ? "FALANDO" : "INVI");
      body = label(&ui_font_body, ink.pale, 48, "", 366);
      lv_label_set_long_mode(body, LV_LABEL_LONG_MODE_DOTS);
      lv_obj_set_height(body, 364);  // 11 lines: the longest answer (240 characters) fits
      if (s == Screen::Speaking) hint = label(&ui_font_mono, ink.dim, 446, "toque para parar");
      break;
    case Screen::Connecting:
    case Screen::Offline:
      big = label(&ui_font_icons, s == Screen::Offline ? ink.dim : ink.main, 118, ICON_WIFI);
      title = label(&ui_font_title, ink.main, 190, s == Screen::Offline ? "SEM CONEXÃO" : "CONECTANDO");
      body = label(&ui_font_body, ink.pale, 252, "", 350);
      if (s == Screen::Offline) foot = label(&ui_font_mono, ink.dim, 432, "toque: tentar já");
      break;
    case Screen::Charging:
    case Screen::LowBattery:
      makeArc(230, 220, 12);
      big = label(&ui_font_title, ink.pale, 198, "");
      hint = label(&ui_font_icons, ink.main, 132, s == Screen::Charging ? ICON_BOLT : "");
      title = label(&ui_font_title, ink.main, 362, s == Screen::Charging ? "CARREGANDO" : "BATERIA BAIXA");
      if (s == Screen::LowBattery) foot = label(&ui_font_mono, ink.dim, 418, "conecte o carregador");
      break;
    case Screen::UpdateOffer:
      title = label(&ui_font_title, ink.main, 56, "ATUALIZAÇÃO");
      hint = label(&ui_font_mono, ink.dim, 108, "");
      body = label(&ui_font_body, ink.pale, 156, "", 346);
      lv_label_set_long_mode(body, LV_LABEL_LONG_MODE_DOTS);
      lv_obj_set_height(body, 196);
      foot = label(&ui_font_mono, ink.main, 366, "Instalar agora?");
      button(32, "Depois", &ui_font_body, false);
      button(212, "Instalar", &ui_font_body, true);
      break;
    case Screen::Pairing:
      title = label(&ui_font_title, ink.main, 56, "BLUETOOTH");
      big = label(&ui_font_clock, ink.pale, 146, "", 400);
      lv_obj_set_style_text_line_space(big, 18, 0);
      body = label(&ui_font_body, ink.pale, 170, "", 346);
      hint = label(&ui_font_mono, ink.main, 366, "");
      break;
    case Screen::Updating:
      title = label(&ui_font_title, ink.main, 130, "ATUALIZANDO");
      hint = label(&ui_font_mono, ink.main, 206, "");
      makeBar(246, 14);
      foot = label(&ui_font_mono, ink.dim, 296, "não desligue o relógio\ne deixe o iPhone por perto");
      break;
  }
}

// 12345 -> "12.345"
void number(char* out, size_t size, uint32_t n) {
  if (n < 1000) snprintf(out, size, "%u", (unsigned)n);
  else snprintf(out, size, "%u.%03u", (unsigned)(n / 1000), (unsigned)(n % 1000));
}

void arcTo(int value) { if (arc && lv_arc_get_value(arc) != value) lv_arc_set_value(arc, value); }

}  // namespace

void uiBegin() {
  buildCore();
  root = lv_screen_active();
  lv_obj_set_style_bg_color(root, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(root, LV_OPA_COVER, 0);
  lv_obj_set_scrollbar_mode(root, LV_SCROLLBAR_MODE_OFF);
  lv_obj_set_scroll_dir(root, LV_DIR_NONE);

  noticeBox = lv_obj_create(lv_layer_top());
  lv_obj_remove_style_all(noticeBox);
  lv_obj_set_width(noticeBox, W);
  lv_obj_set_height(noticeBox, LV_SIZE_CONTENT);
  lv_obj_set_style_max_height(noticeBox, 300, 0);
  lv_obj_set_style_bg_color(noticeBox, lv_color_black(), 0);
  lv_obj_set_style_bg_opa(noticeBox, LV_OPA_COVER, 0);
  lv_obj_set_style_border_color(noticeBox, ink.main, 0);
  lv_obj_set_style_border_width(noticeBox, 2, 0);
  lv_obj_set_style_border_side(noticeBox, LV_BORDER_SIDE_BOTTOM, 0);
  lv_obj_set_style_pad_hor(noticeBox, 34, 0);
  lv_obj_set_style_pad_ver(noticeBox, 32, 0);
  noticeText = lv_label_create(noticeBox);
  lv_obj_set_width(noticeText, W - 68);
  lv_obj_set_style_text_font(noticeText, &ui_font_body, 0);
  lv_obj_set_style_text_color(noticeText, ink.main, 0);
  lv_label_set_text(noticeText, "");
  lv_obj_set_style_opa(noticeBox, LV_OPA_TRANSP, 0);
}

void uiPictures(const uint16_t* pixels, const uint16_t* whenLow) {
  picture.header.magic = LV_IMAGE_HEADER_MAGIC;
  picture.header.cf = LV_COLOR_FORMAT_RGB565;
  picture.header.w = W;
  picture.header.h = H;
  picture.header.stride = W * 2;
  picture.data_size = W * H * 2;
  pictureLow = picture;
  picture.data = (const uint8_t*)pixels;
  pictureLow.data = (const uint8_t*)whenLow;
  built = false;
}

void uiUpdate(const watch::View& view, const watch::Snapshot& snap, const watch::Power& power,
              const UiClock& clock, uint32_t now, float level, const char* fw) {
  static const char* const MONTHS[] = {"JAN", "FEV", "MAR", "ABR", "MAI", "JUN", "JUL", "AGO", "SET", "OUT", "NOV", "DEZ"};
  static const char* const DAYS[] = {"DOM", "SEG", "TER", "QUA", "QUI", "SEX", "SÁB"};
  char t[320], n[24];
  bool red = view.low && (view.screen != Screen::Picture || pictureLow.data);
  if (red != low) {
    low = red;
    ink = low ? REDS : GREENS;
    lv_obj_set_style_border_color(noticeBox, ink.main, 0);
    lv_obj_set_style_text_color(noticeText, ink.main, 0);
    built = false;
  }
  int wanted = view.screen == Screen::Answer ? snap.canRate : 0;
  if (!built || view.screen != shown || wanted != variant) {
    variant = wanted;
    build(view.screen);
    if (view.screen == Screen::Answer && variant) {
      button(32, ICON_UP, &ui_font_icons, false);
      button(212, ICON_DOWN, &ui_font_icons, false);
    }
    shown = view.screen; built = true; since = now;
  }

  switch (shown) {
    case Screen::Boot:
      snprintf(t, sizeof t, "v%s", fw);
      setText(foot, t);
      break;
    case Screen::Setup:
      snprintf(t, sizeof t, "v%s", fw);
      setText(foot, t);
      break;
    case Screen::Picture:
    case Screen::Clock:
      if (clock.valid) {
        snprintf(t, sizeof t, "%02d:%02d", clock.hour % 24, clock.minute % 60);
        setText(big, t);
        snprintf(t, sizeof t, "%s · %02d %s", DAYS[clock.weekday % 7], clock.day, MONTHS[clock.month % 12]);
        setText(body, t);
        arcTo((clock.second % 60) * 10);
      } else {
        setText(big, "--:--");
        setText(body, "acertando a hora");
        arcTo(0);
      }
      if (power.percent >= 0) snprintf(t, sizeof t, "%s%d%%", snap.online ? "• " : "", power.percent);
      else snprintf(t, sizeof t, "%s", snap.online ? "•" : "");
      if (snap.motionSensor) {
        number(n, sizeof n, snap.steps);
        snprintf(t + strlen(t), sizeof t - strlen(t), "\n%s passos", n);
      }
      setText(hint, t);
      break;
    case Screen::Thinking: {
      uint32_t secs = (now - since) / 1000;
      if (secs < 4) setText(hint, "consultando");
      else { snprintf(t, sizeof t, "consultando · %us", (unsigned)secs); setText(hint, t); }
      break;
    }
    case Screen::Speaking:
    case Screen::Answer:
      setText(body, watch::inPortuguese(snap.text));
      break;
    case Screen::Connecting:
      setText(body, snap.wifi ? "Wi-Fi ok. Falando com o gateway…" : "Procurando o Wi-Fi…");
      break;
    case Screen::Offline:
      setText(foot, snap.gateway ? "toque: tentar já" : "");
      setText(body, !snap.gateway ? "Falta gravar o endereço do Invi. Conecte o cabo e abra o programa no computador."
                    : snap.denied ? "O gateway recusou este relógio. Grave um token novo pelo cabo."
                    : snap.wifi ? "O Wi-Fi está ok, mas o gateway não respondeu."
                                : "Nenhuma rede conhecida por perto. Se for o iPhone, abra Ajustes > Acesso Pessoal.");
      break;
    case Screen::Charging:
    case Screen::LowBattery:
      if (power.percent >= 0) { snprintf(t, sizeof t, "%d%%", power.percent); setText(big, t); arcTo(power.percent * 6); }
      break;
    case Screen::UpdateOffer:
      snprintf(t, sizeof t, "v%s  (agora v%s)", snap.offerVersion, fw);
      setText(hint, t);
      setText(body, snap.offerNotes);
      break;
    case Screen::Pairing:
      if (snap.passkey) {
        snprintf(t, sizeof t, "%03u\n%03u", (unsigned)(snap.passkey / 1000 % 1000), (unsigned)(snap.passkey % 1000));
        setText(big, t);
        setText(body, "");
        setText(hint, "digite no iPhone");
      } else {
        setText(big, "");
        setText(body, "No iPhone, abra Ajustes > Bluetooth e toque em Invi Watch.");
        setText(hint, "esperando o iPhone");
      }
      break;
    case Screen::Updating:
      if (snap.updateTotal && snap.updateDone >= snap.updateTotal) setText(hint, "conferindo a assinatura");
      else {
        unsigned pct = snap.updateTotal ? (unsigned)((uint64_t)snap.updateDone * 100 / snap.updateTotal) : 0;
        snprintf(t, sizeof t, "baixando %u%%", pct);
        setText(hint, t);
      }
      lv_bar_set_value(bar, snap.updateTotal ? (int32_t)((uint64_t)snap.updateDone * 1000 / snap.updateTotal) : 0, LV_ANIM_OFF);
      break;
    default: break;
  }

  if (coreObj && now - lastFrame >= 50) {  // 20 frames per second is plenty, and kinder to the battery
    float dt = LV_MIN(now - lastFrame, 200u) / 1000.f;
    lastFrame = now;
    float speed = shown == Screen::Thinking ? 1.9f : shown == Screen::Listening ? .8f : .3f;
    float breath = .5f + .5f * sinf(now * (shown == Screen::Thinking ? .006f : .0018f));
    float target = shown == Screen::Listening ? .92f + .28f * LV_MIN(level, 1.f) : .96f + .06f * breath;
    core.angle += speed * dt;
    if (core.angle > 628.f) core.angle -= 628.318f;
    core.scale += (target - core.scale) * .35f;
    core.glow = shown == Screen::Calm ? .55f + .2f * breath : .8f + .2f * breath;
    lv_obj_invalidate(coreObj);
  }

  bool visible = lv_obj_get_style_opa(noticeBox, LV_PART_MAIN) != LV_OPA_TRANSP;
  if (view.notice) {
    static const char* const HEAD[] = {"INFO", "ATENÇÃO", "CRÍTICO"};
    snprintf(t, sizeof t, "[%s]\n%s", HEAD[snap.noticeSeverity % 3], snap.notice);
    setText(noticeText, t);
  }
  if (view.notice != visible) lv_obj_set_style_opa(noticeBox, view.notice ? LV_OPA_COVER : LV_OPA_TRANSP, 0);
}
