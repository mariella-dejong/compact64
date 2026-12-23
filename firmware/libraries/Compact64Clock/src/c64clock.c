// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors

#include "c64clock.h"

#include <stddef.h>

#include "c64clock_regs.h"
#include "hardware/gpio.h"
#include "pico/error.h"
#include "pico/time.h"

_Static_assert(C64CLOCK_I2C_ADDRESS == C64CLOCK_ADDRESS, "c64clock_regs.h and c64clock.h disagree on the address");

// One register access takes about 70 us at 400 kHz and 300 us at 100 kHz.
#define TRANSFER_TIMEOUT_US 5000u
// The Si5351A datasheet gives no figures for these; both are generous.
#define READY_TIMEOUT_US 100000u
#define LOCK_TIMEOUT_US 100000u
// After the PLL reset, LOL_A may still show the old lock for a moment: the
// lock time is counted from when it is first seen set, within this time.
#define UNLOCK_SEEN_US 1000u
// Bus clear: SCL half period as a GPIO, about 100 kHz.
#define CLEAR_HALF_US 5u

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))

typedef struct {
    const c64clock_write_t *program;
    size_t program_n;
    const c64clock_expect_t *expect;
    size_t expect_n;
    c64clock_frequencies_t freq;
} standard_t;

#define HZ(std, name) \
    {C64CLOCK_##std##_##name##_HZ_NUM, C64CLOCK_##std##_##name##_HZ_DEN, C64CLOCK_##std##_##name##_HZ}
#define STANDARD(std)                                                                          \
    {C64CLOCK_##std##_PROGRAM, COUNT(C64CLOCK_##std##_PROGRAM), C64CLOCK_##std##_EXPECT,       \
     COUNT(C64CLOCK_##std##_EXPECT), {HZ(std, COLOUR), HZ(std, DOT), HZ(std, SYNC), HZ(std, PHI0)}}

static const standard_t standards[] = {
    [C64CLOCK_PAL] = STANDARD(PAL),
    [C64CLOCK_NTSC] = STANDARD(NTSC),
};

static const standard_t *find(c64clock_standard_t standard) {
    return (unsigned)standard < COUNT(standards) ? &standards[standard] : NULL;
}

static c64clock_error_t transfer_error(int result) {
    return result == PICO_ERROR_TIMEOUT ? C64CLOCK_BUS_TIMEOUT : C64CLOCK_NO_ANSWER;
}

static c64clock_error_t fail(c64clock_report_t *report, c64clock_error_t error, uint8_t reg) {
    if (report->error == C64CLOCK_OK) {
        report->error = error;
        report->reg = reg;
    }
    return error;
}

static c64clock_error_t write_reg(i2c_inst_t *i2c, uint8_t reg, uint8_t value) {
    const uint8_t buf[2] = {reg, value};
    const int n = i2c_write_timeout_us(i2c, C64CLOCK_ADDRESS, buf, 2, false, TRANSFER_TIMEOUT_US);
    return n == 2 ? C64CLOCK_OK : transfer_error(n);
}

c64clock_error_t c64clock_read(i2c_inst_t *i2c, uint8_t reg, uint8_t *value) {
    int n = i2c_write_timeout_us(i2c, C64CLOCK_ADDRESS, &reg, 1, true, TRANSFER_TIMEOUT_US);
    if (n != 1) {
        return transfer_error(n);
    }
    n = i2c_read_timeout_us(i2c, C64CLOCK_ADDRESS, value, 1, false, TRANSFER_TIMEOUT_US);
    return n == 1 ? C64CLOCK_OK : transfer_error(n);
}

// Polls register 0 until the bits in `mask` are clear; returns the time it
// took in `took_us`. With `nak_is_busy`, a missing acknowledge counts as
// "not clear yet" until the timeout: a part may not answer while it powers up.
static c64clock_error_t wait_clear(i2c_inst_t *i2c, uint8_t mask, uint32_t timeout_us, c64clock_error_t on_timeout,
                                   c64clock_report_t *report, uint32_t *took_us, bool nak_is_busy) {
    const uint32_t t0 = time_us_32();
    for (;;) {
        const c64clock_error_t e = c64clock_read(i2c, C64CLOCK_REG_STATUS, &report->status);
        const uint32_t dt = time_us_32() - t0;
        if (e == C64CLOCK_NO_ANSWER && nak_is_busy && dt <= timeout_us) {
            sleep_us(100);
            continue;
        }
        if (e != C64CLOCK_OK) {
            return fail(report, e, C64CLOCK_REG_STATUS);
        }
        if (!(report->status & mask)) {
            if (took_us) {
                *took_us = dt;
            }
            return C64CLOCK_OK;
        }
        if (dt > timeout_us) {
            return fail(report, on_timeout, C64CLOCK_REG_STATUS);
        }
        sleep_us(100);
    }
}

static void clear_report(c64clock_report_t *report) {
    *report = (c64clock_report_t){0};
}

static uint32_t bus_baud;

// The standard bus clear: with the pins as open-drain GPIOs, up to 9 clocks
// on SCL until a slave that holds SDA low lets go, then a stop condition.
static void bus_clear(void) {
    const unsigned scl = C64CLOCK_SCL_PIN, sda = C64CLOCK_SDA_PIN;
    gpio_init(scl);
    gpio_init(sda);
    gpio_pull_up(scl);
    gpio_pull_up(sda);
    gpio_put(scl, false);
    gpio_put(sda, false);
    gpio_set_dir(sda, GPIO_IN);  // released
    gpio_set_dir(scl, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
    for (unsigned i = 0; i < 9 && !gpio_get(sda); i++) {
        gpio_set_dir(scl, GPIO_OUT);  // low
        sleep_us(CLEAR_HALF_US);
        gpio_set_dir(scl, GPIO_IN);
        sleep_us(CLEAR_HALF_US);
    }
    // Stop: SDA low while SCL is high, then SDA released.
    gpio_set_dir(scl, GPIO_OUT);
    sleep_us(CLEAR_HALF_US);
    gpio_set_dir(sda, GPIO_OUT);
    sleep_us(CLEAR_HALF_US);
    gpio_set_dir(scl, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
    gpio_set_dir(sda, GPIO_IN);
    sleep_us(CLEAR_HALF_US);
}

static void bus_start(i2c_inst_t *i2c) {
    i2c_init(i2c, bus_baud);
    gpio_set_function(C64CLOCK_SDA_PIN, GPIO_FUNC_I2C);
    gpio_set_function(C64CLOCK_SCL_PIN, GPIO_FUNC_I2C);
    gpio_pull_up(C64CLOCK_SDA_PIN);
    gpio_pull_up(C64CLOCK_SCL_PIN);
}

void c64clock_bus_init(i2c_inst_t *i2c, uint32_t baud) {
    bus_baud = baud;
    bus_clear();
    bus_start(i2c);
}

void c64clock_bus_recover(i2c_inst_t *i2c) {
    if (bus_baud) {
        bus_clear();
        bus_start(i2c);
    }
}

static c64clock_error_t check(i2c_inst_t *i2c, const standard_t *s, c64clock_report_t *report) {
    for (size_t i = 0; i < s->expect_n; i++) {
        const c64clock_expect_t *w = &s->expect[i];
        uint8_t got;
        const c64clock_error_t e = c64clock_read(i2c, w->reg, &got);
        if (e != C64CLOCK_OK) {
            return fail(report, e, w->reg);
        }
        if ((got & w->mask) != w->value) {
            if (report->mismatches++ == 0) {
                fail(report, C64CLOCK_MISMATCH, w->reg);
                report->expected = w->value;
                report->got = got;
            }
        }
    }
    if (report->mismatches) {
        return C64CLOCK_MISMATCH;
    }
    return wait_clear(i2c, C64CLOCK_STATUS_LOL_A, 0, C64CLOCK_NO_LOCK, report, NULL, false);
}

// A transfer that timed out leaves the bus as it was: clear it, so that the
// next call (the caller's retry) starts on a free bus.
static c64clock_error_t recover_after(i2c_inst_t *i2c, c64clock_error_t e) {
    if (e == C64CLOCK_BUS_TIMEOUT) {
        c64clock_bus_recover(i2c);
    }
    return e;
}

static c64clock_error_t program(i2c_inst_t *i2c, const standard_t *s, c64clock_report_t *report) {
    c64clock_error_t e =
        wait_clear(i2c, C64CLOCK_STATUS_SYS_INIT, READY_TIMEOUT_US, C64CLOCK_NOT_READY, report, NULL, true);
    if (e != C64CLOCK_OK) {
        return e;
    }
    for (size_t i = 0; i < s->program_n; i++) {
        e = write_reg(i2c, s->program[i].reg, s->program[i].value);
        if (e != C64CLOCK_OK) {
            report->expected = s->program[i].value;
            return fail(report, e, s->program[i].reg);
        }
    }
    // The last write was the PLL reset. Count the lock time from when LOL_A
    // is first seen set (or from the reset, if it never is within 1 ms).
    uint32_t t0 = time_us_32();
    for (;;) {
        e = c64clock_read(i2c, C64CLOCK_REG_STATUS, &report->status);
        if (e != C64CLOCK_OK) {
            return fail(report, e, C64CLOCK_REG_STATUS);
        }
        if (report->status & C64CLOCK_STATUS_LOL_A) {
            t0 = time_us_32();
            break;
        }
        if (time_us_32() - t0 > UNLOCK_SEEN_US) {
            break;
        }
    }
    e = wait_clear(i2c, C64CLOCK_STATUS_LOL_A, LOCK_TIMEOUT_US, C64CLOCK_NO_LOCK, report, NULL, false);
    report->lock_us = time_us_32() - t0;
    if (e != C64CLOCK_OK) {
        return e;
    }
    return check(i2c, s, report);
}

c64clock_error_t c64clock_program(i2c_inst_t *i2c, c64clock_standard_t standard, c64clock_report_t *report) {
    c64clock_report_t local;
    report = report ? report : &local;
    clear_report(report);
    const standard_t *s = find(standard);
    if (!s) {
        return fail(report, C64CLOCK_BAD_STANDARD, 0);
    }
    return recover_after(i2c, program(i2c, s, report));
}

c64clock_error_t c64clock_verify(i2c_inst_t *i2c, c64clock_standard_t standard, c64clock_report_t *report) {
    c64clock_report_t local;
    report = report ? report : &local;
    clear_report(report);
    const standard_t *s = find(standard);
    if (!s) {
        return fail(report, C64CLOCK_BAD_STANDARD, 0);
    }
    return recover_after(i2c, check(i2c, s, report));
}

c64clock_error_t c64clock_set_outputs(i2c_inst_t *i2c, bool on, c64clock_report_t *report) {
    c64clock_report_t local;
    report = report ? report : &local;
    clear_report(report);
    const uint8_t value = on ? C64CLOCK_OUTPUT_ENABLE : C64CLOCK_OUTPUT_DISABLE;
    c64clock_error_t e = write_reg(i2c, C64CLOCK_REG_OUTPUT_ENABLE, value);
    if (e != C64CLOCK_OK) {
        return recover_after(i2c, fail(report, e, C64CLOCK_REG_OUTPUT_ENABLE));
    }
    uint8_t got;
    e = c64clock_read(i2c, C64CLOCK_REG_OUTPUT_ENABLE, &got);
    if (e != C64CLOCK_OK) {
        return recover_after(i2c, fail(report, e, C64CLOCK_REG_OUTPUT_ENABLE));
    }
    // Only the enables of CLK0 to CLK2: the 10-pin part has no CLK3 to
    // CLK7, and may not keep their bits.
    if ((got & C64CLOCK_OUTPUT_ENABLE_MASK) != (value & C64CLOCK_OUTPUT_ENABLE_MASK)) {
        report->mismatches = 1;
        report->expected = value;
        report->got = got;
        return fail(report, C64CLOCK_MISMATCH, C64CLOCK_REG_OUTPUT_ENABLE);
    }
    return C64CLOCK_OK;
}

const c64clock_frequencies_t *c64clock_frequencies(c64clock_standard_t standard) {
    const standard_t *s = find(standard);
    return s ? &s->freq : NULL;
}

const char *c64clock_standard_name(c64clock_standard_t standard) {
    switch (standard) {
    case C64CLOCK_PAL:
        return "PAL";
    case C64CLOCK_NTSC:
        return "NTSC";
    }
    return "?";
}

static bool equal_nocase(const char *a, const char *b) {
    for (; *a && *b; a++, b++) {
        const char ca = (*a >= 'a' && *a <= 'z') ? (char)(*a - 'a' + 'A') : *a;
        if (ca != *b) {
            return false;
        }
    }
    return *a == *b;
}

bool c64clock_parse_standard(const char *text, c64clock_standard_t *standard) {
    if (!text) {
        return false;
    }
    if (equal_nocase(text, "PAL")) {
        *standard = C64CLOCK_PAL;
        return true;
    }
    if (equal_nocase(text, "NTSC")) {
        *standard = C64CLOCK_NTSC;
        return true;
    }
    return false;
}

const char *c64clock_error_name(c64clock_error_t error) {
    switch (error) {
    case C64CLOCK_OK:
        return "ok";
    case C64CLOCK_NO_ANSWER:
        return "no-answer";
    case C64CLOCK_BUS_TIMEOUT:
        return "bus-timeout";
    case C64CLOCK_NOT_READY:
        return "not-ready";
    case C64CLOCK_NO_LOCK:
        return "no-lock";
    case C64CLOCK_MISMATCH:
        return "mismatch";
    case C64CLOCK_BAD_STANDARD:
        return "bad-standard";
    }
    return "?";
}
