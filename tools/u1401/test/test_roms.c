// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of U1401's choice and check of its ROM images (firmware/u1401/roms.c,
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

static uint8_t rom[C64_ROM_SIZE], stored[C64_ROM_SIZE], builtin_rom[C64_ROM_SIZE];

static const struct {
    unsigned offset, size;
} parts[3] = {{C64_ROM_BASIC, 0x2000}, {C64_ROM_KERNAL, 0x2000}, {C64_ROM_CHAR, 0x1000}};

static void crcs(const uint8_t *image, uint32_t crc[3]) {
    for (unsigned i = 0; i < 3; i++) {
        crc[i] = u1401_crc32(image + parts[i].offset, parts[i].size);
    }
}

static void sha(const char *text, unsigned repeat, const char *want) {
    static uint8_t data[1000000];
    const size_t n = strlen(text);
    for (unsigned i = 0; i < repeat; i++) {
        memcpy(data + i * n, text, n);
    }
    uint8_t d[32];
    char hex[65];
    u1401_sha256(data, n * repeat, d);
    for (unsigned i = 0; i < 32; i++) {
        snprintf(hex + 2 * i, 3, "%02x", d[i]);
    }
    CHECK(!strcmp(hex, want), "SHA-256 of %u bytes: %s", (unsigned)(n * repeat), hex);
}

