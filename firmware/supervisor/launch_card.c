// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card of the launcher service, see launch_card.h.

#include "launch_card.h"

#include <string.h>

#include "c64sd_lock.h"

// The bus's functions, passed on to the bus as given.
static void bus_select(void *ctx, bool on) {
    const launch_card_t *c = ctx;
    c->raw.select(c->raw.ctx, on);
}

static uint8_t bus_xfer(void *ctx, uint8_t out) {
    const launch_card_t *c = ctx;
    return c->raw.xfer(c->raw.ctx, out);
}

static void bus_read(void *ctx, uint8_t *buf, size_t n) {
    const launch_card_t *c = ctx;
    c->raw.read(c->raw.ctx, buf, n);
}

static void bus_write(void *ctx, const uint8_t *buf, size_t n) {
    const launch_card_t *c = ctx;
    c->raw.write(c->raw.ctx, buf, n);
}

static uint32_t bus_clock(void *ctx, uint32_t hz) {
    const launch_card_t *c = ctx;
    return c->raw.clock(c->raw.ctx, hz);
}

static uint32_t bus_millis(void *ctx) {
    const launch_card_t *c = ctx;
    c->keepalive();
    return c->raw.millis(c->raw.ctx);
}

void launch_card_init(launch_card_t *c, const c64sd_bus_t *bus, bool (*card_in)(void), void (*keepalive)(void)) {
    memset(c, 0, sizeof(*c));
    c->raw = *bus;
    c->bus.ctx = c;
    c->bus.select = bus_select;
    c->bus.xfer = bus_xfer;
    c->bus.read = bus_read;
    c->bus.write = bus_write;
    c->bus.clock = bus_clock;
    c->bus.millis = bus_millis;
    c->card_in = card_in;
    c->keepalive = keepalive;
    c64sd_detect_init(&c->detect, C64SD_DEBOUNCE_MS);
}

void launch_card_drop(launch_card_t *c) {
    if (c->unmounting) {
        c->unmounting();
    }
    if (c->mounted) {
        f_unmount("");
        c->mounted = false;
    }
    c64sd_disk_attach(NULL);
    c64sd_eject(&c->card);
    c->removed = false;
    c->generation++;
}

void launch_card_failed(launch_card_t *c) {
    if (!c->lent) {
        launch_card_drop(c);
    }
}

FRESULT launch_card_mount(launch_card_t *c) {
    if (c->lent) {
        return FR_NOT_READY;
    }
    if (c->removed) {
        // The card was taken out while the lock was busy: what is mounted
        // is not the card that is in now.
        launch_card_drop(c);
    }
    if (c->mounted) {
        return FR_OK;
    }
    if (!c->card_in()) {
        return FR_NOT_READY;
    }
    if (c64sd_init(&c->card, &c->bus, C64SD_FAST_HZ) != C64SD_OK) {
        return FR_NOT_READY;
    }
    c64sd_disk_card(&c->dev, &c->card);
    c64sd_disk_attach(&c->dev);
    const FRESULT r = f_mount(&c->fs, "", 1);
    if (r != FR_OK) {
        f_unmount("");  // FatFs keeps fs registered after a failed mount
        c64sd_disk_attach(NULL);
        return r;
    }
    c->mounted = true;
    c->generation++;
    return FR_OK;
}

const c64sd_blockdev_t *launch_card_lend(launch_card_t *c) {
    launch_card_drop(c);
    if (!c->card_in() || c64sd_init(&c->card, &c->bus, C64SD_FAST_HZ) != C64SD_OK) {
        return NULL;
    }
    c64sd_disk_card(&c->dev, &c->card);
    c->lent = true;
    return &c->dev;
}

void launch_card_take(launch_card_t *c) {
    c->lent = false;
    launch_card_drop(c);
}

void launch_card_poll(launch_card_t *c, uint32_t now_ms) {
    if (c64sd_detect_update(&c->detect, c->card_in(), now_ms) == C64SD_DETECT_REMOVED) {
        c->removed = true;
        c->generation++;  // at once, also while the lock is busy
    }
    // f_unmount is not covered by FatFs's own locking (c64sd_lock.h); the
    // main loop does not wait for the lock.
    // A card that a PC has is taken from it first (usb_card.c).
    if (c->removed && !c->lent && c64sd_lock_try()) {
        launch_card_drop(c);
        c64sd_unlock();
    }
}
