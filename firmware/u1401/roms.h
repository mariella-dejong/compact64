// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Choice and check of U1401's ROM images, and the answer to the supervisor's question
// about them (#52, LINK_REG_ROMS in c64link.h). Plain C, with host tests in
// tools/u1401/test.

#ifndef U1401_ROMS_H
#define U1401_ROMS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include <c64romstore.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint8_t flags;             // LINK_ROMS_...: valid parts, and which are stubs
    uint8_t id[8];             // the start of the SHA-256 of all three
    uint8_t from_eeprom;       // bit 0 BASIC, bit 1 KERNAL, bit 2 character ROM
    uint8_t eeprom;            // LINK_ROMS_EE_...
} u1401_roms_t;

// CRC-32 as in zlib and rom_image.py.
uint32_t u1401_crc32(const uint8_t *data, size_t len);

// The images built into the firmware (rom_image.py). stubs: bit 0 BASIC,
// bit 1 KERNAL, bit 2 character ROM.
typedef struct {
    const uint8_t *rom;
    uint32_t crc[3];
    uint32_t stubs;
} u1401_builtin_t;

// Completes the served array `rom` (c64bus_pins.h: BASIC, KERNAL, character
// ROM) after c64rs_load() into it, which filled `info` and `report`. Each
// image stands on its own: the one from the EEPROM if it is good, else the
// built-in one. A stub in the EEPROM gives way to a built-in image that is
// none. Then checks all of `rom` once more, and works out its ID.
void u1401_roms_choose(u1401_roms_t *r, uint8_t *rom, const u1401_builtin_t *builtin, const c64rs_info_t *info,
                       const c64rs_report_t *report);

// The ROM ID, the start of the SHA-256 of C64_ROM_SIZE bytes, as rom_image.py
// makes it.
void u1401_rom_id(const uint8_t *rom, uint8_t id[8]);

// SHA-256 (FIPS 180-4).
void u1401_sha256(const uint8_t *data, size_t len, uint8_t digest[32]);

// Byte `index` of the answer to a read of LINK_REG_ROMS.
uint8_t u1401_roms_read(const u1401_roms_t *r, uint32_t index);

// The error (LINK_ERR_*) of a write to a block register that takes none:
// ROMS is read only, the others do not exist.
uint8_t u1401_block_error(uint8_t reg);

#ifdef __cplusplus
}
#endif

#endif
