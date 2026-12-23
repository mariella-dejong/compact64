// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Driver gate of U1401's board build (#258): D0 to D7 and COLORD0 to
// COLORD3 stay inputs until the rails are up, and become inputs again when
// they go down. U1401 runs from +3V3, which is always on, and the supervisor
// lets it run while the other rails are still off (main board README, RAM
// and ROM replacement, Power and back-feeding).
//
// U1401 cannot see the rails, but it sees ~CAS (GPIO47, through U1402). The
// VIC-II makes ~CAS in every half cycle once it has CAN+5V and its clocks,
// also before a 6510 is fitted. So the gate counts the falling edges of
// ~CAS in windows of 1 ms and opens after `on_ms` windows in a row with a
// plausible count, and closes after `off_ms` windows in a row without one.
// A floating ~CAS input (VIC-II unpowered) rarely gives a steady count in
// the window, and never for `on_ms` ms in a row.
//
// Plain C without the Pico SDK, so that tools/u1401/test runs it on the
// host.

#ifndef U1401_GATE_H
#define U1401_GATE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Falling ~CAS edges per 1 ms: two per cycle on the board, 1970 at PAL and
// 2045 at NTSC; one per cycle on the bench exerciser, about 985. 110 % PAL
// gives 2167.
#ifndef U1401_GATE_MIN_EDGES
#define U1401_GATE_MIN_EDGES 800u
#endif
#ifndef U1401_GATE_MAX_EDGES
#define U1401_GATE_MAX_EDGES 2600u
#endif
// Windows in a row: the supervisor holds ~RESET for 500 ms after POWER_ON,
// so 50 ms costs nothing; 2 ms after ~CAS stops, the pins are inputs.
#ifndef U1401_GATE_ON_MS
#define U1401_GATE_ON_MS 50u
#endif
#ifndef U1401_GATE_OFF_MS
#define U1401_GATE_OFF_MS 2u
#endif

typedef struct {
    uint32_t min_edges, max_edges;  // a plausible count per window
    uint32_t on_ms, off_ms;         // windows in a row to open, to close
} u1401_gate_config_t;

typedef struct {
    bool open;
    uint32_t good, bad;      // windows in a row with and without a plausible count
    uint32_t opens, closes;  // since start
    uint32_t last_edges;     // the last window's count
} u1401_gate_t;

// The defaults above.
u1401_gate_config_t u1401_gate_default_config(void);

void u1401_gate_init(u1401_gate_t *g);

// One window of 1 ms with `edges` falling edges of ~CAS. Returns true if
// the gate changed (opened or closed); g->open is the new state.
bool u1401_gate_step(u1401_gate_t *g, const u1401_gate_config_t *c, uint32_t edges);

#ifdef __cplusplus
}
#endif

#endif
