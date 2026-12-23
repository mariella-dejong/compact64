// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the clock synthesizer library
// (firmware/libraries/Compact64Clock/src/c64clock.c) against a model of the
// MS5351M or Si5351A on I2C0. The model has a register file, the status
// register (SYS_INIT, LOL_A), bits that a part does not keep, a part that
// does not acknowledge, and a slave that holds SDA low until it is clocked.
// Time is simulated: each transfer takes 70 us, sleep_us() adds its time.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64clock.h"
#include "c64clock_regs.h"
#include "hardware/gpio.h"
#include "pico/error.h"
#include "pico/time.h"

#define NEVER 0xFFFFFFFFu
#define TRANSFER_US 70u

struct i2c_inst {
    int unused;
};
static struct i2c_inst bus0;
#define I2C (&bus0)

typedef struct {
    uint32_t now;
    bool present;          // answers at 0x60 at all
    uint32_t ack_from;     // no acknowledge before this time
    uint32_t init_until;   // SYS_INIT set until this time
    uint8_t reg[256];
    uint8_t ptr;
    uint8_t keep_mask[256];  // bits the part keeps; the others read as `fixed`
    uint8_t fixed[256];
    // LOL_A after a PLL reset: still clear (the old lock) for stale_us, then
    // set for lock_us, then clear; never clear with never_lock.
    uint32_t t_reset;
    uint32_t stale_us, lock_us;
    bool never_lock;
    bool locked_before;
    // A slave that holds SDA low: every transfer times out until it has seen
    // hold_clocks clocks on SCL.
    bool holding;
    unsigned hold_clocks, clocks_seen;
    bool scl_low, sda_low;  // driven low as GPIOs
    bool stop_seen;
    unsigned inits;
    // Every write, in order.
    uint8_t wreg[512], wval[512];
    unsigned writes;
} dev_t;

static dev_t d;

static void dev_reset(void) {
    memset(&d, 0, sizeof d);
    d.present = true;
    d.lock_us = 1500;
    d.t_reset = NEVER;
    memset(d.keep_mask, 0xFF, sizeof d.keep_mask);
}

// ---- Stand-ins for the Pico SDK ----

uint32_t time_us_32(void) {
    return d.now;
}

void sleep_us(uint64_t us) {
    d.now += (uint32_t)us;
}

static uint8_t status(void) {
    uint8_t s = 0;
    if (d.now < d.init_until) {
        s |= C64CLOCK_STATUS_SYS_INIT;
    }
    bool lol;
    if (d.t_reset == NEVER) {
        lol = true;
    } else {
        const uint32_t t = d.now - d.t_reset;
        if (t < d.stale_us) {
            lol = !d.locked_before;
        } else {
            lol = d.never_lock || t < d.stale_us + d.lock_us;
        }
    }
    if (lol) {
        s |= C64CLOCK_STATUS_LOL_A;
    }
    return s;
}

static int answer(unsigned timeout_us) {
    if (d.holding) {
        d.now += timeout_us;
        return PICO_ERROR_TIMEOUT;
    }
    d.now += TRANSFER_US;
    if (!d.present || d.now < d.ack_from) {
        return PICO_ERROR_GENERIC;
    }
    return 0;
}

unsigned i2c_init(i2c_inst_t *i2c, unsigned baud) {
    (void)i2c;
    d.inits++;
    return baud;
}

int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop,
                         unsigned timeout_us) {
    (void)i2c;
    (void)nostop;
    if (addr != C64CLOCK_ADDRESS) {
        return PICO_ERROR_GENERIC;
    }
    const int e = answer(timeout_us);
    if (e) {
        return e;
    }
    d.ptr = src[0];
    if (len == 2) {
        const uint8_t r = src[0], v = src[1];
        if (d.writes < sizeof d.wreg) {
            d.wreg[d.writes] = r;
            d.wval[d.writes] = v;
        }
        d.writes++;
        d.reg[r] = (uint8_t)((v & d.keep_mask[r]) | (d.fixed[r] & ~d.keep_mask[r]));
        if (r == 177 && (v & 0x20)) {
            d.locked_before = !(status() & C64CLOCK_STATUS_LOL_A);
            d.t_reset = d.now;
        }
    }
    return (int)len;
}

