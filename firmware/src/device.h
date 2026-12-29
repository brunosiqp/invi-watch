// What main.cpp offers to the USB console. Call only from the UI loop: it owns the I2C bus.
#pragma once
#include <app.h>
#include <time.h>

const watch::Power& devicePower();
// Sets the clock and the RTC from the computer, for a watch that has no network yet.
bool deviceSetClock(time_t utc);
