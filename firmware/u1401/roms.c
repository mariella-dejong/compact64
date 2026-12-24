// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See roms.h.

#include "roms.h"

#include <c64bus_pins.h>
#include <c64link.h>

uint32_t u1401_crc32(const uint8_t *data, size_t len) {
    uint32_t c = 0xFFFFFFFFu;
    for (size_t i = 0; i < len; i++) {
        c ^= data[i];
        for (int bit = 0; bit < 8; bit++) {
            c = (c >> 1) ^ (0xEDB88320u & (0u - (c & 1u)));
        }
    }
    return ~c;
}

static uint8_t hex(char c) {
    return (uint8_t)(c <= '9' ? c - '0' : c - 'a' + 10);
}

void u1401_roms_check(u1401_roms_t *r, const uint8_t *rom, const uint32_t crc[3], uint32_t stub_mask,
                      const char *id) {
    static const struct {
        uint32_t offset, size;
    } parts[3] = {
        {C64_ROM_BASIC, C64_ROM_KERNAL - C64_ROM_BASIC},
        {C64_ROM_KERNAL, C64_ROM_CHAR - C64_ROM_KERNAL},
        {C64_ROM_CHAR, C64_ROM_SIZE - C64_ROM_CHAR},
    };
    r->flags = 0;
    for (unsigned i = 0; i < 3; i++) {
        if (u1401_crc32(rom + parts[i].offset, parts[i].size) == crc[i]) {
            r->flags |= (uint8_t)(LINK_ROMS_BASIC << i);
        }
        if (stub_mask & (1u << i)) {
            r->flags |= (uint8_t)(LINK_ROMS_STUB_BASIC << i);
        }
    }
    for (unsigned i = 0; i < sizeof(r->id); i++) {
        r->id[i] = (uint8_t)(hex(id[2 * i]) << 4 | hex(id[2 * i + 1]));
    }
}

uint8_t u1401_roms_read(const u1401_roms_t *r, uint32_t index) {
    if (index == 0) {
        return r->flags;
    }
    if (index == 1) {
        return (uint8_t)~r->flags;
    }
    return index < LINK_ROMS_LEN ? r->id[index - 2] : 0xFF;
}

uint8_t u1401_block_error(uint8_t reg) {
    return reg == LINK_REG_ROMS ? LINK_ERR_READ_ONLY : LINK_ERR_UNKNOWN;
}
