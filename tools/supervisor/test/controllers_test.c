// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the supervisor's questions to the controllers (firmware/
// supervisor/controllers.c, #52, #53, #88 and #229) against a model of the three
// targets: the first registers of c64link.h, absent targets, lost transfers.

#include <c64link.h>
#include <c64versions.h>
#include <stdio.h>
#include <string.h>

#include "../../../firmware/u1401/clear.h"
#include "controllers.h"
#include "link_bus.h"

static int failures, checks;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __func__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// ---- Model ----

static struct {
    bool present;
    uint8_t regs[LINK_REG_MHZ + 2];
    unsigned deaf;   // so many of the next writes to SETTINGS are dropped
    unsigned writes; // to SETTINGS
    uint8_t roms[LINK_ROMS_LEN];
    unsigned lose;   // so many of the next transfers fail
    unsigned lose_build;  // ... of the reads of the build ID
    unsigned build_reads;
    unsigned reads;  // transfers addressed to it
} target[3];
static char log_text[2048];
static uint32_t now;

// U1401's CLEAR register (firmware/u1401/clear.c has its own tests).
static struct {
    uint8_t state, seq;
    unsigned requests, damage;  // damage: so many of the next writes arrive wrong
} clr;

static unsigned garble;  // so many of the next answers of CLEAR arrive wrong

static int read_regs(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    if (addr < LINK_ADDR_U1401 || addr > LINK_ADDR_U1601) {
        CHECK(false, "address 0x%02x", addr);
        return -1;
    }
    const unsigned i = addr - LINK_ADDR_U1401;
    target[i].reads++;
    if (!target[i].present) {
        return -1;
    }
    if (target[i].lose) {
        target[i].lose--;
        return -1;
    }
    if (reg == LINK_REG_ROMS) {
        CHECK(i == 0 && len == LINK_ROMS_LEN, "ROMS read from %u, %u bytes", i, (unsigned)len);
        memcpy(buf, target[i].roms, len);
        return 0;
    }
    if (reg == LINK_REG_CLEAR) {
        CHECK(i == 0 && len == LINK_CLEAR_LEN, "CLEAR read from %u, %u bytes", i, (unsigned)len);
        const uint8_t r[LINK_CLEAR_LEN] = {clr.state, clr.seq, (uint8_t)(0u - clr.state - clr.seq)};
        memcpy(buf, r, len);
        if (garble) {
            garble--;
            buf[1] ^= 0x40;
        }
        return 0;
    }
    if (reg == LINK_REG_SOURCES || reg == LINK_REG_OPTIONS) {
        CHECK(len == 4, "build ID: %u bytes", (unsigned)len);
        target[i].build_reads++;
        if (target[i].lose_build) {
            target[i].lose_build--;
            return -1;
        }
    }
    CHECK(reg + len <= sizeof(target[i].regs), "reads past the registers of the model: 0x%02x", reg);
    CHECK(reg > LINK_REG_ERROR || reg + len <= LINK_REG_ERROR, "reads up to register 0x%02x: ERROR is cleared by a read",
          (unsigned)(reg + len - 1));
    memcpy(buf, &target[i].regs[reg], len);
    return 0;
}

static void log_line(const char *line) {
    strncat(log_text, line, sizeof(log_text) - strlen(log_text) - 2);
    strcat(log_text, "\n");
}

static int write_settings(uint8_t addr, const uint8_t *buf, size_t len) {
    const unsigned i = addr - LINK_ADDR_U1401;
    CHECK((i == 1 || i == 2) && len == 1 && !(buf[0] & ~LINK_SETTINGS_NTSC), "SETTINGS of 0x%02x: %u bytes, 0x%02x", addr,
          (unsigned)len, buf[0]);
    target[i].writes++;
    if (!target[i].present) {
        return -1;
    }
    if (target[i].lose) {
        target[i].lose--;
        return -1;
    }
    if (target[i].deaf) {
        target[i].deaf--;
        return 0;
    }
    target[i].regs[LINK_REG_SETTINGS] = buf[0];
    return 0;
}

static int write_reg(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    if (reg == LINK_REG_SETTINGS) {
        return write_settings(addr, buf, len);
    }
    CHECK(addr == LINK_ADDR_U1401 && reg == LINK_REG_CLEAR, "write to 0x%02x register 0x%02x", addr, reg);
    CHECK(len == LINK_CLEAR_LEN && buf[0] == LINK_CLEAR_REQUEST && (uint8_t)(buf[0] + buf[1] + buf[2]) == 0,
          "bad request, %u bytes", (unsigned)len);
    if (!target[0].present) {
        return -1;
    }
    if (target[0].lose) {
        target[0].lose--;
        return -1;
    }
    if (clr.damage) {
        clr.damage--;
        return 0;
    }
    clr.requests++;
    clr.seq = buf[1];
    clr.state = LINK_CLEAR_WORKING;
    return 0;
}

