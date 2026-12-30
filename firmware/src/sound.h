// The person's own sound, played with the animation of the idle screen. Written over USB by tools/watch_flash.py into the
// "spare" partition: 16 bytes (magic, size, CRC-32) and then the sound, s16le mono at 16 kHz. UI loop only.
#pragma once
#include <Arduino.h>

void soundBegin();        // reads and checks it once, at start
bool soundOn();
uint32_t soundMs();
void soundPlay();         // from the start, even if it was already playing; never over a voice
void soundStop();
