// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the launcher service, see launch_hw.h.

#include "hardware/i2c.h"
#include "hw.h"
#include "launch_hw.h"
#include "pico/time.h"

// A chunk is 262 bytes, about 6.5 ms at 400 kHz; U1401 may stretch the
// clock (#229 asks for a bound of 10 ms). A write_read is two transfers, so
// it takes at most 50 ms. The watchdog (HW_WATCHDOG_MS) is fed before each
// call, as an answer to the launcher takes many of them in one pass of the
// main loop. After a timeout the bus is freed (hw_link_failed()): its STOP
// ends the block that U1401 was receiving, and U1401 drops a block that is
// too short. The load then ends with LINK ERROR.
#define LINK_TIMEOUT_US 25000u

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    hw_watchdog_feed();
    const int n = i2c_write_timeout_us(i2c0, addr, buf, len, false, LINK_TIMEOUT_US);
    if (n == (int)len) {
        return 0;
    }
    hw_link_failed(addr, n);
    return -1;
}

static int link_write_read(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    (void)ctx;
    hw_watchdog_feed();
    int n = i2c_write_timeout_us(i2c0, addr, w, wlen, true, LINK_TIMEOUT_US);
    if (n == (int)wlen) {
        n = i2c_read_timeout_us(i2c0, addr, r, rlen, false, LINK_TIMEOUT_US);
        if (n == (int)rlen) {
            hw_link_good(addr);
            return 0;
        }
    }
    hw_link_failed(addr, n);
    return -1;
}

static void link_wait_ms(void *ctx, uint32_t ms) {
    (void)ctx;
    sleep_ms(ms);
}

extern "C" const ul_link_t launch_hw_link = {link_write, link_write_read, nullptr, UL_ADDR, link_wait_ms};