static const ct_link_t link = {read_regs, write_reg, log_line};

static void set_roms(uint8_t flags) {
    const uint8_t r[LINK_ROMS_LEN] = {flags, (uint8_t)~flags, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF,
                                      LINK_ROMS_ALL, LINK_ROMS_EE_OK};
    memcpy(target[0].roms, r, sizeof(r));
}

static void set_build(unsigned i, uint32_t sources, uint32_t options) {
    for (unsigned b = 0; b < 4; b++) {
        target[i].regs[LINK_REG_SOURCES + b] = (uint8_t)(sources >> (24 - 8 * b));
        target[i].regs[LINK_REG_OPTIONS + b] = (uint8_t)(options >> (24 - 8 * b));
    }
}

static void set_target(unsigned i, uint8_t what, unsigned mhz) {
    target[i].regs[LINK_REG_TARGET] = what;
    target[i].regs[LINK_REG_MHZ] = (uint8_t)(mhz >> 8);
    target[i].regs[LINK_REG_MHZ + 1] = (uint8_t)mhz;
}

static void all_good(void) {
    static const uint8_t versions[3][2] = {{U1401_VERSION_MAJOR, U1401_VERSION_MINOR},
                                           {CIA_VERSION_MAJOR, CIA_VERSION_MINOR},
                                           {CIA_VERSION_MAJOR, CIA_VERSION_MINOR}};
    memset(target, 0, sizeof(target));
    for (unsigned i = 0; i < 3; i++) {
        target[i].present = true;
        target[i].regs[LINK_REG_ID] = LINK_ID;
        target[i].regs[LINK_REG_UNIT] = (uint8_t)(i + 1);
        target[i].regs[LINK_REG_VERSION] = versions[i][0];
        target[i].regs[LINK_REG_MINOR] = versions[i][1];
        target[i].regs[LINK_REG_PROTOCOL] = LINK_PROTOCOL;
        target[i].regs[LINK_REG_STATUS] = LINK_STATUS_READY;
        set_build(i, ct_units[i].sources, 0xB0B1B2B3u + i);
        set_target(i, LINK_TARGET_BOARD, 300);
    }
    set_roms(LINK_ROMS_ALL);
    log_text[0] = '\0';
    now += 1000;
}

static sv_result_t ready(uint8_t run, unsigned *which) {
    now += CT_POLL_MS;
    return ct_ready(&link, run, now, which);
}

// ---- Tests ----

static void test_table(void) {
    CHECK(ct_unit_count == 3, "%u controllers", ct_unit_count);
    uint8_t runs = 0;
    for (unsigned i = 0; i < ct_unit_count; i++) {
        // startup.c adds the position to SV_ERR_U1401_READY and _VERSION.
        CHECK(ct_units[i].run == 1u << i, "%s has RUN bit 0x%02x", ct_units[i].name, ct_units[i].run);
        runs |= ct_units[i].run;
    }
    CHECK(runs == SV_RUN_ALL, "RUN bits 0x%02x", runs);
}

static void test_ready(void) {
    unsigned which = 9;
    all_good();
    CHECK(ready(SV_RUN_ALL, &which) == SV_PASS && which == 0, "all ready: which=%u", which);

    for (unsigned i = 0; i < 3; i++) {
        const uint8_t bit = (uint8_t)(1u << i);
        all_good();
        target[i].present = false;
        CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == i + 1, "absent %u: which=%u", i, which);
        // Not in the RUN mask: not asked, and not missed.
        const unsigned reads = target[i].reads;
        CHECK(ready((uint8_t)(SV_RUN_ALL & ~bit), &which) == SV_PASS, "%u not in the mask: which=%u", i, which);
        CHECK(target[i].reads == reads, "%u asked although its RUN line is low", i);
        target[i].present = true;
        CHECK(ready(SV_RUN_ALL, &which) == SV_PASS, "%u came up: which=%u", i, which);

        target[i].regs[LINK_REG_STATUS] = (uint8_t)~LINK_STATUS_READY;
        CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == i + 1, "starting %u: which=%u", i, which);
        target[i].regs[LINK_REG_STATUS] = LINK_STATUS_READY;
        target[i].regs[LINK_REG_ID] = 0xFF;
        CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == i + 1, "no ID %u: which=%u", i, which);
        target[i].regs[LINK_REG_ID] = LINK_ID;
        target[i].regs[LINK_REG_UNIT] = (uint8_t)((i + 1) % 3 + 1);
        CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == i + 1, "wrong unit %u: which=%u", i, which);
    }

    all_good();
    target[0].present = target[2].present = false;
    CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == 1, "two absent: which=%u", which);
    CHECK(ready(0, &which) == SV_PASS && which == 0, "none to ask: which=%u", which);
}

