// Microphone and speaker. PCM s16le, 16 kHz, mono on both sides (docs/PROTOCOL.md).
#pragma once
#include <Arduino.h>

void audioBegin();

size_t audioReadMic(uint8_t* pcm, size_t maxBytes);  // blocks for about the audio it returns

void audioPlay(const uint8_t* pcm, size_t len);      // queues; waits only if 20 s are already queued
bool audioPlaying();
void audioStop();
bool audioStopping();                                // asked, and not done yet

float audioLevel();  // 0..1, how loud the last piece in or out was: moves the core on the screen

// Bench tests, from the USB console.
void audioTestTone();             // 1 kHz for one second
bool audioTestMic(Print& out);    // records 3 s and prints it as base64 lines ("pcm ...")
