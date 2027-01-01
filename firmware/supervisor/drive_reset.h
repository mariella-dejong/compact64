// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Finds the resets of the C64 for the virtual drive on core 1 (#99), also a
// pulse that begins and ends between two looks of its loop at ~RESET.
//
// The RP2350 remembers a falling edge of GPIO1 in its raw interrupt register
// (#373). There is one such register for both cores, and core 0 clears the
// bit, up to some 20 ms after the edge. So core 1 only reads it, and core 0
// counts the edges that it has cleared (drive_reset_taken() in drive.h). The
// sum of the two goes up by one at the edge itself, and not again when
// core 0 clears the bit. Core 1 so finds a pulse at its next look, long
// before the C64 that starts again uses the serial bus.
//
// The order of the accesses matters, each side with a barrier in between:
//   core 0: clear the bit, then count it at once, without an interrupt in
//   between;
//   core 1: read the count, then the bit, then the line.
// What one core does in the middle of the other's accesses then makes the
// sum at most too low for a moment, which is no reset. In another order the
// same edge could count twice, and the second reset could hit a transfer.
//
// Another edge while the bit is still set is found by the level only. It
// comes within those 20 ms, at a drive that has just been reset.

#ifndef VD_DRIVE_RESET_H
#define VD_DRIVE_RESET_H

#include <stdbool.h>
#include <stdint.h>

// So many looks after a low line an edge still belongs to the same reset.
// If core 0 clears the bit just after core 1 has found the line low, core 1
// hears of that edge only by the count, one or two looks later, when a short
// pulse is over. A look takes about half a microsecond.
#define DRIVE_RESET_SETTLE 3u

typedef struct {
    uint32_t handled;  // edges that the drive knows of
    uint32_t settle;   // looks left of the reset that is known already
} drive_reset_t;

// One look: `taken` is core 0's count, `latched` the bit, `low` the line.
// True once for each reset: reset the drive now. Always inline: the bus
// loop runs from RAM.
static inline __attribute__((always_inline)) bool drive_reset_look(drive_reset_t *r, uint32_t taken, bool latched,
                                                                   bool low) {
    const uint32_t edges = taken + (latched ? 1u : 0u);
    const bool fell = (int32_t)(edges - r->handled) > 0;
    if (fell) {
        r->handled = edges;
    }
    const bool begins = (fell || low) && r->settle == 0;
    if (low) {
        r->settle = DRIVE_RESET_SETTLE;
    } else if (r->settle) {
        r->settle--;
    }
    return begins;
}

#endif