static void test_poll_rate(void) {
    unsigned which;
    all_good();
    target[1].present = false;
    CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING, "pending");
    const unsigned reads = target[0].reads;
    for (uint32_t i = 1; i < CT_POLL_MS; i++) {
        which = 0;
        CHECK(ct_ready(&link, SV_RUN_ALL, now + i, &which) == SV_PENDING && which == 2, "after %u ms: which=%u",
              (unsigned)i, which);
    }
    CHECK(target[0].reads == reads, "asked again within %u ms", CT_POLL_MS);
    CHECK(ct_ready(&link, SV_RUN_ALL, now + CT_POLL_MS, &which) == SV_PENDING && target[0].reads == reads + 1,
          "not asked again after %u ms", CT_POLL_MS);
}

static void test_ready_log(void) {
    unsigned which;
    all_good();
    target[2].regs[LINK_REG_STATUS] = 0;
    (void)ready(SV_RUN_ALL, &which);
    log_text[0] = '\0';
    for (int i = 0; i < 50; i++) {
        (void)ready(SV_RUN_ALL, &which);
    }
    CHECK(log_text[0] == '\0', "the same answer logged again: %s", log_text);
    target[2].regs[LINK_REG_STATUS] = LINK_STATUS_READY;
    (void)ready(SV_RUN_ALL, &which);
    CHECK(!strcmp(log_text, "controllers: cia2 ready\n"), "log: %s", log_text);
}

// What is missing is in the log of every wait, however the last one ended.
static void test_absent_log(void) {
    unsigned which;
    // The model's history is empty only here: main() runs this first.
    for (unsigned round = 0; round < 3; round++) {
        memset(target, 0, sizeof(target));
        log_text[0] = '\0';
        now += 1000;
        for (unsigned ms = 0; ms < 2000; ms += CT_POLL_MS) {
            CHECK(ready(SV_RUN_ALL, &which) == SV_PENDING && which == 1, "nothing on the bus: which=%u", which);
        }
        CHECK(!strcmp(log_text, "controllers: u1401 no answer\ncontrollers: cia1 no answer\n"
                                "controllers: cia2 no answer\n"),
              "wait %u: log: %s", round, log_text);
    }
    // Two waits that pass: each one is logged.
    for (unsigned round = 0; round < 2; round++) {
        all_good();
        CHECK(ready(SV_RUN_ALL, &which) == SV_PASS, "ready");
        CHECK(!strcmp(log_text, "controllers: u1401 ready\ncontrollers: cia1 ready\ncontrollers: cia2 ready\n"),
              "pass %u: log: %s", round, log_text);
    }
    // Also right after one that passed.
    log_text[0] = '\0';
    CHECK(ready(SV_RUN_U1401, &which) == SV_PASS, "ready");
    CHECK(!strcmp(log_text, "controllers: u1401 ready\n"), "log: %s", log_text);
}

static void test_versions(void) {
    unsigned which = 9;
    all_good();
    CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && which == 0, "all as expected: which=%u", which);
    CHECK(strstr(log_text, "u1401 firmware=") && strstr(log_text, "cia1 firmware=") && strstr(log_text, "cia2 firmware="),
          "not every version logged: %s", log_text);

    for (unsigned i = 0; i < 3; i++) {
        const uint8_t bit = (uint8_t)(1u << i);
        uint8_t *const r = target[i].regs;
        all_good();
        r[LINK_REG_MINOR]++;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS, "%u: a later minor refused", i);
        all_good();
        if (r[LINK_REG_MINOR]) {  // x.0 has no older minor
            r[LINK_REG_MINOR]--;
            CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%u: older minor: which=%u", i,
                  which);
            CHECK(strstr(log_text, "refused"), "log: %s", log_text);
        }
        CHECK(ct_versions(&link, (uint8_t)(SV_RUN_ALL & ~bit), &which) == SV_PASS, "%u not in the mask", i);
        all_good();
        r[LINK_REG_VERSION]++;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%u: another major: which=%u", i, which);
        all_good();
        r[LINK_REG_PROTOCOL]++;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%u: protocol: which=%u", i, which);

        // The right versions, but not our controller.
        all_good();
        r[LINK_REG_ID] = 0;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%u: wrong ID: which=%u", i, which);

        // A lost transfer or two are tried again, a dead controller fails.
        all_good();
        target[i].lose = CT_TRIES - 1;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS, "%u: lost transfers: which=%u", i, which);
        all_good();
        target[i].present = false;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%u: no answer: which=%u", i, which);
        CHECK(target[i].reads == CT_TRIES, "%u: %u tries", i, target[i].reads);
    }

    // The first one is reported, and the others are still logged.
    all_good();
    target[1].regs[LINK_REG_PROTOCOL] = target[2].regs[LINK_REG_PROTOCOL] = 9;
    CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == 2, "two wrong: which=%u", which);
    CHECK(strstr(log_text, "cia2 firmware="), "log: %s", log_text);
}

