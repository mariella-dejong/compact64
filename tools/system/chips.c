// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See chips.h.

#include "chips.h"

#include <c64fwtag.h>
#include <c64versions.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "flash.h"
#include "target.h"

#define CLOCK_NS 500u         // SWCLK at the target model's 2 MHz
#define ERASE_NS 45000000u    // a sector: typical for a flash of this kind
#define PROGRAM_NS 6400000u   // its 16 pages
#define TAG_AT (3u * SWF_SECTOR - 10u)  // across two sectors

#define V(major, minor) C64FWTAG_STR(major) "." C64FWTAG_STR(minor) ";"
static const char *const tags[CHIPS] = {
    C64FWTAG_START "u1401:" V(U1401_VERSION_MAJOR, U1401_VERSION_MINOR),
    C64FWTAG_START "cia1:" V(CIA_VERSION_MAJOR, CIA_VERSION_MINOR),
    C64FWTAG_START "cia2:" V(CIA_VERSION_MAJOR, CIA_VERSION_MINOR),
};

static struct {
    uint8_t flash[SWF_FLASH_SIZE], image[CHIPS_IMAGE_SIZE];
    bool run;
} chip[CHIPS];

// Only one of them has RUN high while SWD is in use, so one model is enough.
static target_t t;
uint32_t *const model_ram = t.ram;
static c64swd_pins_t model;
static unsigned active;      // the chip that the model is
static bool program_started;
static uint64_t clocks_seen;
static unsigned sectors, unsafe;
static char first_unsafe[100];

// ---- The flash, for the program on the target's core 0 ----

const volatile uint32_t *hw_flash(uint32_t addr) { return (const volatile uint32_t *)(void *)&chip[active].flash[addr]; }
bool hw_flash_start(void) { return true; }
void hw_flash_erase(uint32_t addr) {
    memset(&chip[active].flash[addr], 0xFF, SWF_SECTOR);
    sectors++;
    chips_hw_wait_ns(ERASE_NS);
}
void hw_flash_program(uint32_t addr, const uint32_t *data) {
    const uint8_t *const from = (const uint8_t *)data;
    for (unsigned i = 0; i < SWF_SECTOR; i++) {
        chip[active].flash[addr + i] &= from[i];  // programming only clears bits
    }
    chips_hw_wait_ns(PROGRAM_NS);
}
void hw_flash_program_word(uint32_t addr, uint32_t value) {
    const uint8_t *const from = (const uint8_t *)&value;
    for (unsigned i = 0; i < 4; i++) {
        chip[active].flash[addr + i] &= from[i];
    }
    chips_hw_wait_ns(PROGRAM_NS / (SWF_SECTOR / 256u));  // one page
}

static void core0(void) {
    if (!program_started) {
        program_started = true;
        (void)flash_setup();
    }
    flash_step();
}

// ---- The pins ----

static void before(unsigned unit) {
    const char *why = chips_hw_unsafe();
    for (unsigned i = 0; i < CHIPS && !why; i++) {
        if (i != active && chip[i].run) {
            why = "SWD while another controller runs";
        }
    }
    if (why && !unsafe++) {
        snprintf(first_unsafe, sizeof(first_unsafe), "%s", why);
    }
    t.present = unit == active && chip[unit].run;
}
static void after(void) {
    const uint64_t n = t.clocks - clocks_seen;
    clocks_seen = t.clocks;
    if (n) {
        chips_hw_wait_ns(n * CLOCK_NS);
    }
    if (t.present && t.restarting) {
        program_started = false;
        chips_hw_stopped(active);
    }
}
static unsigned unit_of(void *ctx) { return (unsigned)(uintptr_t)ctx; }
static void pin_write(void *ctx, uint32_t bits, unsigned n) {
    before(unit_of(ctx));
    model.write(model.ctx, bits, n);
    after();
}
static uint32_t pin_read(void *ctx, unsigned n) {
    before(unit_of(ctx));
    const uint32_t v = model.read(model.ctx, n);
    after();
    return v;
}
static void pin_drive(void *ctx, bool on) {
    if (on) {
        before(unit_of(ctx));
    }
    model.drive(model.ctx, on);
}
static uint32_t pin_millis(void *ctx) {
    before(unit_of(ctx));
    (void)model.millis(model.ctx);  // the program on core 0 goes on
    chips_hw_wait_ns(1000);
    return chips_hw_ms();
}
static void pin_release(void *ctx) { pin_drive(ctx, false); }

void chips_pins(unsigned unit, c64swd_pins_t *pins) {
    *pins = (c64swd_pins_t){(void *)(uintptr_t)unit, pin_write, pin_read, pin_drive, pin_millis, pin_release};
}

// ---- The board's side ----

void chips_init(void) {
    srand(343);
    memset(&t, 0, sizeof(t));
    t.restart_ms = 5;
    t.program = core0;
    target_pins(&t, &model);
    for (unsigned u = 0; u < CHIPS; u++) {
        uint8_t *const p = chip[u].image;
        for (unsigned i = 0; i < CHIPS_IMAGE_SIZE; i++) {
            p[i] = (uint8_t)(rand() >> 7);
        }
        const uint32_t head[2] = {0x20082000u, 0x10000147u}, block = 0xFFFFDED3u;
        memcpy(p, head, sizeof(head));
        memcpy(p + 0x124, &block, sizeof(block));
        memcpy(p + TAG_AT, tags[u], strlen(tags[u]) + 1);
        memset(chip[u].flash, 0xFF, SWF_FLASH_SIZE);
        memcpy(chip[u].flash, p, CHIPS_IMAGE_SIZE);
    }
}

const uint8_t *chips_image(unsigned unit) { return chip[unit].image; }
void chips_erase(unsigned unit) { memset(chip[unit].flash, 0xFF, SWF_FLASH_SIZE); }
bool chips_good(unsigned unit) { return !memcmp(chip[unit].flash, chip[unit].image, CHIPS_IMAGE_SIZE); }
bool chips_blank(unsigned unit) {
    for (unsigned i = 0; i < SWF_SECTOR; i++) {
        if (chip[unit].flash[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

bool chips_run(unsigned unit, bool level) {
    chip[unit].run = level;
    if (level) {
        active = unit;
        program_started = false;
        target_reset(&t);
    }
    return level && chips_good(unit);
}

chips_stats_t chips_stats(void) {
    return (chips_stats_t){t.rescues, sectors, t.violations + unsafe, t.host_drives,
                           unsafe ? first_unsafe : t.first_violation};
}