int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, unsigned timeout_us) {
    (void)i2c;
    (void)nostop;
    if (addr != C64CLOCK_ADDRESS) {
        return PICO_ERROR_GENERIC;
    }
    const int e = answer(timeout_us);
    if (e) {
        return e;
    }
    for (size_t i = 0; i < len; i++) {
        const uint8_t r = (uint8_t)(d.ptr + i);
        dst[i] = r == C64CLOCK_REG_STATUS ? status() : d.reg[r];
    }
    return (int)len;
}

void gpio_init(unsigned gpio) {
    (void)gpio;
}

void gpio_set_function(unsigned gpio, int fn) {
    (void)gpio;
    (void)fn;
}

void gpio_pull_up(unsigned gpio) {
    (void)gpio;
}

void gpio_put(unsigned gpio, bool value) {
    (void)gpio;
    if (value) {
        fprintf(stderr, "the bus clear drove GPIO%u high: the bus is open drain\n", gpio);
        exit(2);
    }
}

void gpio_set_dir(unsigned gpio, bool out) {
    if (gpio == C64CLOCK_SCL_PIN) {
        if (out && !d.scl_low && d.holding && ++d.clocks_seen >= d.hold_clocks) {
            d.holding = false;
        }
        d.scl_low = out;
    } else if (gpio == C64CLOCK_SDA_PIN) {
        if (!out && d.sda_low && !d.scl_low) {
            d.stop_seen = true;
        }
        d.sda_low = out;
    }
}

bool gpio_get(unsigned gpio) {
    if (gpio == C64CLOCK_SDA_PIN) {
        return !d.sda_low && !d.holding;
    }
    return !d.scl_low;
}

// ---- Checks ----

static unsigned checks, failed;

#define CHECK(cond, ...)                                                    \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) {                                                      \
            failed++;                                                       \
            printf("FAIL %s:%d: %s: ", __FILE__, __LINE__, current);        \
            printf(__VA_ARGS__);                                            \
            printf("\n");                                                   \
        }                                                                   \
    } while (0)

static const char *current = "";

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

static void program_sequence_is(const c64clock_write_t *p, size_t n) {
    CHECK(d.writes == n, "%u writes, expected %zu", d.writes, n);
    for (size_t i = 0; i < n && i < d.writes; i++) {
        CHECK(d.wreg[i] == p[i].reg && d.wval[i] == p[i].value, "write %zu is %u=0x%02X, expected %u=0x%02X", i,
              d.wreg[i], d.wval[i], p[i].reg, p[i].value);
    }
}

static void test_program(c64clock_standard_t std, const c64clock_write_t *p, size_t n) {
    current = std == C64CLOCK_PAL ? "PAL on an Si5351A" : "NTSC on an Si5351A";
    dev_reset();
    c64clock_report_t r;
    const c64clock_error_t e = c64clock_program(I2C, std, &r);
    CHECK(e == C64CLOCK_OK, "error %s at %u", c64clock_error_name(e), r.reg);
    CHECK(r.mismatches == 0, "%u mismatches", r.mismatches);
    program_sequence_is(p, n);
    CHECK(d.reg[3] == C64CLOCK_OUTPUT_DISABLE, "outputs 0x%02X after programming", d.reg[3]);
    CHECK(r.lock_us >= d.lock_us && r.lock_us <= d.lock_us + 300, "lock_us %u, model %u", r.lock_us, d.lock_us);
    CHECK(c64clock_verify(I2C, std, &r) == C64CLOCK_OK, "verify %s", c64clock_error_name(r.error));
    const c64clock_standard_t other = std == C64CLOCK_PAL ? C64CLOCK_NTSC : C64CLOCK_PAL;
    CHECK(c64clock_verify(I2C, other, &r) == C64CLOCK_MISMATCH, "verify against the other standard: %s",
          c64clock_error_name(r.error));
}