// What the firmware was built for (#386): the log says it, and a wrong one
// makes the check fail, with the code of the version check.
static void test_target(void) {
    static const struct {
        uint8_t what;
        unsigned mhz;
        bool u1401_ok, cia_ok;
        const char *shown, *why;
    } cases[] = {
        {LINK_TARGET_BOARD, 300, true, true, "target=board,300MHz", NULL},
        {LINK_TARGET_BOARD, 320, true, true, "target=board,320MHz", NULL},
        {LINK_TARGET_BOARD, 299, true, false, "target=board,299MHz", "was built for 299 MHz and needs at least 300"},
        {LINK_TARGET_BOARD, 150, true, false, "target=board,150MHz", "was built for 150 MHz and needs at least 300"},
        {LINK_TARGET_BENCH, 300, false, false, "target=bench,300MHz", "is a bench build"},
        {LINK_TARGET_BENCH, 150, false, false, "target=bench,150MHz", "is a bench build"},
        // A firmware without the registers, one that never set them, nonsense.
        {0xFF, 0xFFFF, false, false, "target=none", "does not say what it was built for"},
        {0, 0, false, false, "target=none", "does not say what it was built for"},
        {3, 300, false, false, "target=none", "does not say what it was built for"},
    };
    unsigned which;
    char want[96];
    for (unsigned c = 0; c < sizeof(cases) / sizeof(cases[0]); c++) {
        for (unsigned i = 0; i < 3; i++) {
            const bool ok = i ? cases[c].cia_ok : cases[c].u1401_ok;
            all_good();
            set_target(i, cases[c].what, cases[c].mhz);
            const sv_result_t r = ct_versions(&link, SV_RUN_ALL, &which);
            CHECK(r == (ok ? SV_PASS : SV_FAIL) && which == (ok ? 0 : i + 1), "case %u, %u: result %d, which=%u", c, i,
                  (int)r, which);
            CHECK(strstr(log_text, cases[c].shown), "case %u, %u: log: %s", c, i, log_text);
            snprintf(want, sizeof(want), "controllers: %s %s", ct_units[i].name, ok ? "" : cases[c].why);
            CHECK(ok || (strstr(log_text, want) && strstr(log_text, " refused\n")), "case %u, %u: log: %s", c, i,
                  log_text);
            CHECK(!ok || !strstr(log_text, "refused"), "case %u, %u: log: %s", c, i, log_text);
            CHECK(ct_versions(&link, (uint8_t)(SV_RUN_ALL & ~(1u << i)), &which) == SV_PASS, "%u not in the mask", i);
        }
    }
    // Lost transfers, in the first question and after it.
    all_good();
    target[1].lose = CT_TRIES - 1;
    CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS, "lost transfers: which=%u", which);
    // Another register map: these registers may be something else.
    all_good();
    target[1].regs[LINK_REG_PROTOCOL]++;
    set_target(1, LINK_TARGET_BENCH, 150);
    CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && strstr(log_text, "target=not-asked") &&
          !strstr(log_text, "bench"), "log: %s", log_text);
}

