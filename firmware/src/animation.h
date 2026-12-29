// Plays the person's own animation over the low battery picture. It goes straight to the panel, a few lines at a time:
// drawn through LVGL a full screen takes up to 0.3 s. UI loop only.
#pragma once
#include <Arduino.h>

void animationBegin();                 // finds and checks it, once
bool animationOn();                    // there is one
void animationStart(uint32_t now);     // from the first frame, even if it is already playing
void animationStop();
bool animationTurn(uint32_t now);      // draws the next frame when its time comes. false = not playing
void animationReport(Print& out);