// The 10-pin MS5351M may not keep the bits of outputs it does not have:
// CLK6_PDN and CLK7_PDN (bit 7 of 22 and 23) and the disable state of CLK3
// (bits 7:6 of 24). The review of #231 found that a whole-byte compare would
// stop the board.
static void test_unbonded_bits(void) {
    current = "MS5351M without CLK3 to CLK7 bits";
    for (int fixed = 0; fixed <= 1; fixed++) {
        dev_reset();
        d.keep_mask[22] = 0x7F;
        d.keep_mask[23] = 0x7F;
        d.keep_mask[24] = 0x3F;
        d.fixed[22] = d.fixed[23] = fixed ? 0x80 : 0x00;
        d.fixed[24] = fixed ? 0xC0 : 0x00;
        c64clock_report_t r;
        CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "fixed=%d: %s at %u", fixed,
              c64clock_error_name(r.error), r.reg);
        CHECK(c64clock_program(I2C, C64CLOCK_NTSC, &r) == C64CLOCK_OK, "NTSC fixed=%d: %s at %u", fixed,
              c64clock_error_name(r.error), r.reg);
    }

    current = "FBA_INT reads back wrong";
    dev_reset();
    d.keep_mask[22] = 0xBF;
    d.fixed[22] = 0x40;
    c64clock_report_t r;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_MISMATCH, "%s", c64clock_error_name(r.error));
    CHECK(r.reg == 22 && r.mismatches == 1, "reg %u, %u mismatches", r.reg, r.mismatches);

    current = "a multisynth register reads back wrong";
    dev_reset();
    d.keep_mask[26] = 0x0F;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_MISMATCH, "%s", c64clock_error_name(r.error));
    CHECK(r.reg == 26 && r.expected == 0xF4 && r.got == 0x04, "reg %u expected 0x%02X got 0x%02X", r.reg,
          r.expected, r.got);

    // Reserved bits and the Si5351C's CLKIN_DIV (15, 28, 44, 52, 60, 165 to
    // 167, 183) are not compared either: read back as 0 or as 1, the
    // program still passes.
    static const struct {
        uint8_t reg, keep;
    } reserved[] = {{15, 0x0C}, {28, 0x03}, {44, 0x7F}, {52, 0x7F}, {60, 0x7F},
                    {165, 0x7F}, {166, 0x7F}, {167, 0x7F}, {183, 0xC0}};
    for (int fixed = 0; fixed <= 1; fixed++) {
        current = fixed ? "reserved bits read as 1" : "reserved bits read as 0";
        dev_reset();
        for (size_t i = 0; i < sizeof reserved / sizeof reserved[0]; i++) {
            d.keep_mask[reserved[i].reg] = reserved[i].keep;
            d.fixed[reserved[i].reg] = fixed ? (uint8_t)~reserved[i].keep : 0x00;
        }
        CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "PAL: %s at %u", c64clock_error_name(r.error),
              r.reg);
        CHECK(c64clock_program(I2C, C64CLOCK_NTSC, &r) == C64CLOCK_OK, "NTSC: %s at %u", c64clock_error_name(r.error),
              r.reg);
    }
    // A functional bit among them still counts: XTAL_CL of 183.
    current = "XTAL_CL reads back wrong";
    dev_reset();
    d.keep_mask[183] = 0x7F;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_MISMATCH && r.reg == 183, "%s at %u",
          c64clock_error_name(r.error), r.reg);
    current = "PLLA_SRC reads back wrong";
    dev_reset();
    d.keep_mask[15] = 0xFB;
    d.fixed[15] = 0x04;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_MISMATCH && r.reg == 15, "%s at %u",
          c64clock_error_name(r.error), r.reg);

    current = "the CLK3 to CLK7 controls are not checked";
    dev_reset();
    d.keep_mask[19] = d.keep_mask[20] = d.keep_mask[21] = d.keep_mask[25] = 0x00;
    d.fixed[19] = d.fixed[20] = d.fixed[21] = d.fixed[25] = 0x5A;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "%s at %u", c64clock_error_name(r.error), r.reg);
}