// The build ID (#358) is in the log, and never makes the check fail.
static void test_build_id(void) {
    unsigned which = 9;
    char want[128];
    // The Makefile gives this supervisor the controllers' sources.
    CHECK(ct_units[0].sources == 0x1401A0A1u && ct_units[1].sources == 0x0C1AA0A1u &&
          ct_units[2].sources == 0x0C1AA0A1u, "the sources in ct_units");
    all_good();
    CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && which == 0, "same sources: which=%u", which);
    snprintf(want, sizeof(want), "controllers: u1401 firmware=%u.%u protocol=1 target=board,300MHz build=1401a0a1-b0b1b2b3\n",
             U1401_VERSION_MAJOR, U1401_VERSION_MINOR);
    CHECK(!strncmp(log_text, want, strlen(want)), "log: %s", log_text);
    CHECK(strstr(log_text, "build=0c1aa0a1-b0b1b2b4\n") && strstr(log_text, "build=0c1aa0a1-b0b1b2b5\n"), "log: %s",
          log_text);
    CHECK(!strstr(log_text, "other sources"), "log: %s", log_text);

    for (unsigned i = 0; i < 3; i++) {
        const char *const name = ct_units[i].name;
        // Another build of the same version.
        all_good();
        set_build(i, 0x00ABCDEFu, 0x00000001u);
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && which == 0, "%s: another build refused", name);
        snprintf(want, sizeof(want), "controllers: %s is from other sources than this supervisor's (%08lx)\n", name,
                 (unsigned long)ct_units[i].sources);
        CHECK(strstr(log_text, "build=00abcdef-00000001\n") && strstr(log_text, want), "log: %s", log_text);
        // Only the options differ: in the ID, but not another source.
        all_good();
        set_build(i, ct_units[i].sources, 0x12345678u);
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && strstr(log_text, "-12345678\n") &&
              !strstr(log_text, "other sources"), "log: %s", log_text);

        // Firmware from before the registers, and one built without an ID.
        all_good();
        set_build(i, 0xFFFFFFFFu, 0xFFFFFFFFu);
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && which == 0, "%s: old firmware refused", name);
        CHECK(strstr(log_text, "build=none\n") && !strstr(log_text, "other sources"), "log: %s", log_text);
        all_good();
        set_build(i, 0, 0);
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS, "%s: no ID refused", name);
        CHECK(strstr(log_text, "build=unknown\n") && !strstr(log_text, "other sources"), "log: %s", log_text);

        // Lost transfers: each half is tried again. If one never comes, the
        // log says so and the start goes on.
        for (unsigned lost = 1; lost <= 2 * CT_TRIES; lost++) {
            all_good();
            target[i].lose_build = lost;
            CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_PASS && which == 0, "%s: %u lost: refused", name, lost);
            CHECK(!strstr(log_text, "build=no-answer") == (lost < CT_TRIES), "%u lost: log: %s", lost, log_text);
            CHECK(target[i].build_reads == (lost < CT_TRIES ? 2 + lost : CT_TRIES), "%s: %u lost: %u reads", name, lost,
                  target[i].build_reads);
        }
        // An absent controller costs no more transfers than before.
        all_good();
        target[i].present = false;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && which == i + 1, "%s: absent: which=%u", name, which);
        CHECK(target[i].reads == CT_TRIES, "%s: absent: %u transfers", name, target[i].reads);
        // Another register map: its registers there are not read.
        all_good();
        target[i].regs[LINK_REG_PROTOCOL]++;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL && target[i].build_reads == 0, "%s: read anyway", name);
        CHECK(strstr(log_text, "build=not-asked refused\n"), "log: %s", log_text);
        // A refused version still shows its build.
        all_good();
        target[i].regs[LINK_REG_VERSION]++;
        CHECK(ct_versions(&link, SV_RUN_ALL, &which) == SV_FAIL, "%s: another major", name);
        snprintf(want, sizeof(want), "build=%08lx-%08lx refused\n", (unsigned long)ct_units[i].sources,
                 0xB0B1B2B3ul + i);
        CHECK(strstr(log_text, want), "log: %s", log_text);
    }
}

static void test_roms(void) {
    unsigned which = 9;
    all_good();
    CHECK(ct_roms(&link, false, &which) == SV_PASS && which == 0, "all valid: which=%u", which);
    CHECK(!strcmp(log_text, "roms: id=0123456789abcdef eeprom=ok\n"), "log: %s", log_text);

    for (unsigned i = 0; i < 3; i++) {
        all_good();
        set_roms((uint8_t)(LINK_ROMS_ALL & ~(1u << i)));
        CHECK(ct_roms(&link, false, &which) == SV_FAIL && which == i + 1, "%u missing: which=%u", i, which);
        CHECK(strstr(log_text, "missing or invalid"), "log: %s", log_text);
        // From the firmware: it starts, and the log says so.
        all_good();
        target[0].roms[10] = (uint8_t)(LINK_ROMS_ALL & ~(1u << i));
        target[0].roms[11] = LINK_ROMS_EE_PARTIAL;
        CHECK(ct_roms(&link, false, &which) == SV_PASS && which == 0, "%u built in: which=%u", i, which);
        CHECK(strstr(log_text, "eeprom=partial") && strstr(log_text, "not usable from the EEPROM"), "log: %s", log_text);
        // A stub is refused, unless the bring-up option allows it.
        all_good();
        set_roms((uint8_t)(LINK_ROMS_ALL | LINK_ROMS_STUB_BASIC << i));
        CHECK(ct_roms(&link, false, &which) == SV_FAIL && which == i + 1, "%u a stub: which=%u", i, which);
        CHECK(strstr(log_text, "stub is refused"), "log: %s", log_text);
        log_text[0] = 0;
        CHECK(ct_roms(&link, true, &which) == SV_PASS && which == 0, "%u a stub, allowed: which=%u", i, which);
        CHECK(strstr(log_text, "a stub is in its place"), "log: %s", log_text);
    }
    all_good();
    target[0].roms[11] = 99;  // a state this supervisor does not know
    CHECK(ct_roms(&link, false, &which) == SV_PASS && strstr(log_text, "eeprom=?"), "log: %s", log_text);
    all_good();
    set_roms(0);  // the bench build: also refused with stubs allowed
    CHECK(ct_roms(&link, true, &which) == SV_FAIL && which == 1, "none, stubs allowed: which=%u", which);
    CHECK(ct_roms(&link, false, &which) == SV_FAIL && which == 1, "none: which=%u", which);

    all_good();
    target[0].lose = CT_TRIES - 1;
    CHECK(ct_roms(&link, false, &which) == SV_PASS, "lost transfers");
    all_good();
    target[0].present = false;
    CHECK(ct_roms(&link, false, &which) == SV_FAIL && which == 0, "no answer: which=%u", which);
    CHECK(target[0].reads == CT_TRIES, "%u tries", target[0].reads);
    all_good();
    memset(target[0].roms, 0xFF, sizeof(target[0].roms));  // no such register
    CHECK(ct_roms(&link, false, &which) == SV_FAIL && which == 0, "all 0xFF: which=%u", which);
}

