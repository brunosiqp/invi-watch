// Draws every screen of the watch on a PC, with the same code that runs on the device.
// Build and run: python tools/render_screens.py (writes one PNG per screen).
#include <lvgl.h>
#include <stdio.h>
#include <string.h>
#include <string>
#include <vector>

#include "../../lib/watchui/watchui.h"

using namespace watch;

static std::vector<uint16_t> frame(SCREEN_W* SCREEN_H);
static uint32_t now = 1000;
static uint32_t tick() { return now; }

static void flush(lv_display_t* d, const lv_area_t* a, uint8_t* px) {
  const uint16_t* src = (const uint16_t*)px;
  for (int y = a->y1; y <= a->y2; ++y)
    for (int x = a->x1; x <= a->x2; ++x) frame[y * SCREEN_W + x] = *src++;
  lv_display_flush_ready(d);
}

int main(int argc, char** argv) {
  if (argc < 2 || argc > 4) return 2;
  lv_init();
  lv_tick_set_cb(tick);
  static uint8_t buf[SCREEN_W * SCREEN_H * 2];
  lv_display_t* d = lv_display_create(SCREEN_W, SCREEN_H);
  lv_display_set_color_format(d, LV_COLOR_FORMAT_RGB565);
  lv_display_set_buffers(d, buf, nullptr, sizeof buf, LV_DISPLAY_RENDER_MODE_PARTIAL);
  lv_display_set_flush_cb(d, flush);
  uiBegin();

  Snapshot s;
  s.configured = s.gateway = s.wifi = s.online = true;
  Power p;
  p.percent = 82;
  UiClock clock = {true, 21, 47, 38, 29, 11, 2};
  bool red = false;
  auto shot = [&](const char* name, Screen screen, bool notice = false) {
    View v;
    v.screen = screen;
    v.notice = notice;
    v.low = red;
    for (int i = 0; i < 40; ++i) {
      now += 50;
      uiUpdate(v, s, p, clock, now, .7f, "0.1.0");
      lv_timer_handler();
    }
    std::string path = std::string(argv[1]) + "/" + name + ".rgb565";
    FILE* f = fopen(path.c_str(), "wb");
    if (!f) { printf("cannot write %s\n", path.c_str()); exit(1); }
    fwrite(frame.data(), 2, frame.size(), f);
    fclose(f);
  };

  shot("01-iniciando", Screen::Boot);
  shot("02-relogio", Screen::Clock);
  shot("03-invi", Screen::Calm);
  shot("04-ouvindo", Screen::Listening);
  shot("05-pensando", Screen::Thinking);
  // The longest answer the gateway sends (240 characters), with accents.
  strcpy(s.text, "O PDA é o Painel de Automações, usado pelas equipes de Suporte e Monitoramento. Ele reúne alertas, "
                 "relatórios, gestão da equipe e as ferramentas do dia a dia. Você também pode pedir a situação de um "
                 "ticket ou o manual de uma automação.");
  s.canRate = true;
  shot("06-falando", Screen::Speaking);
  shot("07-resposta", Screen::Answer);
  strcpy(s.text, "connection lost");
  s.canRate = false;
  shot("08-erro", Screen::Answer);
  s.wifi = s.online = false;
  shot("09-conectando", Screen::Connecting);
  shot("10-sem-conexao", Screen::Offline);
  s.wifi = true; s.denied = true;
  shot("11-recusado", Screen::Offline);
  p.charging = true; p.percent = 64;
  shot("12-carregando", Screen::Charging);
  p.charging = false; p.percent = 8;
  shot("13-bateria-baixa", Screen::LowBattery);
  s.offer = true;
  strcpy(s.offerVersion, "0.2.0");
  strcpy(s.offerNotes, "Volume da voz ajustável, correção da hora depois de reiniciar e bateria durando mais com a tela apagada.");
  shot("14-atualizacao", Screen::UpdateOffer);
  s.installing = true; s.updateTotal = 2000000; s.updateDone = 1240000;
  shot("15-baixando", Screen::Updating);
  s.updateDone = s.updateTotal;
  shot("16-conferindo", Screen::Updating);
  s.noticeSeverity = 2;
  strcpy(s.notice, "servidor_xml sem resposta há 3 minutos");
  p.percent = 82;
  shot("17-aviso", Screen::Clock, true);
  shot("18-configurar", Screen::Setup);
  clock.valid = false; s.online = false;
  shot("19-sem-hora", Screen::Clock);
  shot("21-parear", Screen::Pairing);
  s.passkey = 804216;
  shot("22-codigo", Screen::Pairing);
  s.gateway = false;
  shot("23-sem-gateway", Screen::Offline);

  s.wifi = true; clock.valid = true;
  s.motionSensor = true; s.steps = 6482;
  shot("24-relogio-passos", Screen::Clock);
  // The person's pictures: the files given, as they go to the watch, or colours made here.
  static uint16_t picture[SCREEN_W * SCREEN_H], whenLow[SCREEN_W * SCREEN_H];
  for (int i = 0; i < SCREEN_W * SCREEN_H; ++i) picture[i] = (uint16_t)((i % SCREEN_W * 31 / SCREEN_W) << 11 | (i / SCREEN_W * 31 / SCREEN_H));
  for (int i = 0; i < SCREEN_W * SCREEN_H; ++i) whenLow[i] = (uint16_t)((i / SCREEN_W * 31 / SCREEN_H) << 11);
  for (int n = 2; n < argc; ++n) {
    FILE* f = fopen(argv[n], "rb");
    if (!f || fseek(f, 16, SEEK_SET) || fread(n == 2 ? picture : whenLow, 2, SCREEN_W * SCREEN_H, f) != (size_t)SCREEN_W * SCREEN_H) { printf("bad picture\n"); return 1; }
    fclose(f);
  }
  uiPictures(picture, whenLow);
  shot("25-imagem", Screen::Picture);
  shot("26-relogio-com-imagem", Screen::Clock);
  red = true; p.percent = 15;
  shot("27-pouca-bateria", Screen::Clock);
  shot("29-imagem-pouca-bateria", Screen::Picture);
  uiPictures(picture, nullptr);
  shot("30-pouca-bateria-sem-a-segunda", Screen::Picture);
  shot("28-aviso-pouca-bateria", Screen::Clock, true);
  red = false;
  shot("20-apagada", Screen::Sleep);
  for (uint16_t px : frame) if (px) { printf("the sleep screen is not black\n"); return 1; }
  printf("rendered\n");
  return 0;
}
