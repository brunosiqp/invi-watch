// What main.cpp offers to the USB console. Call only from the UI loop: it owns the I2C bus.
#pragma once
#include <app.h>
#include <time.h>

const watch::Power& devicePower();
// Sets the clock and the RTC from the computer, for a watch that has no network yet.
bool deviceSetClock(time_t utc);

struct Presses { uint32_t touch, side, power; };   // since the watch started: the bench test watches them grow
const Presses& devicePresses();
void deviceVibrate();
void deviceShowColors();                           // about 4 s: red, green, blue, white, black
