// The person's own pictures for the idle screen, the usual one and one for low battery, written over USB by tools/watch_flash.py into the "spare"
// partition, each in its slot: 16 bytes (magic, width, height, CRC-32) and then the pixels, RGB565.
#pragma once
#include <stdint.h>

enum PictureSlot { PICTURE_USUAL, PICTURE_LOW, PICTURE_SLOTS };

// Reads and checks it once, at start. nullptr when there is none.
const uint16_t* pictureLoad(PictureSlot slot);
bool pictureOn(PictureSlot slot);
