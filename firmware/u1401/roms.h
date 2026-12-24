// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Check of U1401's ROM images, and the answer to the supervisor's question
// about them (#52, LINK_REG_ROMS in c64link.h). Plain C, with host tests in
// tools/u1401/test.

#ifndef U1401_ROMS_H
#define U1401_ROMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t flags;             // LINK_ROMS_...: valid parts, and which are stubs
    uint8_t id[8];             // the start of the SHA-256 of all three
} u1401_roms_t;

// CRC-32 as in zlib and rom_image.py.
uint32_t u1401_crc32(const uint8_t *data, size_t len);

// Checks the served array `rom` (c64bus_pins.h: BASIC, KERNAL, character
// ROM) against the three CRCs of rom_image.py. stub_mask: bit 0 BASIC, bit 1
// KERNAL, bit 2 character ROM. `id`: 16 hex digits (U1401_ROM_ID).
void u1401_roms_check(u1401_roms_t *r, const uint8_t *rom, const uint32_t crc[3], uint32_t stub_mask,
                      const char *id);

// Byte `index` of the answer to a read of LINK_REG_ROMS.
uint8_t u1401_roms_read(const u1401_roms_t *r, uint32_t index);

// The error (LINK_ERR_*) of a write to a block register that takes none:
// ROMS is read only, the others do not exist.
uint8_t u1401_block_error(uint8_t reg);

#ifdef __cplusplus
}
#endif

#endif
