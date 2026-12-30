// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// RESTORE (#92): the pulse on ~NMI, in turns. One turn pulls ~NMI low and a
// later one releases it, so that core 0 goes on serving the port pins in
// between instead of waiting for the length of the pulse.
//
// The rules, as with the original board's one-shot (main board README,
// "RESTORE"):
// - One pulse per press. How long the key is held does not matter: only
//   the press comes here.
// - A press while the last one waits for its turn or has its pulse adds
//   nothing, as the one-shot could not be triggered again during its pulse.
// - A press while something else holds ~NMI low does nothing, not later
//   either: the 6510 would see no falling edge.
// - ~NMI is low for at least RESTORE_US, less the 1 us step of the clock.
//   The first turn after that releases it, whatever else has happened.
//
// Plain C without the Pico SDK, for the host test tools/cia/test/restore.c.

#ifndef RESTORE_H
#define RESTORE_H

#include <stdbool.h>
#include <stdint.h>

#define RESTORE_US 20u  // the original one-shot's pulse, well over a cycle of PHI2

typedef struct {
    bool wanted;       // a press waits for its turn
    bool low;          // ~NMI has to be pulled low now
    uint32_t since;    // low: from this time on
    uint32_t pulses;   // pulses made
    uint32_t blocked;  // presses that found ~NMI low already
    uint32_t longest;  // the longest pulse, in us
} restore_t;

static inline void restore_press(restore_t *r) {
    if (!r->low) {
        r->wanted = true;
    }
}

// ~NMI has been pulled low, at now_us. After the turn that asked for it: the
// time since that turn's own look at the clock is not part of the pulse.
static inline void restore_began(restore_t *r, uint32_t now_us) {
    r->since = now_us;
}

// The pulse has had its time at now_us. The caller releases ~NMI first of all,
// and then takes the turn with the same now_us, which ends the pulse. With &,
// not &&: no branch, so that the same code runs whether it is over or not
// (board_restore_turn()).
static inline bool restore_over(const restore_t *r, uint32_t now_us) {
    return r->low & (now_us - r->since >= RESTORE_US);
}

// One turn at now_us (a microsecond clock that may wrap), with the level of
// ~NMI. The caller then pulls ~NMI low or releases it, as r->low says.
// Returns in how many microseconds the next turn is due; 0: none is.
static inline uint32_t restore_turn(restore_t *r, uint32_t now_us, bool nmi_high) {
    if (r->low) {
        const uint32_t us = now_us - r->since;
        if (us < RESTORE_US) {
            return RESTORE_US - us;
        }
        r->low = false;
        if (us > r->longest) {
            r->longest = us;
        }
    } else if (r->wanted) {
        r->wanted = false;
        if (nmi_high) {
            r->low = true;
            r->since = now_us;
            r->pulses++;
            return RESTORE_US;
        }
        r->blocked++;
    }
    return 0;
}

#endif
