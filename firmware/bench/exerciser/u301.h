// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301 mode of the exerciser (#225): tests the iCE40 that replaces the PLA
// on its test board (#271, hardware/bench-tools/ice40-test-board). The exerciser
// drives U301's 21 inputs and reads its outputs over the bench cables, GPIOn
// to GPIOn, and compares them with the reference model (u301_ref.h):
//
//   - logic: every input vector (2^21), static, after a settle time;
//   - heartbeat: the LED output toggles once per 2^20 rising edges of ~CAS;
//   - timing: one input toggles with PIO, and each output is sampled every
//     PIO clock after the edge, for the delay from the edge to each output
//     that changes (min and max per output and edge), late outputs, and
//     glitches. A glitch need not be a fault: the logic makes some itself
//     (hardware/main-board/cpld/ice40/glitches.txt). The exerciser reports
//     them with their direction and length, and bench.py judges.
//
// The GPIO map is the "Exerciser header" of the test board's issue; it must
// match the board as built. The hardware side is in u301_hw.c (PIO2);
// tools/bench/sim runs the same code against a software U301.

#ifndef EXERCISER_U301_H
#define EXERCISER_U301_H

#include <stdbool.h>
#include <stdint.h>

#include "u301_ref.h"

#ifdef __cplusplus
extern "C" {
#endif

// The exerciser GPIO of each input (to the iCE40), by vector bit, and of
// each output (from the iCE40), by output number.
extern const uint8_t u301_in_gpio[U301_N_INPUTS];
extern const uint8_t u301_out_gpio[U301_N_OUTPUTS];
#define U301_GPIO_HEARTBEAT 45   // from the iCE40, pin 100
#define U301_GPIO_ENABLE    41   // PLA_ENABLE, from the configuration board, read only
#define U301_GPIO_CAL_OUT   42   // u301_cal(): a wire from GPIO42 to GPIO43,
#define U301_GPIO_CAL_IN    43   // both unconnected on the test board

// GPIO0 to GPIO47 as a vector drives them.
uint64_t u301_gpio_of(uint32_t v);
// The outputs (u301_ref() order) in a GPIO0 to GPIO47 sample.
uint32_t u301_outputs_of(uint64_t gpio);

// --- Hardware: u301_hw.c on the exerciser, the software U301 in the sim.

// First, while the bus engine still has the pins: the PIO state machines and
// programs. NULL, or why not: something else of the exerciser has PIO2 or
// the I2C pins.
const char *u301_hw_claim(void);
void u301_hw_enter(void);        // then all pins for U301 mode, inputs idle
// Every pin an input again, and the PIO programs and state machines free.
void u301_hw_leave(void);
void u301_hw_put(uint64_t gpio); // the input pins (u301_gpio_of()) at once
uint64_t u301_hw_get(void);      // GPIO0 to GPIO47
void u301_hw_wait_ns(uint32_t ns);
uint32_t u301_hw_sys_hz(void);
// Timing trials. u301_hw_edge_begin() hands `gpio` to PIO. Each
// u301_hw_edge() sets it to !level, holds that `settle` clocks, sets it to
// `level` at clock 0, and returns GPIO0 to GPIO47 at clocks k + 2 to k + 5
// (k a multiple of 4, from u301_hw_first_k()). u301_hw_edge_end() gives the
// pin back, at its last level. u301_hw_sync() first measures where the samplers are against the
// edge, on edges of A12 (GPIO20, which every sampler sees); false if that
// fails.
bool u301_hw_sync(void);
void u301_hw_edge_begin(unsigned gpio);
int32_t u301_hw_first_k(void);  // after u301_hw_sync(): 0, or -4 (samples from clock -2)
void u301_hw_edge(bool level, uint32_t settle, int32_t k, uint64_t s[4]);
void u301_hw_edge_end(void);

// --- Tests.

#define U301_MAX_FAILS 8

typedef struct {
    uint32_t first, count, vectors, errors;
    uint32_t err[U301_N_OUTPUTS];  // vectors where that output was wrong
    bool enable;                   // PLA_ENABLE at the start
    uint32_t enable_changed;       // vectors where it differed from that
    uint32_t n_fail;
    struct {
        uint32_t v, got, exp;
    } fail[U301_MAX_FAILS];
} u301_logic_t;

// Vectors first to first + count - 1 (count 0: all 2^21), each held
// settle_ns before the outputs are read.
void u301_logic(uint32_t first, uint32_t count, uint32_t settle_ns, u301_logic_t *r);

typedef struct {
    uint32_t edges;     // rising edges of ~CAS
    uint32_t changes;   // of the heartbeat output
    uint32_t good, bad; // intervals between changes of exactly 2^20 edges, and others
    uint32_t min, max;  // shortest and longest interval
} u301_heartbeat_t;

#define U301_HB_EDGES (1u << 20)
// `edges` rising edges of ~CAS, the other inputs at vector 0.
void u301_heartbeat(uint32_t edges, uint32_t settle_ns, u301_heartbeat_t *r);

#define U301_MAX_WINDOW 64

typedef struct {
    // Index 0: the output falls, 1: it rises. Delays in clocks from the
    // edge to the first sample that shows the new level, less the
    // calibration offset.
    uint32_t n[2];
    int32_t min[2], max[2];
    uint32_t early;   // already at the new level in the first sample (clock 2)
    uint32_t late;    // at the wrong level at the end of the window
    // Glitches: edges after which it left its level and came back (low, high:
    // which way), or reached its new level in more than one step (steps).
    uint32_t glitch_low, glitch_high, glitch_steps;
    uint32_t glitch_len;  // the longest, from its first to its last change, in clocks
    int32_t glitch_end;   // the latest last change, as a delay
} u301_tout_t;

typedef struct {
    unsigned input;
    bool synced;  // u301_hw_sync() worked; else nothing was measured
    uint32_t bases, edges, trials, window;
    int32_t cal;
    bool enable;
    uint32_t enable_changed;
    uint32_t casram_low;  // ~CASRAM low for a moment where it should stay high
    u301_tout_t o[U301_N_OUTPUTS];
} u301_timing_t;

// Toggles `input` (a vector bit) both ways from `count` settings of the
// other 20 inputs (0: all 2^20, in order; else random from `seed`), and
// samples every output for `window` clocks after each edge (a multiple of
// 4, at most U301_MAX_WINDOW).
void u301_timing(unsigned input, uint32_t count, uint32_t seed, uint32_t window, uint32_t settle_ns,
                 u301_timing_t *r);

// The calibration offset: the clocks from an edge to the first sample that
// shows it through a wire from GPIO42 to GPIO43 (min and max over both
// edges, `reps` each). Returns false without a wire. u301_timing()
// subtracts u301_cal_clocks. *at_most: the first sample showed the edge
// already, so the offset may be shorter than *min, and the delays longer
// than u301_timing() then says.
bool u301_cal(uint32_t reps, uint32_t *min, uint32_t *max, bool *at_most);
extern int32_t u301_cal_clocks;

// Clocks to tenths of ns.
int32_t u301_tenths_ns(int32_t clocks);

#ifdef __cplusplus
}
#endif

#endif
