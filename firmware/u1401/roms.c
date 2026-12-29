// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See roms.h.

#include "roms.h"

#include <c64bus_pins.h>
#include <c64link.h>
#include <string.h>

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

static uint32_t ror(uint32_t x, unsigned n) {
    return x >> n | x << (32 - n);
}

static void sha256_block(uint32_t h[8], const uint8_t *p) {
    static const uint32_t k[64] = {
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5,
        0xd807aa98, 0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174,
        0xe49b69c1, 0xefbe4786, 0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da,
        0x983e5152, 0xa831c66d, 0xb00327c8, 0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967,
        0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13, 0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85,
        0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819, 0xd6990624, 0xf40e3585, 0x106aa070,
        0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a, 0x5b9cca4f, 0x682e6ff3,
        0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7, 0xc67178f2,
    };
    uint32_t w[64], v[8];
    for (unsigned i = 0; i < 16; i++) {
        w[i] = (uint32_t)p[4 * i] << 24 | (uint32_t)p[4 * i + 1] << 16 | (uint32_t)p[4 * i + 2] << 8 | p[4 * i + 3];
    }
    for (unsigned i = 16; i < 64; i++) {
        const uint32_t a = w[i - 15], b = w[i - 2];
        w[i] = w[i - 16] + (ror(a, 7) ^ ror(a, 18) ^ a >> 3) + w[i - 7] + (ror(b, 17) ^ ror(b, 19) ^ b >> 10);
    }
    memcpy(v, h, sizeof(v));
    for (unsigned i = 0; i < 64; i++) {
        const uint32_t t1 = v[7] + (ror(v[4], 6) ^ ror(v[4], 11) ^ ror(v[4], 25)) + ((v[4] & v[5]) ^ (~v[4] & v[6])) +
                            k[i] + w[i];
        const uint32_t t2 = (ror(v[0], 2) ^ ror(v[0], 13) ^ ror(v[0], 22)) +
                            ((v[0] & v[1]) ^ (v[0] & v[2]) ^ (v[1] & v[2]));
        memmove(v + 1, v, 7 * sizeof(v[0]));
        v[4] += t1;
        v[0] = t1 + t2;
    }
    for (unsigned i = 0; i < 8; i++) {
        h[i] += v[i];
    }
}

void u1401_sha256(const uint8_t *data, size_t len, uint8_t digest[32]) {
    uint32_t h[8] = {0x6a09e667, 0xbb67ae85, 0x3c6ef372, 0xa54ff53a, 0x510e527f, 0x9b05688c, 0x1f83d9ab, 0x5be0cd19};
    size_t at = 0;
    for (; len - at >= 64; at += 64) {
        sha256_block(h, data + at);
    }
    uint8_t end[128] = {0};
    const size_t rest = len - at, size = rest < 56 ? 64 : 128;
    memcpy(end, data + at, rest);
    end[rest] = 0x80;
    for (unsigned i = 0; i < 8; i++) {
        end[size - 1 - i] = (uint8_t)((uint64_t)len * 8 >> (8 * i));
    }
    for (size_t i = 0; i < size; i += 64) {
        sha256_block(h, end + i);
    }
    for (unsigned i = 0; i < 32; i++) {
        digest[i] = (uint8_t)(h[i / 4] >> (24 - 8 * (i % 4)));
    }
}

void u1401_rom_id(const uint8_t *rom, uint8_t id[8]) {
    uint8_t digest[32];
    u1401_sha256(rom, C64_ROM_SIZE, digest);
    memcpy(id, digest, 8);
}

static uint8_t eeprom_state(const c64rs_info_t *info, const c64rs_report_t *report) {
    switch (report->error) {
    case C64RS_OK:
        return LINK_ROMS_EE_OK;
    case C64RS_EMPTY:
        return LINK_ROMS_EE_EMPTY;
    case C64RS_NO_ANSWER:
    case C64RS_BUS_TIMEOUT:
        return LINK_ROMS_EE_NO_ANSWER;
    case C64RS_BAD_IMAGE:
        // Bad ones that the set has are damaged; otherwise it lacks them.
        return report->bad & info->present ? LINK_ROMS_EE_DAMAGED : LINK_ROMS_EE_PARTIAL;
    default:
        return LINK_ROMS_EE_DAMAGED;
    }
}

void u1401_roms_choose(u1401_roms_t *r, uint8_t *rom, const u1401_builtin_t *builtin, const c64rs_info_t *info,
                       const c64rs_report_t *report) {
    static const struct {
        uint32_t offset, size;
    } parts[3] = {
        {C64_ROM_BASIC, C64_ROM_KERNAL - C64_ROM_BASIC},
        {C64_ROM_KERNAL, C64_ROM_CHAR - C64_ROM_KERNAL},
        {C64_ROM_CHAR, C64_ROM_SIZE - C64_ROM_CHAR},
    };
    memset(r, 0, sizeof(*r));
    r->eeprom = eeprom_state(info, report);
    for (unsigned i = 0; i < 3; i++) {
        const uint32_t bit = 1u << i;
        const bool stored_stub = info->stubs & bit, builtin_stub = builtin->stubs & bit;
        const bool stored = !(report->bad & bit) && !(stored_stub && !builtin_stub);
        uint8_t *at = rom + parts[i].offset;
        if (stored) {
            r->from_eeprom |= (uint8_t)bit;
        } else {
            memcpy(at, builtin->rom + parts[i].offset, parts[i].size);
        }
        if (u1401_crc32(at, parts[i].size) == (stored ? info->crc[i] : builtin->crc[i])) {
            r->flags |= (uint8_t)(LINK_ROMS_BASIC << i);
        }
        if (stored ? stored_stub : builtin_stub) {
            r->flags |= (uint8_t)(LINK_ROMS_STUB_BASIC << i);
        }
    }
    u1401_rom_id(rom, r->id);
}

uint8_t u1401_roms_read(const u1401_roms_t *r, uint32_t index) {
    if (index == 0) {
        return r->flags;
    }
    if (index == 1) {
        return (uint8_t)~r->flags;
    }
    if (index < 10) {
        return r->id[index - 2];
    }
    return index == 10 ? r->from_eeprom : index == 11 ? r->eeprom : 0xFF;
}

uint8_t u1401_block_error(uint8_t reg) {
    return reg == LINK_REG_ROMS ? LINK_ERR_READ_ONLY : LINK_ERR_UNKNOWN;
}
