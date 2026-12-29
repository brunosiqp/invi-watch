// What main.cpp offers to the USB console. Call only from the UI loop: it owns the I2C bus.
#pragma once
#include <app.h>
#include <Arduino.h>
#include <time.h>

const watch::Power& devicePower();
// Sets the clock and the RTC from the computer, for a watch that has no network yet.
bool deviceSetClock(time_t utc);

struct Presses { uint32_t touch, side, power, notices; };   // since the watch started: the bench test watches them grow
const Presses& devicePresses();
struct Stall { const char* part; uint32_t ms; };
const Stall* deviceStalls();                       // six parts of the UI loop
void deviceVibrate();
const char* deviceScreen();                        // what is showing, for the tests over the cable
// "toque X Y", "lateral", "baixo", "segurar", "lado" (side button), "liga" (power button) or
// "bateria N", which pretends a charge for two minutes or until "bateria 0".
bool deviceGesture(const String& name);
void deviceShowColors();                           // about 4 s: red, green, blue, white, black
