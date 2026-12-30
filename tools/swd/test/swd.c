// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of Compact64Swd (#343) against the model in target.c.

#include <stdio.h>
#include <string.h>

#include "target.h"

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
#define OK(e)                                                       \
    do {                                                            \
        const c64swd_error_t e_ = (e);                              \
        CHECK(e_ == C64SWD_OK, #e ": %s", c64swd_error_name(e_));   \
    } while (0)

static target_t t;
static c64swd_t d;

// The rules of the line and of the registers, for the model used so far.
static void rules(void) { CHECK(t.violations == 0, "%u violations, first: %s", t.violations, t.first_violation); }

static void fresh(void) {
    rules();
    memset(&t, 0, sizeof(t));
    t.present = true;
    t.restart_ms = 5;
    target_reset(&t);
    c64swd_pins_t pins;
    target_pins(&t, &pins);
    c64swd_init(&d, &pins);
}

static void test_connect(void) {
    fresh();
    OK(c64swd_connect(&d));
    CHECK(d.dpidr == 0x4C013477u, "DPIDR 0x%08x", d.dpidr);
    OK(c64swd_connect(&d));  // again, from the SWD state
    target_reset(&t);        // RUN: dormant again
    uint32_t v;
    CHECK(c64swd_read32(&d, RAM_BASE, &v) == C64SWD_NO_ANSWER, "a dormant port answers");
    OK(c64swd_connect(&d));
    c64swd_release(&d);
    CHECK(!t.host_drives, "released");
    t.present = false;
    CHECK(c64swd_connect(&d) == C64SWD_NO_ANSWER, "RUN low");
    fresh();
    t.no_power = true;
    CHECK(c64swd_connect(&d) == C64SWD_TIMEOUT, "no power-up");
}

static void test_memory(void) {
    static uint32_t a[1500], b[1500];
    for (unsigned busy = 0; busy < 4; busy += 3) {
        fresh();
        t.busy = busy;
        OK(c64swd_connect(&d));
        for (unsigned i = 0; i < 1500; i++) {
            a[i] = i * 0x9E3779B9u ^ i << 7;
        }
        // Across several 1 KB blocks, from places inside one.
        static const struct { unsigned at, n; } parts[] = {{0, 1}, {1, 255}, {255, 2}, {3, 1500}, {256, 256}, {1023, 514}};
        for (unsigned p = 0; p < sizeof(parts) / sizeof(parts[0]); p++) {
            memset(t.ram, 0x55, sizeof(t.ram));
            memset(b, 0, sizeof(b));
            const uint32_t at = RAM_BASE + 4u * parts[p].at;
            OK(c64swd_write(&d, at, a, parts[p].n));
            CHECK(!memcmp(&t.ram[parts[p].at], a, 4u * parts[p].n), "part %u written", p);
            CHECK((parts[p].at == 0 || t.ram[parts[p].at - 1] == 0x55555555u) &&
                      t.ram[parts[p].at + parts[p].n] == 0x55555555u, "part %u: nothing beside it", p);
            OK(c64swd_read(&d, at, b, parts[p].n));
            CHECK(!memcmp(a, b, 4u * parts[p].n), "part %u read", p);
        }
        CHECK(busy == 0 || d.waits > 0, "WAIT was played");
    }
    CHECK(c64swd_write32(&d, RAM_BASE + 2, 0) == C64SWD_ALIGN, "not aligned");
    OK(c64swd_write(&d, RAM_BASE, a, 0));
}

static void test_errors(void) {
    fresh();
    OK(c64swd_connect(&d));
    uint32_t v = 0;
    // A bus error, on a read, and in and at the end of a write; the next
    // access works.
    CHECK(c64swd_read32(&d, 0x60000000u, &v) == C64SWD_FAULT, "read fault");
    OK(c64swd_write32(&d, RAM_BASE, 0x12345678u));
    CHECK(c64swd_write32(&d, 0x60000000u, 1) == C64SWD_FAULT, "write fault");
    const uint32_t two[2] = {1, 2};
    CHECK(c64swd_write(&d, RAM_BASE + 4u * RAM_WORDS - 4u, two, 2) == C64SWD_FAULT, "past the end");
    OK(c64swd_read32(&d, RAM_BASE, &v));
    CHECK(v == 0x12345678u && d.faults == 3, "0x%08x, %u faults", v, d.faults);
    // Wrong parity: reported, and the read can be repeated.
    t.flip_parity = 1;
    CHECK(c64swd_read32(&d, RAM_BASE, &v) == C64SWD_PARITY, "parity");
    OK(c64swd_read32(&d, RAM_BASE, &v));
    CHECK(v == 0x12345678u, "0x%08x", v);
    // An access that never ends is given up and aborted.
    t.stuck = true;
    CHECK(c64swd_read32(&d, RAM_BASE, &v) == C64SWD_WAIT, "stuck");
    OK(c64swd_read32(&d, RAM_BASE, &v));
    // The target goes away in the middle, and comes back.
    t.present = false;
    CHECK(c64swd_read32(&d, RAM_BASE, &v) == C64SWD_NO_ANSWER, "gone");
    t.present = true;
    target_reset(&t);
    OK(c64swd_connect(&d));
    OK(c64swd_read32(&d, RAM_BASE, &v));
}

static void test_cores(void) {
    fresh();
    OK(c64swd_connect(&d));
    OK(c64swd_rescue(&d));
    CHECK(t.rescues == 1, "%u rescue resets", t.rescues);
    bool stopped;
    for (unsigned c = 0; c < 2; c++) {
        OK(c64swd_stopped(&d, c, &stopped));
        CHECK(!stopped, "core %u runs", c);
        OK(c64swd_halt(&d, c));
        OK(c64swd_stopped(&d, c, &stopped));
        CHECK(stopped && t.core[c].halted, "core %u halted", c);
    }
    OK(c64swd_start(&d, 0, RAM_BASE + 0x101u, RAM_BASE + 0x2000u));
    CHECK(!t.core[0].halted && t.core[0].debug && t.core[0].maskints, "core 0 runs, interrupts masked");
    CHECK(t.core[0].reg[15] == RAM_BASE + 0x100u && t.core[0].reg[13] == RAM_BASE + 0x2000u &&
              t.core[0].reg[16] == 0x01000000u, "PC 0x%08x, SP 0x%08x, xPSR 0x%08x", t.core[0].reg[15],
          t.core[0].reg[13], t.core[0].reg[16]);
    CHECK(t.core[1].halted, "core 1 stays halted");
    // The memory works while the core runs.
    uint32_t v;
    OK(c64swd_write32(&d, RAM_BASE + 64, 77));
    OK(c64swd_read32(&d, RAM_BASE + 64, &v));
    CHECK(v == 77, "%u", v);
    t.core[0].lockup = true;
    OK(c64swd_stopped(&d, 0, &stopped));
    CHECK(stopped, "a locked-up core counts as stopped");
    // A slow restart, and one that never comes back.
    t.restart_ms = 150;
    OK(c64swd_rescue(&d));
    t.restart_ms = 100000;
    const c64swd_error_t e = c64swd_rescue(&d);
    CHECK(e == C64SWD_TIMEOUT, "%s", c64swd_error_name(e));
}

int main(void) {
    test_connect();
    test_memory();
    test_errors();
    test_cores();
    rules();
    printf("swd: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