static uint32_t left = 1000;  // ms until ~RESET may go high

static sv_result_t clear_step(bool start) {
    now += CT_CLEAR_POLL_MS;
    return ct_clear_ram(&link, start, now, left);
}

static void test_clear_ram(void) {
    all_good();
    memset(&clr, 0, sizeof(clr));
    for (unsigned round = 0; round < 300; round++) {  // the number wraps
        // U1401 still says "done" about the last request.
        CHECK(clear_step(true) == SV_PENDING, "round %u: done at once", round);
        CHECK(clr.requests == round + 1, "round %u: %u requests", round, clr.requests);
        CHECK(clear_step(false) == SV_PENDING && clear_step(false) == SV_PENDING, "round %u: still working", round);
        clr.state = LINK_CLEAR_DONE;
        CHECK(clear_step(false) == SV_PASS, "round %u: not done", round);
    }

    // The request is lost on the way: sent again.
    clr.requests = 0;
    target[0].lose = 2;
    (void)clear_step(true);
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 0, "sent while the target does not answer");
    (void)clear_step(false);
    CHECK(clr.requests == 1, "lost twice: %u requests", clr.requests);
    clr.state = LINK_CLEAR_DONE;
    CHECK(clear_step(false) == SV_PASS, "lost twice: not done");

    // It arrives damaged, and U1401 drops it: the old answer is not taken
    // for the new one.
    clr.requests = 0;
    clr.damage = 1;
    (void)clear_step(true);
    CHECK(clear_step(false) == SV_PENDING, "the answer to the last request taken for this one");
    (void)clear_step(false);
    CHECK(clr.requests == 1, "damaged: %u requests", clr.requests);
    clr.state = LINK_CLEAR_DONE;
    garble = 1;
    CHECK(clear_step(false) == SV_PENDING, "a damaged answer taken");
    CHECK(clear_step(false) == SV_PASS && clr.requests == 1, "damaged answer: %u requests", clr.requests);

    // U1401 restarted meanwhile: idle.
    (void)clear_step(true);
    clr.state = LINK_CLEAR_IDLE;
    clr.seq = 0;
    clr.requests = 0;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 1, "idle: %u requests", clr.requests);
    // It dropped the request as too old: asked again with a new number.
    clr.state = LINK_CLEAR_EXPIRED;
    const uint8_t dropped = clr.seq;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 2 && clr.seq != dropped, "dropped: %u requests",
          clr.requests);
    clr.state = LINK_CLEAR_DONE;
    CHECK(clear_step(false) == SV_PASS, "the second request");

    // The supervisor restarted, U1401 did not: whatever number it has, the
    // request is a new one.
    for (unsigned seq = 0; seq < 256; seq++) {
        clr.state = LINK_CLEAR_DONE;
        clr.seq = (uint8_t)seq;
        CHECK(clear_step(true) == SV_PENDING && clr.seq == (uint8_t)(seq + 1), "after %u: number %u", seq, clr.seq);
    }

    // No request in the last part of the time; the answer is still read.
    clr.requests = 0;
    left = CT_CLEAR_LAST_MS - 1;
    CHECK(clear_step(true) == SV_PENDING && clr.requests == 0, "asked with %u ms left", (unsigned)left);
    left = CT_CLEAR_LAST_MS;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 1, "not asked with %u ms left", (unsigned)left);
    left = 0;
    clr.state = LINK_CLEAR_EXPIRED;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 1, "asked again with nothing left");
    left = 1000;
    clr.requests = 0;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 1, "not asked again");
    clr.state = LINK_CLEAR_WORKING;
    left = 0;
    CHECK(clear_step(false) == SV_PENDING, "working");
    clr.state = LINK_CLEAR_DONE;
    CHECK(clear_step(false) == SV_PASS, "done at the last moment");
    left = 1000;

    // Not on the bus all the time.
    const unsigned reads = target[0].reads;
    for (uint32_t i = 1; i < CT_CLEAR_POLL_MS; i++) {
        CHECK(ct_clear_ram(&link, false, now + i, left) == SV_PENDING, "after %u ms", (unsigned)i);
    }
    CHECK(target[0].reads == reads, "asked again within %u ms", CT_CLEAR_POLL_MS);
}

