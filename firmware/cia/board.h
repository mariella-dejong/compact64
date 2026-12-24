// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The controller-specific part of the CIA firmware: CIA 1 (U1501,
// board_cia1.c) or CIA 2 (U1601, board_cia2.c), chosen with CIA_UNIT at
// build time (build.sh cia1|cia2).

#ifndef BOARD_H
#define BOARD_H

#include "cia_bus.h"
#include "restore.h"

#ifndef CIA_UNIT
#define CIA_UNIT 2
#endif

#ifdef __cplusplus
extern "C" {
#endif

extern const cia_board_t board;
extern const char board_name[];
extern const unsigned board_heartbeat_gpio;

// Pins of the controller, all released. Before cia_bus_init().
void board_init(void);

// The pins that lead to the C64 and that the firmware can drive (bit n for
// GPIOn, _hi for GPIO32 up): the board builds' driver gate holds them
// undriven until PHI2 runs (#276, cia_gate.h). Not the I2C link, the
// heartbeat LED or U1501's USB port.
extern const uint32_t board_gate_lo, board_gate_hi;

#if CIA_UNIT == 1
// Core 0, CIA 1: the pressed keys of the matrix, bit 8 * column + row
// (cia_matrix.h), from the end of the next cycle on. False, and nothing
// changes, while the last keys still wait for that cycle (no PHI2).
bool board_set_keys(uint64_t keys);
uint64_t board_keys(void);
// The same in short steps, for the port pin watcher's hook:
// board_keys_begin(), false as above, and then board_keys_step() until it
// returns true: core 1 has the keys from the end of the next cycle on. Another
// begin, or board_set_keys(), in between starts over.
bool board_keys_begin(uint64_t keys);
bool board_keys_step(void);
// Core 1 has taken up the last keys.
bool board_keys_ready(void);
// Core 0, CIA 1: RESTORE, a pulse on ~NMI for each press (restore.h). A
// press only asks for it. The turns make it: the first one pulls ~NMI low,
// the first one after 20 us releases it. A turn returns in how many
// microseconds the next one is due, or 0. None of them waits.
void board_restore_press(void);
uint32_t board_restore_turn(void);
// Ends a pulse that is on, after at most the rest of its 20 us: before core
// 0 does something that can take long.
void board_restore_finish(void);
// A whole pulse at once, for the bench's console: waits for its 20 us.
// False if ~NMI was low already, and then nothing happens.
bool board_restore(void);
// The state, for the counters, and whether a turn has something to do.
extern restore_t board_restore_data;
static inline bool board_restore_busy(void) {
    return board_restore_data.wanted || board_restore_data.low;
}
#endif

#ifdef __cplusplus
}
#endif

#endif
