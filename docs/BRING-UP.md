# First day with the watch

Goal: go from a box to a first spoken question and a spoken answer, one verified step at a
time, never writing a layer on top of one that has not been checked.

## What public sources say about the hardware (to confirm on the device)

| Item | Source says | Status |
|---|---|---|
| MCU, memory | ESP32-S3, 16 MB flash, 8 MB PSRAM | Confirm with `esp_chip_info` and the flash size at boot |
| Microphone and speaker | A microphone and an amplified speaker | **Confirm both work**; codec and amplifier part numbers are not in the sources |
| Display | AMOLED, 410x502. Size listed as 2.06" or 2.01" depending on the source | Cosmetic; confirm the resolution |
| Radio | Wi-Fi and BLE (ESP32-S3), LoRa SX1262, GNSS, NFC | Only Wi-Fi is needed for this project |
| Battery | 1,100 mAh, IP65 | Measure real drain (step 7) |
| Software | Official library LilyGoLib (PlatformIO, Arduino, ESP-IDF) with drivers and examples | Start from its board environment and its factory test |

Sources: the [LILYGO wiki](https://wiki.lilygo.cc/get_started/en/Wearable/T-Watch-Ultra/T-Watch-Ultra.html),
the [LilyGoLib repository](https://github.com/Xinyuan-LilyGO/LilyGoLib) (its hardware notes list
the pin map) and [CNX Software](https://www.cnx-software.com/2026/04/20/lilygo-t-watch-ultra-an-ip65-rated-esp32-s3-smartwatch-with-2-01-inch-amoled-lora-and-gnss/).
Pin numbers must come from the manufacturer's repository, never from memory.

## Checklist

Do these in order. Each step has a pass criterion; stop at the first failure.

1. **Unbox and flash the vendor example.** Build and flash one official LilyGoLib example
   (display or factory test). *Pass:* it runs and the screen shows something.
2. **Our environment builds for the board.** Replace the placeholder `platformio.ini` with the
   LilyGoLib board environment, keeping `-Ilib/watchproto`. *Pass:* `firmware/src/main.cpp`
   compiles and flashes (it only prints on serial).
3. **Microphone alone.** Capture 5 s of PCM s16le 16 kHz mono and write it to the PC over
   serial or Wi-Fi as a WAV. *Pass:* you can play the WAV and understand your own voice, and
   `tools/bench_voice.py`-style transcription gets it right.
4. **Speaker alone.** Play a 1 kHz tone, then 3 s of speech PCM from the gateway
   (`tools/talk.py` shows how the PC side sounds). *Pass:* clean audio, no stutter, volume usable.
5. **Wi-Fi and TLS.** Connect to the gateway with the pinned certificate (`tools/make_dev_cert.py`)
   and send `HELLO` (`watch::encodeHello`). *Pass:* a wrong token gets `ERROR access denied`,
   a right one stays connected; a wrong certificate is refused.
6. **Wire the conversation.** Implement `WatchIo` in `firmware/src/main.cpp` with the pieces
   from steps 3 to 5 and trigger with a touch or button. *Pass:* the `Session` state machine
   runs a full question: screen shows the text, speaker plays the answer, thumbs reach the queue.
7. **Measure.** Time from end of speech to first sound; battery drain over one hour idle and one
   hour of 10 questions. Record the numbers in the project notes.

## Targets (proposals, adjust after measuring)

- End of speech to first audible answer: under 6 s with a fast brain.
- Idle with the screen off and Wi-Fi on: at least one working day on one charge.
- No stutter in playback for a 10 s answer.

## If something does not match

If the microphone or speaker turn out different from what the sources say, change
`docs/PROTOCOL.md` first (audio format is the contract), regenerate the golden vectors
(`python tools/gen_golden.py`) and only then touch the code.