static void test_power_up(void) {
    c64clock_report_t r;

    current = "no acknowledge for 20 ms, then SYS_INIT for 10 ms";
    dev_reset();
    d.ack_from = 20000;
    d.init_until = 30000;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "%s at %u", c64clock_error_name(r.error), r.reg);
    CHECK(d.writes > 0 && d.now >= 30000, "programmed at %u us", d.now);

    current = "no device";
    dev_reset();
    d.present = false;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_NO_ANSWER, "%s", c64clock_error_name(r.error));
    CHECK(r.reg == C64CLOCK_REG_STATUS, "reg %u", r.reg);
    CHECK(d.now >= 100000 && d.now <= 101000, "gave up after %u us", d.now);
    CHECK(d.writes == 0, "%u writes", d.writes);

    current = "SYS_INIT stays set";
    dev_reset();
    d.init_until = NEVER;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_NOT_READY, "%s", c64clock_error_name(r.error));
    CHECK(r.status & C64CLOCK_STATUS_SYS_INIT, "status 0x%02X", r.status);
    CHECK(d.now <= 101000, "gave up after %u us", d.now);

    current = "no acknowledge after the power-up wait";
    dev_reset();
    CHECK(c64clock_set_outputs(I2C, true, &r) == C64CLOCK_OK, "%s", c64clock_error_name(r.error));
    d.present = false;
    const uint32_t t0 = d.now;
    CHECK(c64clock_set_outputs(I2C, true, &r) == C64CLOCK_NO_ANSWER, "%s", c64clock_error_name(r.error));
    CHECK(d.now - t0 < 1000, "set_outputs waited %u us", d.now - t0);
    CHECK(c64clock_verify(I2C, C64CLOCK_PAL, &r) == C64CLOCK_NO_ANSWER, "verify %s", c64clock_error_name(r.error));
}

static void test_lock(void) {
    c64clock_report_t r;

    current = "PLLA never locks";
    dev_reset();
    d.never_lock = true;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_NO_LOCK, "%s", c64clock_error_name(r.error));
    CHECK(r.status & C64CLOCK_STATUS_LOL_A, "status 0x%02X", r.status);
    CHECK(d.now <= 205000, "the whole call took %u us", d.now);

    current = "reprogramming: LOL_A clear for 300 us after the reset";
    dev_reset();
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "first %s", c64clock_error_name(r.error));
    d.stale_us = 300;
    d.lock_us = 2000;
    CHECK(c64clock_program(I2C, C64CLOCK_NTSC, &r) == C64CLOCK_OK, "%s", c64clock_error_name(r.error));
    CHECK(r.lock_us >= 2000 && r.lock_us <= 2300, "lock_us %u, model 2000", r.lock_us);

    current = "reprogramming: LOL_A never seen set";
    dev_reset();
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "first %s", c64clock_error_name(r.error));
    d.stale_us = 5000;
    d.lock_us = 0;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "%s", c64clock_error_name(r.error));
    CHECK(r.lock_us >= 1000 && r.lock_us <= 1500, "lock_us %u: the time waited for LOL_A", r.lock_us);
}

static void test_bus(void) {
    c64clock_report_t r;

    current = "bus_init clears a held bus";
    dev_reset();
    d.holding = true;
    d.hold_clocks = 5;
    c64clock_bus_init(I2C, 400000);
    CHECK(!d.holding && d.clocks_seen == 5, "holding %d after %u clocks", d.holding, d.clocks_seen);
    CHECK(d.stop_seen, "no stop condition");
    CHECK(!d.scl_low && !d.sda_low, "lines left driven low");
    CHECK(d.inits == 1, "%u i2c_init calls", d.inits);

    current = "a free bus gets no clocks";
    dev_reset();
    c64clock_bus_init(I2C, 400000);
    CHECK(d.clocks_seen == 0, "%u clocks", d.clocks_seen);

    current = "bus timeout, then the retry works";
    dev_reset();
    c64clock_bus_init(I2C, 400000);
    d.holding = true;
    d.hold_clocks = 9;
    d.clocks_seen = 0;
    d.stop_seen = false;
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_BUS_TIMEOUT, "%s", c64clock_error_name(r.error));
    CHECK(!d.holding && d.clocks_seen == 9 && d.stop_seen, "holding %d, %u clocks, stop %d", d.holding,
          d.clocks_seen, d.stop_seen);
    CHECK(d.inits == 2, "%u i2c_init calls", d.inits);
    CHECK(c64clock_program(I2C, C64CLOCK_PAL, &r) == C64CLOCK_OK, "retry %s", c64clock_error_name(r.error));

    current = "a slave that never lets go";
    dev_reset();
    c64clock_bus_init(I2C, 400000);
    d.holding = true;
    d.hold_clocks = 100;
    d.clocks_seen = 0;
    CHECK(c64clock_set_outputs(I2C, false, &r) == C64CLOCK_BUS_TIMEOUT, "%s", c64clock_error_name(r.error));
    // Nine clocks, and SCL low once more for the stop condition.
    CHECK(d.clocks_seen == 10, "%u clocks: the clear gives up after 9", d.clocks_seen);
}