// ---- With U1401's own code (firmware/u1401/clear.c) ----

// The link loses transfers, and U1401's core 0 stands still for a while now
// and then: its main loop only, or its interrupts too, when a request waits
// in the I2C block. The supervisor gives up after 500 ms, as startup.c, and
// the 6510 runs from then on. The RAM must not be cleared after that, not in
// part either.
#define GIVE_UP_MS 500u
#define CLEAR_MS 12u

static struct {
    u1401_clear_t c;
    uint8_t queued[8][LINK_CLEAR_LEN];
    unsigned n_queued;
    uint32_t loop_from, irq_from;  // stands still until then
    uint32_t clear_until;          // the last clear runs until then
    unsigned clears;
    unsigned loss;                 // percent of the transfers
} u;
static uint32_t rnd_state = 1;

static uint32_t rnd(void) {
    rnd_state = rnd_state * 1664525u + 1013904223u;
    return rnd_state >> 8;
}

static bool irqs_wait(void) {
    return (int32_t)(u.irq_from - now) > 0;
}

static int u_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    CHECK(addr == LINK_ADDR_U1401 && reg == LINK_REG_CLEAR, "register 0x%02x", reg);
    if (irqs_wait() || rnd() % 100 < u.loss) {
        return -1;
    }
    for (unsigned i = 0; i < len; i++) {
        buf[i] = u1401_clear_read(&u.c, i);
    }
    if (buf[0] == LINK_CLEAR_DONE && (int32_t)(u.clear_until - now) > 0) {
        buf[0] = LINK_CLEAR_WORKING;  // u_clear() returns at once here
        buf[2]++;
    }
    return 0;
}

static int u_write(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    CHECK(addr == LINK_ADDR_U1401 && reg == LINK_REG_CLEAR && len == LINK_CLEAR_LEN, "register 0x%02x", reg);
    const bool lost = rnd() % 100 < u.loss;
    if (lost && rnd() % 2) {
        return -1;  // did not arrive; else only the supervisor thinks so
    }
    if (irqs_wait()) {
        if (u.n_queued < 8) {
            memcpy(u.queued[u.n_queued++], buf, len);  // ACKed by the I2C block
        }
    } else {
        (void)u1401_clear_write(&u.c, buf, len);
    }
    return lost ? -1 : 0;
}

static void u_clear(void) {
    u.clears++;
    u.loop_from = u.clear_until = now + CLEAR_MS;
}

static const ct_link_t u_link = {u_read, u_write, log_line};

static void test_clear_never_late(void) {
    unsigned passed = 0, given_up = 0, late = 0, dropped = 0;
    for (unsigned round = 0; round < 20000; round++) {
        memset(&u, 0, sizeof(u));
        u.loss = round % 4 == 0 ? 0 : rnd() % 100;
        const unsigned stalls = round % 8 == 0 ? 0 : rnd() % 100;  // in 1000 ms
        now += 5000;
        const uint32_t t0 = now;
        bool reset_low = true;
        sv_result_t r = SV_PENDING;
        for (; now - t0 < 3 * GIVE_UP_MS; now++) {
            // U1401
            if (rnd() % 1000 < stalls) {
                const uint32_t until = now + rnd() % 400;
                u.loop_from = until;
                if (rnd() % 2) {
                    u.irq_from = until;
                }
            }
            if (!irqs_wait()) {
                for (unsigned i = 0; i < u.n_queued; i++) {
                    (void)u1401_clear_write(&u.c, u.queued[i], LINK_CLEAR_LEN);
                }
                u.n_queued = 0;
            }
            if ((int32_t)(u.loop_from - now) <= 0) {
                const unsigned clears = u.clears;
                u1401_clear_poll(&u.c, now, u_clear);
                dropped += u1401_clear_read(&u.c, 0) == LINK_CLEAR_EXPIRED;
                if (u.clears != clears && !reset_low) {
                    late++;
                }
            }
            // The supervisor
            if (reset_low) {
                const uint32_t t = now - t0;
                r = ct_clear_ram(&u_link, t == 0, now, t < GIVE_UP_MS ? GIVE_UP_MS - t : 0);
                if (r == SV_PASS || t >= GIVE_UP_MS) {
                    reset_low = false;
                    late += u.clears && (int32_t)(u.clear_until - now) > 0;
                }
            }
        }
        passed += r == SV_PASS;
        given_up += r != SV_PASS;
        CHECK(r != SV_PASS || u.clears > 0, "round %u: done without a clear", round);
        CHECK(u.loss || stalls || r == SV_PASS, "round %u: not cleared on a good link", round);
    }
    CHECK(late == 0, "%u clears while the 6510 could run", late);
    CHECK(passed > 1000 && given_up > 1000 && dropped > 1000, "the test does not cover much: %u %u %u", passed,
          given_up, dropped);
}

