// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of a power loss while U1401 writes ROM images into its EEPROM (#111,
// `roms write`), through to what the next start-up makes of it: the store
// (Compact64RomStore) on the model of the EEPROM in tools/romstore/test, then
// U1401's choice of the images (firmware/u1401/roms.c) and the supervisor's check
// of them (controllers.c). The C64 starts with one whole set, old or new, or the
// start-up stops with a code, or the log says that the images are U1401's own.

#define main romstore_main
#include "romstore_test.c"
#undef main

#include <c64link.h>

#include "controllers.h"
#include "roms.h"

static u1401_roms_t answer;
static char text[2000];

static int link_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    CHECK(addr == LINK_ADDR_U1401 && reg == LINK_REG_ROMS);
    for (size_t i = 0; i < len; i++) {
        buf[i] = u1401_roms_read(&answer, (uint32_t)i);
    }
    return 0;
}
static int link_write(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    (void)addr, (void)reg, (void)buf, (void)len;
    CHECK(!"no write");
    return -1;
}
static void log_line(const char *line) {
    strncat(text, line, sizeof(text) - strlen(text) - 2);
    strcat(text, "\n");
}
static const ct_link_t supervisor_link = {link_read, link_write, log_line};

static uint8_t own[C64RS_SIZE], served[C64RS_SIZE];

// A start-up: U1401 loads, the supervisor checks.
static sv_result_t start_up(bool own_are_stubs, unsigned *which) {
    u1401_builtin_t builtin = {own, {0}, own_are_stubs ? C64RS_ALL : 0};
    builtin.crc[0] = u1401_crc32(own, 0x2000);
    builtin.crc[1] = u1401_crc32(own + 0x2000, 0x2000);
    builtin.crc[2] = u1401_crc32(own + 0x4000, 0x1000);
    m.busy_until = 0;
    c64rs_bus_init(I2C, 0);
    memset(served, 0xEE, sizeof(served));
    memset(&info, 0, sizeof(info));
    (void)c64rs_load(I2C, served, &info, &r);
    u1401_roms_choose(&answer, served, &builtin, &info, &r);
    text[0] = '\0';
    return ct_roms(&supervisor_link, false, which);
}

int main(void) {
    static uint8_t before[0x8000];
    srand(111);
    for (unsigned i = 0; i < C64RS_SIZE; i++) {
        set_a[i] = (uint8_t)(rand() >> 7);
        set_b[i] = (uint8_t)(rand() >> 7);
        own[i] = (uint8_t)(rand() >> 7);
    }
    fresh();
    CHECK(c64rs_store(I2C, set_a, id_a, C64RS_ALL, 0, NULL) == C64RS_OK);
    memcpy(before, m.mem, sizeof(before));
    unsigned is_old = 0, is_new = 0, code = 0, is_own = 0, cuts = 0;
    for (long page = 0; page < 322; page++) {
        for (int kind = 0; kind <= TORN_KINDS; kind++) {
            memcpy(m.mem, before, sizeof(before));
            CHECK(store_cut(true, page, kind));
            cuts++;
            for (unsigned stubs = 0; stubs < 2; stubs++) {
                unsigned which = 9;
                const sv_result_t result = start_up(stubs, &which);
                const bool from_a = !memcmp(served, set_a, sizeof(served));
                const bool from_b = !memcmp(served, set_b, sizeof(served));
                if (result != SV_PASS) {
                    code++;
                    CHECK(stubs && which == 1 && strstr(text, "roms: BASIC missing"));
                } else if (from_a || from_b) {
                    is_old += from_a;
                    is_new += from_b;
                    CHECK(answer.from_eeprom == C64RS_ALL && strstr(text, "eeprom=ok"));
                } else {
                    is_own++;
                    CHECK(!stubs && !memcmp(served, own, sizeof(served)));
                    CHECK(strstr(text, "BASIC not usable") && strstr(text, "KERNAL not usable") &&
                          strstr(text, "character ROM not usable") && !strstr(text, "eeprom=ok"));
                }
            }
        }
    }
    printf("%u cuts, started without and with images in U1401's firmware: %u the old set, %u the new one, %u code 51, "
           "%u U1401's own images with a log line\n", cuts, is_old, is_new, code, is_own);
    CHECK(is_old && is_new && code && is_own);
    // Written again, the new set is there.
    unsigned which;
    CHECK(c64rs_store(I2C, set_b, id_b, C64RS_ALL, 0, NULL) == C64RS_OK);
    CHECK(start_up(true, &which) == SV_PASS && !memcmp(served, set_b, sizeof(served)));
    printf("power_loss_test: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
