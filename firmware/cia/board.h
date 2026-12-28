// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The controller-specific part of the CIA firmware: CIA 1 (U1501,
// board_cia1.c) or CIA 2 (U1601, board_cia2.c), chosen with CIA_UNIT at
// build time (build.sh cia1|cia2).

#ifndef BOARD_H
#define BOARD_H

#include "cia_bus.h"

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
// Core 0, CIA 1: one press of RESTORE, a pulse on ~NMI. False if ~NMI was
// low already, and then nothing happens.
bool board_restore(void);
#endif

#ifdef __cplusplus
}
#endif

#endif