// After a failed transfer (link_bus.h): when the bus is freed, and logged.
static void test_link_bus(void) {
    link_bus_t b = {0};
    for (unsigned i = 0; i < 100; i++) {
        CHECK(link_bus_failed(&b, LINK_ADDR_U1501, false, true) == LINK_BUS_FINE, "no answer is not a stuck bus");
    }
    CHECK(b.recoveries == 0, "and nothing is counted");
    CHECK(link_bus_failed(&b, LINK_ADDR_U1501, true, true) == LINK_BUS_RECOVER_LOG, "a timeout");
    unsigned logged = 0;
    for (unsigned i = 0; i < 100; i++) {
        logged += link_bus_failed(&b, LINK_ADDR_U1501, true, false) == LINK_BUS_RECOVER_LOG;
        link_bus_good(&b, LINK_ADDR_U1401);  // the others answer in between
        link_bus_good(&b, LINK_ADDR_U1601);
    }
    CHECK(logged == 0 && b.recoveries == 101, "a bus stuck in every poll: %u lines, %u recoveries", logged,
          (unsigned)b.recoveries);
    CHECK(link_bus_failed(&b, LINK_ADDR_U1401, false, false) == LINK_BUS_RECOVER_LOG, "SDA low, another address");
    CHECK(link_bus_failed(&b, LINK_ADDR_U1501, false, true) == LINK_BUS_FINE, "no answer does not end the row ...");
    CHECK(link_bus_failed(&b, LINK_ADDR_U1501, true, true) == LINK_BUS_RECOVER, "... so it is not logged again");
    link_bus_good(&b, LINK_ADDR_U1501);
    CHECK(link_bus_failed(&b, LINK_ADDR_U1501, true, true) == LINK_BUS_RECOVER_LOG, "after a good answer it is");
}

// The video standard for the CIA controllers' TOD clocks (#293).
static void test_settings(void) {
    all_good();
    CHECK(ct_settings(&link, SV_RUN_ALL, true) == SV_PASS, "NTSC: %s", log_text);
    CHECK(target[1].regs[LINK_REG_SETTINGS] == LINK_SETTINGS_NTSC && target[2].regs[LINK_REG_SETTINGS] == LINK_SETTINGS_NTSC,
          "both CIAs have it");
    CHECK(!strcmp(log_text, "controllers: cia1 set to NTSC\ncontrollers: cia2 set to NTSC\n"), "log: %s", log_text);
    CHECK(target[0].reads == 0, "U1401 has no settings and is not asked");
    // PAL is written too: a CIA that was not restarted may still have NTSC.
    CHECK(ct_settings(&link, SV_RUN_ALL, false) == SV_PASS && !target[1].regs[LINK_REG_SETTINGS] &&
              !target[2].regs[LINK_REG_SETTINGS], "back to PAL");

    for (unsigned i = 1; i < 3; i++) {
        const unsigned other = 3 - i;
        // Lost transfers and a dropped write: again, up to CT_TRIES times.
        all_good();
        target[i].lose = CT_TRIES - 1;
        CHECK(ct_settings(&link, SV_RUN_ALL, true) == SV_PASS && target[i].regs[LINK_REG_SETTINGS], "%u: lost transfers", i);
        all_good();
        target[i].deaf = CT_TRIES - 1;
        CHECK(ct_settings(&link, SV_RUN_ALL, true) == SV_PASS && target[i].writes == CT_TRIES, "%u: dropped writes", i);
        // One that never takes it, or does not answer: logged, and the
        // other still gets it.
        for (unsigned absent = 0; absent < 2; absent++) {
            all_good();
            target[i].deaf = absent ? 0 : 100;
            target[i].present = !absent;
            CHECK(ct_settings(&link, SV_RUN_ALL, true) == SV_FAIL && target[i].writes == CT_TRIES, "%u: fails", i);
            char want[64];
            snprintf(want, sizeof(want), "controllers: cia%u did not take the setting NTSC\n", i);
            CHECK(strstr(log_text, want), "%u: log: %s", i, log_text);
            CHECK(target[other].regs[LINK_REG_SETTINGS] == LINK_SETTINGS_NTSC, "%u: the other one has it", i);
        }
        // Not running (bring-up): left alone.
        all_good();
        CHECK(ct_settings(&link, (uint8_t)(SV_RUN_ALL & ~(1u << i)), true) == SV_PASS && target[i].writes == 0,
              "%u: written although its RUN line is low", i);
    }
}

int main(void) {
    test_absent_log();
    test_table();
    test_ready();
    test_poll_rate();
    test_ready_log();
    test_versions();
    test_target();
    test_build_id();
    test_roms();
    test_settings();
    test_clear_ram();
    test_clear_never_late();
    test_link_bus();
    printf("controllers_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
