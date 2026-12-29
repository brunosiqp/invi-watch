// Plays the person's own animations over their pictures, one for each. They go straight to the panel, a few lines at a time:
// drawn through LVGL a full screen takes up to 0.3 s. UI loop only.
#pragma once
#include <Arduino.h>

#include "picture.h"

void animationBegin();                 // finds and checks them, once
bool animationOn(PictureSlot slot);    // there is one
void animationStart(PictureSlot slot, uint32_t now);  // from the first frame, even if it is already playing
void animationStop();
bool animationTurn(uint32_t now);      // draws the next frame when its time comes. false = not playing
void animationReport(Print& out);