int main(void) {
    CHECK(u1401_crc32((const uint8_t *)"123456789", 9) == 0xCBF43926u, "CRC-32 check value");
    // The examples of FIPS 180-4, and both sides of the padding's limit.
    sha("", 1, "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855");
    sha("abc", 1, "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad");
    sha("abcdbcdecdefdefgefghfghighijhijkijkljklmklmnlmnomnopnopq", 1,
        "248d6a61d20638b8e5c026930c3e6039a33ce45964ff2167f6ecedd419db06c1");
    sha("a", 1000000, "cdc76e5c9914fb9281a1c7e284d73e67f1809a48a497200e046d39ccc7112cd0");

    for (unsigned i = 0; i < C64_ROM_SIZE; i++) {
        stored[i] = (uint8_t)(i * 7 + (i >> 8));
        builtin_rom[i] = (uint8_t)(i * 5 + (i >> 7) + 1);
    }
    u1401_builtin_t builtin = {.rom = builtin_rom};
    crcs(builtin_rom, builtin.crc);
    u1401_roms_t r;

    // Every combination of the images that the EEPROM gave, the stubs in it
    // and the stubs in the firmware.
    for (unsigned bad = 0; bad < 8; bad++) {
        for (unsigned stored_stubs = 0; stored_stubs < 8; stored_stubs++) {
            for (unsigned builtin_stubs = 0; builtin_stubs < 8; builtin_stubs++) {
                c64rs_info_t info = {.present = (uint8_t)(7 & ~bad), .stubs = (uint8_t)stored_stubs};
                const c64rs_report_t report = {.error = bad ? C64RS_BAD_IMAGE : C64RS_OK, .bad = (uint8_t)bad};
                crcs(stored, info.crc);
                builtin.stubs = builtin_stubs;
                memcpy(rom, stored, sizeof(rom));
                uint8_t want[C64_ROM_SIZE];
                unsigned flags = LINK_ROMS_ALL, from = 0;
                for (unsigned i = 0; i < 3; i++) {
                    const bool s = stored_stubs >> i & 1, b = builtin_stubs >> i & 1;
                    const bool use = !(bad >> i & 1) && (!s || b);
                    if (bad >> i & 1) {  // what a failed load leaves behind
                        memset(rom + parts[i].offset, 0xEE, parts[i].size);
                    }
                    memcpy(want + parts[i].offset, (use ? stored : builtin_rom) + parts[i].offset, parts[i].size);
                    from |= (unsigned)use << i;
                    flags |= (unsigned)(use ? s : b) << (4 + i);
                }
                u1401_roms_choose(&r, rom, &builtin, &info, &report);
                CHECK(!memcmp(rom, want, sizeof(rom)), "bad %u stubs %u/%u: images", bad, stored_stubs, builtin_stubs);
                CHECK(r.flags == flags && r.from_eeprom == from, "bad %u stubs %u/%u: 0x%02x from %u", bad,
                      stored_stubs, builtin_stubs, r.flags, r.from_eeprom);
                uint8_t id[8];
                u1401_rom_id(want, id);
                CHECK(!memcmp(r.id, id, 8), "bad %u stubs %u/%u: ID of what is served", bad, stored_stubs,
                      builtin_stubs);
                CHECK(r.eeprom == (bad ? LINK_ROMS_EE_PARTIAL : LINK_ROMS_EE_OK), "bad %u: state %u", bad, r.eeprom);
            }
        }
    }
    builtin.stubs = 0;

    // What went wrong with the EEPROM.
    static const struct {
        c64rs_error_t error;
        uint8_t state;
    } errors[] = {{C64RS_NO_ANSWER, LINK_ROMS_EE_NO_ANSWER}, {C64RS_BUS_TIMEOUT, LINK_ROMS_EE_NO_ANSWER},
                  {C64RS_EMPTY, LINK_ROMS_EE_EMPTY},         {C64RS_BAD_HEADER, LINK_ROMS_EE_DAMAGED},
                  {C64RS_BAD_LAYOUT, LINK_ROMS_EE_DAMAGED}};
    for (unsigned i = 0; i < sizeof(errors) / sizeof(errors[0]); i++) {
        const c64rs_info_t none = {0};
        const c64rs_report_t report = {.error = errors[i].error, .bad = C64RS_ALL};
        u1401_roms_choose(&r, rom, &builtin, &none, &report);
        CHECK(r.eeprom == errors[i].state && r.from_eeprom == 0 && r.flags == LINK_ROMS_ALL &&
                  !memcmp(rom, builtin_rom, sizeof(rom)),
              "error %d: state %u", errors[i].error, r.eeprom);
    }
    const c64rs_info_t whole = {.present = C64RS_ALL};
    const c64rs_report_t one_bad = {.error = C64RS_BAD_IMAGE, .bad = C64RS_KERNAL};
    u1401_roms_choose(&r, rom, &builtin, &whole, &one_bad);
    CHECK(r.eeprom == LINK_ROMS_EE_DAMAGED, "a damaged image: state %u", r.eeprom);

    // The last check, of the served array: a wrong byte at either end of an
    // image spoils that image only.
    static const struct {
        unsigned at, part;
    } spots[] = {{0x0000, 0}, {0x1FFF, 0}, {0x2000, 1}, {0x3FFF, 1}, {0x4000, 2}, {0x4FFF, 2}};
    c64rs_info_t info = {.present = C64RS_ALL};
    crcs(stored, info.crc);
    const c64rs_report_t good = {0}, all_bad = {.error = C64RS_EMPTY, .bad = C64RS_ALL};
    for (unsigned i = 0; i < sizeof(spots) / sizeof(spots[0]); i++) {
        memcpy(rom, stored, sizeof(rom));
        rom[spots[i].at] ^= 0x10;
        u1401_roms_choose(&r, rom, &builtin, &info, &good);
        CHECK(r.flags == (LINK_ROMS_ALL & ~(1u << spots[i].part)), "byte 0x%04x: 0x%02x", spots[i].at, r.flags);
        builtin_rom[spots[i].at] ^= 0x10;
        u1401_roms_choose(&r, rom, &builtin, &info, &all_bad);
        CHECK(r.flags == (LINK_ROMS_ALL & ~(1u << spots[i].part)), "built in 0x%04x: 0x%02x", spots[i].at, r.flags);
        builtin_rom[spots[i].at] ^= 0x10;
    }

    // The answer over the link.
    r = (u1401_roms_t){0x57, {0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF}, 3, LINK_ROMS_EE_PARTIAL};
    static const uint8_t want[LINK_ROMS_LEN] = {0x57, 0xA8, 0x01, 0x23, 0x45, 0x67,
                                                0x89, 0xAB, 0xCD, 0xEF, 3,    LINK_ROMS_EE_PARTIAL};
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
