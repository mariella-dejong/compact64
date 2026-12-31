// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U1403, the AT24C256C with the ROM images on U1401's I2C1 (#52, #306), byte
// by byte: its address counter, page writes that wrap inside the page, and
// write cycles of 5 ms in which it does not acknowledge. It keeps its content
// when the board is switched off. What can go wrong on that bus is tested in
// tools/romstore/test, with a more detailed model.

#ifndef SYSTEM_EEPROM_H
#define SYSTEM_EEPROM_H

#include <stddef.h>
#include <stdint.h>

struct Eeprom {
    uint8_t mem[0x8000];
    uint32_t counter = 0;
    uint64_t busy_until = 0;  // us
    unsigned page_writes = 0;

    Eeprom();  // erased
    // One transfer that ends at now_us: the bytes done, or -1 without an
    // acknowledge.
    int write(uint8_t address, const uint8_t *src, size_t len, uint64_t now_us);
    int read(uint8_t address, uint8_t *dst, size_t len, uint64_t now_us);
};

// The one on the board; nullptr: not fitted, nothing answers.
extern Eeprom *board_eeprom;

#endif
