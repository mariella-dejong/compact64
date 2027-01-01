// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board build of a CIA controller for the host (#306): the sketch
// firmware/cia for CIA_UNIT 1 or 2, with the Compact64Cia library, as they
// are. FW_NAME is fw_cia1 or fw_cia2.

#include "sdk.h"

#include "cia6526.c"
#include "cia_core.c"
#include "cia_matrix.c"
#if __has_include("cia_gate.h")
#include "cia_gate.c"
#endif
// C may jump over an initialisation, C++ only with a computed goto.
#define goto goto *&&
#include "cia_bus.c"
#undef goto
#undef cia
#undef k
#include "board_cia1.c"
#include "board_cia2.c"
#if __has_include("board_restore.c")
#include "board_restore.c"
#endif
#if CIA_LINK
#include "c64link.c"
#endif
#define tod_hz sketch_tod_hz  // cia_bus.c has one too
#include "cia.ino"
#undef tod_hz

#include "firmware.h"

static void core0() {
    for (;;) {
        loop();
    }
}

static void start() {
    rp::cur = &chip;
    chip.power_on(CIA_UNIT == 1 ? "CIA 1" : "CIA 2");
    setup();
    setup1();
    // Core 1 waits for PHI2 (resync(), at the start) and for the sampler's
    // FIFO. Core 0 looks at the port pins, and at the time and the rest every
    // sixteenth round, three registers per round.
    chip.start_core(1, loop1, 1ull << CIA_GPIO_PHI2, 12);
    chip.start_core(0, core0, board.in_mask | ((uint64_t)board.in_mask_hi << 32), 100);
    rp::cur = nullptr;
}

#if CIA_UNIT == 1
static bool set_keys(uint64_t keys) { return board_set_keys(keys); }
#else
static bool set_keys(uint64_t) { return false; }
#endif

static void set_event(uint8_t bits) {
    rp::cur = &chip;
    link_set_event(bits);
    rp::cur = nullptr;
}

FW_VARIABLES(FW_NAME);
extern const Firmware FW_NAME = {&chip, start, nullptr, set_keys, nullptr, nullptr, nullptr, i2c_step, FW_SECTIONS(FW_NAME),
                                 set_event};
