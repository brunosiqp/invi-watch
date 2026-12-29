// Wi-Fi, gateway connection and updates. Everything here runs in its own task (core 0), so a slow
// network never freezes the screen; the screen only reads the Snapshot and sends commands.
#pragma once
#include <Arduino.h>
#include <app.h>

void netBegin();                            // call once, after settingsLoad() and audioBegin()
void netCommand(watch::Cmd cmd);            // what the person asked for
void netSnapshot(watch::Snapshot& out);     // a consistent copy for the screen

// Bench tools, from the USB console.
void netPause(bool pause);                  // hands the radio to the caller; returns when it is free
void netPrintStatus(Print& out);
// Shows a message as a notice from the gateway would be shown (USB console).
void netShowNotice(uint8_t severity, const char* text, size_t len);
void netCheckUpdateNow();
void netTestInternet(Print& out);           // name, connection and certificate of GitHub, as an update needs
bool netTestSignature();                    // the device's own ECDSA against a published test vector
