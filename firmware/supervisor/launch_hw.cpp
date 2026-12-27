// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the launcher service, see launch_hw.h.

#include "hardware/i2c.h"
#include "launch_hw.h"
#include "pico/platform.h"
#include "pico/time.h"

// A chunk is 262 bytes, about 6.5 ms at 400 kHz; U1401 may stretch the
// clock (#229 asks for a bound of 10 ms).
#define LINK_TIMEOUT_US 25000u

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    const int n = i2c_write_timeout_us(i2c0, addr, buf, len, false, LINK_TIMEOUT_US);
    return n == (int)len ? 0 : -1;
}

static int link_write_read(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    (void)ctx;
    if (i2c_write_timeout_us(i2c0, addr, w, wlen, true, LINK_TIMEOUT_US) != (int)wlen) {
        return -1;
    }
    return i2c_read_timeout_us(i2c0, addr, r, rlen, false, LINK_TIMEOUT_US) == (int)rlen ? 0 : -1;
}

static void link_wait_ms(void *ctx, uint32_t ms) {
    (void)ctx;
    sleep_ms(ms);
}

extern "C" const ul_link_t launch_hw_link = {link_write, link_write_read, nullptr, UL_ADDR, link_wait_ms};
