// Steps and "raise to look", from the motion chip (BHI260AP). It counts by itself, so the
// processor only reads a number. Everything here runs in the UI loop, which owns the I2C bus.
#pragma once
#include <Arduino.h>
#include <app.h>

void healthBegin();                           // about 2 s: loads the chip's own program
void healthLoop(uint32_t now);
void healthSnapshot(watch::Snapshot& out);
bool healthRaised();                          // the wrist was raised since the last call

bool healthStore(const String& key, long value);  // "altura", "peso", "meta", "levantar"
void healthErase();
void healthReport(Print& out);
void healthSensors(Print& out);               // what the chip offers
