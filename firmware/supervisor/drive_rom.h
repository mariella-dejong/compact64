// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The ROM of the emulated 1541 (#408) from the SD card: 16 KB for $C000 to
// $FFFF, beside the C64's ROM images (rom_write.h). The user supplies it, it
// is not part of this project. Either one file or the two halves, as the two
// chips of the drive have them:
//
//   /roms/1541.bin        16384 bytes
//   /roms/1541-c000.bin    8192 bytes, $C000 to $DFFF
//   /roms/1541-e000.bin    8192 bytes, $E000 to $FFFF
//
// If 1541.bin is there, only that counts. Refused: a wrong size, a half with the
// same byte throughout, a reset vector that does not point into the ROM, and swapped
// halves. The checksum of each half is that of the drive's own test at power-on: all
// bytes added with the carry give the high byte of the half's address, $C0 and $E0. If
// only that is wrong, the ROM is taken, as modified ones exist, and `text` warns.
// Nothing of a ROM's contents is in here. Plain C.

#ifndef DRIVE_ROM_H
#define DRIVE_ROM_H

#include <stddef.h>
#include <stdint.h>

#include "drive_card.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DRIVE_ROM_SIZE 0x4000u
#define DRIVE_ROM_TEXT 96u

typedef enum {
    DRIVE_ROM_OK,          // also with the warning about the checksum
    DRIVE_ROM_NONE,        // no file, or only one half
    DRIVE_ROM_WRONG,       // a file is not a 1541's ROM
    DRIVE_ROM_UNREADABLE,  // no card, or it gives errors: worth another try
} drive_rom_t;

// Core 0. Reads the ROM to to[DRIVE_ROM_SIZE], or only checks it (NULL). Unless the
// result is DRIVE_ROM_OK, to[] has nothing that could run. text: what was found, for
// the user. All in one go: 16 KB, and the start of the card if nobody has used it
// yet (the watchdog is fed meanwhile). From `h`: mount, card_failed and card_in.
drive_rom_t drive_rom_load(const drive_card_hooks_t *h, uint8_t *to, char *text, size_t size);

#ifdef __cplusplus
}
#endif

#endif
