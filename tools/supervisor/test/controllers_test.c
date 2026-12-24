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

#include "controllers.h"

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
    uint8_t regs[8];
    uint8_t roms[LINK_ROMS_LEN];
    unsigned lose;   // so many of the next transfers fail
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
    CHECK(reg + len <= LINK_REG_ERROR, "reads up to register 0x%02x: ERROR is cleared by a read",
          (unsigned)(reg + len - 1));
    memcpy(buf, &target[i].regs[reg], len);
    return 0;
}

static void log_line(const char *line) {
    strncat(log_text, line, sizeof(log_text) - strlen(log_text) - 2);
    strcat(log_text, "\n");
}

static int write_reg(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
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
    const uint8_t r[LINK_ROMS_LEN] = {flags, (uint8_t)~flags, 0x01, 0x23, 0x45, 0x67, 0x89, 0xAB, 0xCD, 0xEF};
    memcpy(target[0].roms, r, sizeof(r));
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

static void test_roms(void) {
    unsigned which = 9;
    all_good();
    CHECK(ct_roms(&link, &which) == SV_PASS && which == 0, "all valid: which=%u", which);
    CHECK(!strcmp(log_text, "roms: id=0123456789abcdef\n"), "log: %s", log_text);

    for (unsigned i = 0; i < 3; i++) {
        all_good();
        set_roms((uint8_t)(LINK_ROMS_ALL & ~(1u << i)));
        CHECK(ct_roms(&link, &which) == SV_FAIL && which == i + 1, "%u missing: which=%u", i, which);
        CHECK(strstr(log_text, "missing or invalid"), "log: %s", log_text);
        // A stub starts, and the log says so.
        all_good();
        set_roms((uint8_t)(LINK_ROMS_ALL | LINK_ROMS_STUB_BASIC << i));
        CHECK(ct_roms(&link, &which) == SV_PASS && which == 0, "%u a stub: which=%u", i, which);
        CHECK(strstr(log_text, "is a stub"), "log: %s", log_text);
    }
    all_good();
    set_roms(0);  // the bench build
    CHECK(ct_roms(&link, &which) == SV_FAIL && which == 1, "none: which=%u", which);

    all_good();
    target[0].lose = CT_TRIES - 1;
    CHECK(ct_roms(&link, &which) == SV_PASS, "lost transfers");
    all_good();
    target[0].present = false;
    CHECK(ct_roms(&link, &which) == SV_FAIL && which == 0, "no answer: which=%u", which);
    CHECK(target[0].reads == CT_TRIES, "%u tries", target[0].reads);
    all_good();
    memset(target[0].roms, 0xFF, sizeof(target[0].roms));  // no such register
    CHECK(ct_roms(&link, &which) == SV_FAIL && which == 0, "all 0xFF: which=%u", which);
}

static sv_result_t clear_step(bool start) {
    now += CT_CLEAR_POLL_MS;
    return ct_clear_ram(&link, start, now);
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
    CHECK(clear_step(false) == SV_PENDING, "idle");
    clr.requests = 0;
    CHECK(clear_step(false) == SV_PENDING && clr.requests == 1, "not asked again");

    // Not on the bus all the time.
    const unsigned reads = target[0].reads;
    for (uint32_t i = 1; i < CT_CLEAR_POLL_MS; i++) {
        CHECK(ct_clear_ram(&link, false, now + i) == SV_PENDING, "after %u ms", (unsigned)i);
    }
    CHECK(target[0].reads == reads, "asked again within %u ms", CT_CLEAR_POLL_MS);
}

int main(void) {
    test_absent_log();
    test_table();
    test_ready();
    test_poll_rate();
    test_ready_log();
    test_versions();
    test_roms();
    test_clear_ram();
    printf("controllers_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
