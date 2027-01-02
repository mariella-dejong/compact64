// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the virtual Datasette, see tape_hw.h.

#include <Arduino.h>
#include <Compact64Sd.h>
#include <Compact64Tape.h>

#include "hw.h"
#include "pins.h"
#include "sv_hw.h"
#include "tape_hw.h"

static_assert(C64TAPE_PIN_RD == SV_PIN_CASS_RD && C64TAPE_PIN_SENSE == SV_PIN_CASS_SENSE &&
                  C64TAPE_PIN_MOTOR == SV_PIN_CASS_MOTOR && C64TAPE_PIN_WRT == SV_PIN_CASS_WRT,
              "Compact64Tape's cassette pins are the supervisor's (hardware/main-board/README.md)");

static c64tape_deck_t deck;
static sv_tape_t tape;
static bool ok;

#if COMPACT64_DATASETTE
static void log_line(void *, const char *line) {
    sv_hw_log(line);
}
#endif

bool tape_hw_init(FRESULT (*mount)(void *ctx), void (*card_failed)(void *ctx),
                  bool (*c64_running)(void *ctx)) {
#if !COMPACT64_DATASETTE
    (void)mount;
    (void)card_failed;
    (void)c64_running;
    sv_hw_log("tape: built without the Datasette (COMPACT64_DATASETTE=0)");
    return false;
#else
    static c64tape_port_t port;  // the deck keeps a pointer to it
    c64tape_rp2350_config_t hc;
    c64tape_rp2350_default_config(&hc);  // PIO2 (the start-up's edge counter is on PIO0), DMA_IRQ_1
    ok = c64tape_rp2350_init(&hc, &port);
    if (!ok) {
        sv_hw_log("tape: no PIO state machine, DMA channel or spin lock free; no Datasette");
        return false;
    }
    c64tape_config_t tc;
    c64tape_default_config(&tc, c64tape_rp2350_pio_hz(), C64TAPE_PAL_PHI2_HZ);
    c64tape_deck_init(&deck, &port, &tc, c64tape_rp2350_ring(), c64tape_rp2350_marks(), C64TAPE_RP2350_RING_WORDS);
    sv_tape_config_t cfg;
    sv_tape_default_config(&cfg);
    cfg.deck = &deck;
    cfg.mount = mount;
    cfg.card_failed = card_failed;
    cfg.c64_running = c64_running;
    cfg.log = log_line;
    sv_tape_init(&tape, &cfg);
    return true;
#endif
}

sv_tape_t *tape_hw(void) {
    return ok ? &tape : nullptr;
}

void tape_hw_set_standard(int standard) {
    deck.cfg.target_phi2_hz = standard ? C64TAPE_NTSC_PHI2_HZ : C64TAPE_PAL_PHI2_HZ;
}

void tape_hw_poll(void) {
    if (ok) {
        sv_tape_poll(&tape);
    }
}

void tape_hw_c64_stopped(void) {
    if (ok) {
        sv_tape_c64_stopped(&tape);
    }
}

void tape_hw_card_gone(void) {
    if (ok) {
        sv_tape_card_gone(&tape);
    }
}

static uint32_t now_ms(void *) {
    return millis();
}

static void idle(void *) {
    hw_watchdog_feed();
}

bool tape_hw_flash_ok(uint32_t worst_us) {
    return !ok || sv_tape_flash_ok(&tape, worst_us);
}

bool tape_hw_flash_wait(uint32_t worst_us) {
    return !ok || sv_tape_flash_wait(&tape, worst_us, TAPE_HW_FLASH_WAIT_MS, now_ms, idle, nullptr);
}
