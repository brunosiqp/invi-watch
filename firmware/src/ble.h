// Bluetooth with one iPhone, to show its notifications. The internet still comes from Wi-Fi: an iPhone does
// not share it over Bluetooth Low Energy, the only kind this chip has.
//
// Who can connect: nobody, until pairing is opened over the USB cable. Then the watch shows a new six-digit
// code for each attempt and the iPhone must type it. Afterwards the watch announces itself without its name,
// and drops whoever cannot prove to be that iPhone.
#pragma once
#include <Arduino.h>
#include <app.h>

void bleBegin();                              // call after netBegin(); does nothing if no iPhone was paired
void bleLoop(uint32_t now);                   // from the UI loop
void bleSnapshot(watch::Snapshot& out);       // fills the pairing fields

bool blePair();                               // opens pairing for two minutes
bool bleForget();                             // erases the paired iPhone and turns Bluetooth off
const char* bleStatus();                      // "desligado", "pareando", "aguardando", "conectado"
bool bleNotifications();                      // the iPhone is sending its notifications
void bleReport(Print& out);                   // why pairing is not working; never shows the code
