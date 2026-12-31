// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card on the board, see sd_hw.h.

#include <Compact64Sd.h>

#include "launch_card.h"
#include "pico.h"
#include "sd_hw.h"

static launch_card_t card;
static void (*service_fn)(void);

// Only core 0's waits count: the watchdog watches core 0's main loop.
static void keepalive(void) {
    if (get_core_num() == 0) {
        service_fn();
    }
}

void sd_hw_init(void (*service)(void)) {
    service_fn = service;
    c64sd_bus_t bus;
    c64sd_rp2350_init(&bus);
    launch_card_init(&card, &bus, c64sd_rp2350_card_in, keepalive);
}

void sd_hw_on_unmount(void (*unmounting)(void)) { card.unmounting = unmounting; }

FRESULT sd_hw_mount(void *ctx) {
    (void)ctx;
    return launch_card_mount(&card);
}

void sd_hw_card_failed(void *ctx) {
    (void)ctx;
    launch_card_failed(&card);
}

uint32_t sd_hw_card_generation(void *ctx) {
    (void)ctx;
    return card.generation;
}

bool sd_hw_card_in(void *ctx) {
    (void)ctx;
    return c64sd_rp2350_card_in();
}

launch_card_t *sd_hw_card(void) { return &card; }

void sd_hw_poll(uint32_t now_ms) { launch_card_poll(&card, now_ms); }

bool sd_hw_mounted(void) { return card.mounted; }
