// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of U1401's check of its ROM images (firmware/u1401/roms.c,
// #52). The images here are made up; there is no ROM content.

#include <c64bus_pins.h>
#include <c64link.h>
#include <stdio.h>
#include <string.h>

#include "roms.h"

static int failures, checks;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("FAIL %s:%d: ", __func__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

#define ID "0123456789abcdef"

static uint8_t rom[C64_ROM_SIZE];

int main(void) {
    CHECK(u1401_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC-32 check value");

    for (unsigned i = 0; i < sizeof(rom); i++) {
        rom[i] = (uint8_t)(i * 7 + (i >> 8));
    }
    const uint32_t crc[3] = {u1401_crc32(rom + C64_ROM_BASIC, 0x2000), u1401_crc32(rom + C64_ROM_KERNAL, 0x2000),
                             u1401_crc32(rom + C64_ROM_CHAR, 0x1000)};
    u1401_roms_t r;
    u1401_roms_check(&r, rom, crc, 0, ID);
    CHECK(r.flags == LINK_ROMS_ALL, "all valid: 0x%02x", r.flags);

    // A wrong byte at either end of a part spoils that part only.
    static const struct {
        unsigned at, part;
    } spots[] = {{0x0000, 0}, {0x1FFF, 0}, {0x2000, 1}, {0x3FFF, 1}, {0x4000, 2}, {0x4FFF, 2}};
    for (unsigned i = 0; i < sizeof(spots) / sizeof(spots[0]); i++) {
        rom[spots[i].at] ^= 0x10;
        u1401_roms_check(&r, rom, crc, 0, ID);
        CHECK(r.flags == (LINK_ROMS_ALL & ~(1u << spots[i].part)), "byte 0x%04x: 0x%02x", spots[i].at, r.flags);
        rom[spots[i].at] ^= 0x10;
    }

    // Stubs are valid, and marked.
    u1401_roms_check(&r, rom, crc, 5, ID);
    CHECK(r.flags == (LINK_ROMS_ALL | LINK_ROMS_STUB_BASIC | LINK_ROMS_STUB_CHAR), "stubs: 0x%02x", r.flags);

    // The answer over the link.
    static const uint8_t want[LINK_ROMS_LEN] = {0x57, 0xA8, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    for (unsigned i = 0; i < LINK_ROMS_LEN; i++) {
        CHECK(u1401_roms_read(&r, i) == want[i], "byte %u: 0x%02x", i, u1401_roms_read(&r, i));
    }
    CHECK(u1401_roms_read(&r, LINK_ROMS_LEN) == 0xFF && u1401_roms_read(&r, 1000) == 0xFF, "past the end");

    // Writes to the block registers.
    for (unsigned reg = LINK_REG_BULK_FIRST; reg <= LINK_REG_BULK_LAST; reg++) {
        const uint8_t e = u1401_block_error((uint8_t)reg);
        CHECK(e == (reg == LINK_REG_ROMS ? LINK_ERR_READ_ONLY : LINK_ERR_UNKNOWN), "write to 0x%02x: error %u", reg, e);
    }

    printf("roms: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
