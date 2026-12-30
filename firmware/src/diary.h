// Writes down battery and use every few minutes, so a day on the wrist can be read later on the PC. UI loop only.
#pragma once
#include <Arduino.h>
#include <app.h>

void diaryBegin();
void diaryLoop(uint32_t now, const watch::Snapshot& snap, bool lit, bool cable);
uint32_t diaryLast();                              // number of the latest entry
void diaryPrint(Print& out, uint32_t after);       // one line per entry after that number
