// Draws the View decided by watchproto/app.h. Needs only LVGL 9, so the same code runs on the watch and
// in the PC renderer (tools/render_screens.py), which is how the screens are checked without a watch.
#pragma once
#include <stdint.h>

#include <app.h>

struct UiClock {
  bool valid;  // false until the time is known: shows --:-- instead of a wrong hour
  int hour, minute, second, day, month, weekday;  // month 0-11, weekday 0 = Sunday
};

void uiBegin();
// What Screen::Picture shows under the hour (SCREEN_W x SCREEN_H, RGB565). It must outlive the UI.
// `whenLow` takes its place with little battery; without one the usual picture stays, in its own colours.
void uiPictures(const uint16_t* pixels, const uint16_t* whenLow);
// Call from the task that runs lv_timer_handler(). `level` (0..1) is how loud the person or Invi is.
void uiUpdate(const watch::View& view, const watch::Snapshot& snap, const watch::Power& power,
              const UiClock& clock, uint32_t now, float level, const char* firmwareVersion);
