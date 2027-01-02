// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Driver gate of the CIA controllers' board builds (#276): every pin that
// leads to the C64 stays undriven until the rails are up, and is undriven
// again when they go down. U1501 and U1601 run from +3V3, which is always
// on, and the supervisor lets them run while the other rails are still off
// (main board README, CIA 1 and CIA 2, Power and back-feeding). U1401 has
// the same gate on ~CAS (#262).
//
// The controllers cannot see the rails, but they see PHI2: the 6510 makes it
// from the VIC-II's PHI0, without a stop, once +5V and CAN+5V are up and the
// clock runs. Without a 6510 there is no PHI2 and the gate stays closed; for
// a test without one, it has to be forced open (cia_board.gate_mode in
// firmware/cia/cia.ino). Core 1's bus loop makes one pass per PHI2 cycle, so core 0 counts
// passes in windows of about 1 ms. The gate opens after `on_ms` of windows
// in a row with a plausible and steady rate, and closes after `off_ms` of
// windows in a row without one. A floating PHI2 (6510 unpowered) rarely
// gives a plausible rate in a window, and never a steady one for `on_ms`.
//
// Plain C without the Pico SDK, so that tools/cia/test runs it on the host.

#ifndef CIA_GATE_H
#define CIA_GATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// PHI2 cycles per ms: 985 at PAL, 1023 at NTSC, 1084 at 110 % PAL.
#ifndef CIA_GATE_MIN_RATE
#define CIA_GATE_MIN_RATE 800u
#endif
#ifndef CIA_GATE_MAX_RATE
#define CIA_GATE_MAX_RATE 1400u
#endif
// Steady: at most this far from the window before (a crystal clock moves by
// one or two, from where the windows end).
#ifndef CIA_GATE_MAX_JUMP
#define CIA_GATE_MAX_JUMP 32u
#endif
// Time in a row to open and to close. The supervisor holds ~RESET for at
// least 100 ms after it found PHI0 and PHI2 good (reset_clocks_ms in
// firmware/supervisor/startup.c), so the gate is open and the model gets its
// reset before the 6510 starts. The 500 ms after POWER_ON alone would not do:
// the clocks may start later than that.
#ifndef CIA_GATE_ON_MS
#define CIA_GATE_ON_MS 50u
#endif
#ifndef CIA_GATE_OFF_MS
#define CIA_GATE_OFF_MS 2u
#endif
// A window shorter than this waits for more. One longer than the maximum
// (core 0 was in the watcher while PHI2 ran) never counts towards opening.
// If its rate is not plausible, it counts as a bad one: an open gate closes
// at once, and a closed one starts again with its on_ms. Edges on PHI2 that
// are not a clock can keep the watcher from seeing it stop, so the watcher
// itself checks the rate now and then (cia_gate_keep()).
#define CIA_GATE_WINDOW_US 1000u
#define CIA_GATE_WINDOW_MAX_US 10000u

typedef struct {
    uint32_t min_rate, max_rate;  // plausible cycles per ms
    uint32_t max_jump;            // steady: cycles per ms from the window before
    uint32_t on_ms, off_ms;       // time in a row to open, to close
} cia_gate_config_t;

typedef struct {
    bool open;
    uint32_t good_us, bad_us;  // time in a row with and without a plausible, steady rate
    uint32_t opens, closes;    // since start
    uint32_t rate;             // cycles per ms in the last window counted
    uint32_t skipped;          // windows too long to count, with a plausible rate
} cia_gate_t;

// The defaults above.
cia_gate_config_t cia_gate_default_config(void);

void cia_gate_init(cia_gate_t *g);

// One window of `elapsed_us` with `cycles` PHI2 cycles in it. Windows
// shorter than CIA_GATE_WINDOW_US are the caller's to extend; windows longer
// than CIA_GATE_WINDOW_MAX_US can only close the gate. Returns true if the gate
// changed (opened or closed); g->open is the new state.
bool cia_gate_step(cia_gate_t *g, const cia_gate_config_t *c, uint32_t cycles, uint32_t elapsed_us);

// For a long window, without leaving the watcher (#385): true if its rate is
// plausible, which then counts as in cia_gate_step(): `skipped` and `rate`.
// False if cia_gate_step() has to see this window; nothing changes then.
// Inline and without a 64-bit division, whose function may be in flash: core 0
// calls it while it watches the port pins.
static inline bool cia_gate_keep(cia_gate_t *g, const cia_gate_config_t *c, uint32_t cycles, uint32_t elapsed_us) {
    // The same rounding as there.
    const uint64_t n = (uint64_t)cycles * 1000u + elapsed_us / 2u;
    if (elapsed_us == 0 || n < (uint64_t)c->min_rate * elapsed_us || n >= (uint64_t)(c->max_rate + 1u) * elapsed_us) {
        return false;
    }
    g->skipped++;
    if (!(n >> 32)) {  // up to 3 s
        g->rate = (uint32_t)n / elapsed_us;
    }
    return true;
}

#ifdef __cplusplus
}
#endif

#endif
