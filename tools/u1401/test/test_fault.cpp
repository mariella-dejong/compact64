// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the controllers' fault handler (Compact64Bus, c64fault.h,
// #132): the LED, the I2C block and the flag for core 0, for a fault of
// either core.

#include <stdio.h>
#include <string.h>

#include "c64fault.h"

#define LED 45

io_bank0_hw_t sim_io;
pads_bank0_hw_t sim_pads;
resets_hw_t sim_resets;

static unsigned core;
unsigned get_core_num(void) { return core; }

struct stopped {};
void __wfe(void) { throw stopped(); }  // the handler never returns

C64_FAULT_HANDLER(LED)

static int failures, checks;

#define CHECK(cond, what)                                                      \
    do {                                                                       \
        checks++;                                                              \
        if (!(cond)) {                                                         \
            failures++;                                                        \
            printf("FAIL line %d, core %u: %s\n", __LINE__, core, what);       \
        }                                                                      \
    } while (0)

static void fault(unsigned on_core) {
    core = on_core;
    c64_core1_faulted = false;
    sim_resets.reset = 0x00100000u;
    for (unsigned i = 0; i < 48; i++) {
        sim_io.io[i].ctrl = 0x1F;       // after reset: no function,
        sim_pads.io[i] = 0x116;         // and the pad isolated
    }
    bool stays = false;
    try {
        isr_hardfault();
    } catch (const stopped &) {
        stays = true;
    }
    CHECK(stays, "the handler returned");
}

int main(void) {
    for (unsigned c = 0; c < 2; c++) {
        fault(c);
        CHECK(sim_io.io[LED].ctrl == (0x1Fu | 0xF000u), "the LED is not driven high");
        CHECK(!(sim_pads.io[LED] & 0x180u), "the LED's pad is off");
        for (unsigned i = 0; i < 48; i++) {
            CHECK(i == LED || (sim_io.io[i].ctrl == 0x1F && sim_pads.io[i] == 0x116), "another pin changed");
        }
        CHECK(sim_resets.reset == (c == 0 ? 0x00100010u : 0x00100000u),
              "I2C0 is in reset after a fault of core 0, and only then");
        CHECK(c64_core1_faulted == (c == 1), "the flag for core 0");
    }
    printf("fault: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
