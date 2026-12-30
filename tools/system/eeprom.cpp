// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See eeprom.h.

#include "eeprom.h"

#include <string.h>

Eeprom *board_eeprom;

enum { ADDRESS = 0x57, PAGE = 64, WRITE_CYCLE_US = 5000 };

Eeprom::Eeprom() { memset(mem, 0xFF, sizeof(mem)); }

int Eeprom::write(uint8_t address, const uint8_t *src, size_t len, uint64_t now_us) {
    if (address != ADDRESS || now_us < busy_until) {
        return -1;
    }
    if (len < 2) {
        return (int)len;
    }
    counter = (uint32_t)(src[0] << 8 | src[1]) % sizeof(mem);
    if (len > 2) {
        const uint32_t page = counter & ~(PAGE - 1u);
        for (size_t i = 2; i < len; i++) {
            mem[page | (counter % PAGE)] = src[i];
            counter = page | ((counter + 1) % PAGE);
        }
        busy_until = now_us + WRITE_CYCLE_US;
        page_writes++;
    }
    return (int)len;
}

int Eeprom::read(uint8_t address, uint8_t *dst, size_t len, uint64_t now_us) {
    if (address != ADDRESS || now_us < busy_until) {
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        dst[i] = mem[counter];
        counter = (counter + 1) % sizeof(mem);
    }
    return (int)len;
}
