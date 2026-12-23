// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the launcher service, see launch_hw.h.

#include <Compact64Sd.h>

#include "hardware/i2c.h"
#include "launch_hw.h"
#include "tape_hw.h"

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

extern "C" const ul_link_t launch_hw_link = {link_write, link_write_read, nullptr, UL_ADDR};

static c64sd_bus_t bus;
static c64sd_card_t card;
static c64sd_blockdev_t dev;
static c64sd_detect_t detect;
static FATFS fs;
static bool mounted;
static bool removed;  // taken out, not unmounted yet

void launch_hw_init(void) {
    c64sd_rp2350_init(&bus);
    c64sd_detect_init(&detect, C64SD_DEBOUNCE_MS);
}

static void unmount(void) {
    tape_hw_card_gone();  // the Datasette's image is open on the card (#100)
    if (mounted) {
        f_unmount("");
        mounted = false;
    }
    c64sd_disk_attach(nullptr);
    c64sd_eject(&card);
}

FRESULT launch_hw_mount(void *ctx) {
    (void)ctx;
    if (mounted) {
        return FR_OK;
    }
    if (!c64sd_rp2350_card_in()) {
        return FR_NOT_READY;
    }
    if (c64sd_init(&card, &bus, C64SD_FAST_HZ) != C64SD_OK) {
        return FR_NOT_READY;
    }
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    const FRESULT r = f_mount(&fs, "", 1);
    if (r != FR_OK) {
        f_unmount("");  // FatFs keeps fs registered after a failed mount
        c64sd_disk_attach(nullptr);
        return r;
    }
    mounted = true;
    return FR_OK;
}

void launch_hw_poll(uint32_t now_ms) {
    if (c64sd_detect_update(&detect, c64sd_rp2350_card_in(), now_ms) == C64SD_DETECT_REMOVED) {
        removed = true;
    }
    // f_unmount is not covered by FatFs's own locking (c64sd_lock.h); the
    // main loop does not wait for the lock.
    if (removed && c64sd_lock_try()) {
        unmount();
        removed = false;
        c64sd_unlock();
    }
}

bool launch_hw_mounted(void) {
    return mounted;
}