static void test_outputs(void) {
    c64clock_report_t r;
    current = "outputs";
    dev_reset();
    CHECK(c64clock_set_outputs(I2C, true, &r) == C64CLOCK_OK && d.reg[3] == C64CLOCK_OUTPUT_ENABLE, "on: %s 0x%02X",
          c64clock_error_name(r.error), d.reg[3]);
    CHECK(c64clock_set_outputs(I2C, false, NULL) == C64CLOCK_OK && d.reg[3] == C64CLOCK_OUTPUT_DISABLE, "off 0x%02X",
          d.reg[3]);
    // The 10-pin part may not keep the enables of CLK3 to CLK7 (bits 7:3):
    // read back as 0 or as 1, on and off still pass (review of #252).
    for (int fixed = 0; fixed <= 1; fixed++) {
        d.keep_mask[3] = 0x07;
        d.fixed[3] = fixed ? 0xF8 : 0x00;
        CHECK(c64clock_set_outputs(I2C, true, &r) == C64CLOCK_OK, "on, CLK3 to CLK7 not kept (fixed=%d): %s got 0x%02X",
              fixed, c64clock_error_name(r.error), d.reg[3]);
        CHECK(c64clock_set_outputs(I2C, false, &r) == C64CLOCK_OK, "off, CLK3 to CLK7 not kept (fixed=%d): %s", fixed,
              c64clock_error_name(r.error));
    }
    // An enable of CLK0 to CLK2 that does not stick is still a mismatch.
    d.keep_mask[3] = 0xFE;
    d.fixed[3] = 0x00;
    CHECK(c64clock_set_outputs(I2C, false, &r) == C64CLOCK_MISMATCH, "%s", c64clock_error_name(r.error));
    CHECK(r.reg == 3 && r.expected == 0xFF && r.got == 0xFE, "reg %u expected 0x%02X got 0x%02X", r.reg, r.expected,
          r.got);
    d.keep_mask[3] = 0xFB;
    d.fixed[3] = 0x04;
    CHECK(c64clock_set_outputs(I2C, true, &r) == C64CLOCK_MISMATCH && r.got == 0xFC, "%s got 0x%02X",
          c64clock_error_name(r.error), r.got);
}

static void test_misc(void) {
    c64clock_report_t r;
    current = "names and parsing";
    dev_reset();
    CHECK(c64clock_program(I2C, (c64clock_standard_t)2, &r) == C64CLOCK_BAD_STANDARD, "%s",
          c64clock_error_name(r.error));
    CHECK(d.writes == 0, "%u writes", d.writes);
    CHECK(c64clock_frequencies((c64clock_standard_t)2) == NULL, "frequencies of standard 2");
    CHECK(c64clock_frequencies(C64CLOCK_PAL)->phi0.hz == 985249, "PAL PHI0 %u",
          c64clock_frequencies(C64CLOCK_PAL)->phi0.hz);
    c64clock_standard_t s = C64CLOCK_NTSC;
    CHECK(c64clock_parse_standard("pal", &s) && s == C64CLOCK_PAL, "pal");
    CHECK(c64clock_parse_standard("Ntsc", &s) && s == C64CLOCK_NTSC, "Ntsc");
    CHECK(!c64clock_parse_standard("PALN", &s) && s == C64CLOCK_NTSC, "PALN");
    CHECK(!c64clock_parse_standard(NULL, &s), "NULL");
    CHECK(strcmp(c64clock_standard_name(C64CLOCK_PAL), "PAL") == 0, "name");
    for (int e = C64CLOCK_OK; e <= C64CLOCK_BAD_STANDARD; e++) {
        CHECK(strcmp(c64clock_error_name((c64clock_error_t)e), "?") != 0, "error %d has no name", e);
    }
}

int main(void) {
    test_program(C64CLOCK_PAL, C64CLOCK_PAL_PROGRAM, COUNT(C64CLOCK_PAL_PROGRAM));
    test_program(C64CLOCK_NTSC, C64CLOCK_NTSC_PROGRAM, COUNT(C64CLOCK_NTSC_PROGRAM));
    test_unbonded_bits();
    test_power_up();
    test_lock();
    test_bus();
    test_outputs();
    test_misc();
    printf("%u checks, %u failed\n", checks, failed);
    return failed ? 1 : 0;
}
