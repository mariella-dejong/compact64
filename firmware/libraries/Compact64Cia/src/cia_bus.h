// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus interface of the CIA controllers (U1501, U1601) on the RP2354B: the
// 6510 reads and writes the 6526 model (cia6526.h) through two PIO state
// machines, and core 1 steps the model once per PHI2 cycle.
//
//   PIO0 SM0 cia_read   drives D0 to D7 for a read, from a register image
//                       the CPU writes into its RX FIFO registers
//   PIO0 SM1 cia_cycle  pushes one sample of the bus pins per cycle, taken
//                       just before PHI2 falls (a write's data)
//   PIO0 SM2 cia_rise   pushes one sample per cycle when PHI2 rises: the
//                       access (A0 to A3, R/~W, ~CS) and the other inputs
//
// Per cycle, core 1 starts when PHI2 rises: it applies the side effects of
// a read, or a write with the data from the fall, steps the model and works
// out what PRA and PRB read (board->inputs). Once PHI2 has fallen it drives
// ~IRQ, writes the register image for the next cycle and sets the ready
// flag (the read driver clears it at the fall). That has to be done before
// the 6510 latches the data of a read in the next cycle. Then, where the
// model's outputs may have changed, it sets the port pins
// (board->outputs). The model's quiet cycles (cia6526.h) and an image in
// which only the changed words are written keep the usual cycle short; in a
// quiet stretch (cia_bus.c) the loop only counts.
//
// The bus loop may finish a pass after the next PHI2 fall, and catch up in
// the cycles after: a 6510 never reads a CIA sooner than 4 cycles after it
// wrote one (tools/cia/test/busrules.c), so a write cycle's pass can take
// longer. Code run from the CIA's own registers and DMA from the expansion
// port can do so, and are not covered (firmware/bench/README.md).

#ifndef CIA_BUS_H
#define CIA_BUS_H

#include <stdbool.h>
#include <stdint.h>

#include "c64cia_pins.h"
#include "cia6526.h"

#ifdef __cplusplus
extern "C" {
#endif

// PIO0 interrupt flag the CPU sets when the register image for the next
// cycle is written; the read driver waits for it before it drives.
#define CIA_PIO_IRQ_READY 0
// PIO0 IRQ flag the read driver sets when it gives up on a read: the
// loop's image was not ready by the fall (the read is not driven).
#define CIA_PIO_IRQ_MISSED 1

// Bits of the cycle sample (GPIO0 to GPIO26).
#define CIA_S_D 0x000000FFu
#define CIA_S_CNT (1u << CIA_GPIO_CNT)
#define CIA_S_SP (1u << CIA_GPIO_SP)
#define CIA_S_RESET (1u << CIA_GPIO_RESET)
#define CIA_S_FLAG (1u << CIA_GPIO_FLAG)
#define CIA_S_TOD_BENCH (1u << CIA_GPIO_TOD_BENCH)
#define CIA_S_RW (1u << CIA_GPIO_RW)
#define CIA_S_CS (1u << CIA_GPIO_CS)
static inline unsigned cia_s_reg(uint32_t s) { return (s >> CIA_GPIO_A0) & 0xFu; }

typedef struct {
    // Sets cia->pa_pins and cia->pb_pins to what reads of PRA and PRB return
    // in the next cycle: the pins, and 0 where the port drives 0, as the pin
    // will be once outputs() has set it. Called after the model has stepped
    // and before the ready flag, only in a cycle in which the port's output
    // levels or the input pins changed. levels: the port output levels
    // (cia_pa_out() | cia_pb_out() << 8). in, in_hi: GPIO0 to GPIO31 and
    // GPIO32 to GPIO47, masked with in_mask and in_mask_hi. Returns true if
    // PRA or PRB changed. The result must depend on nothing but the
    // arguments and cia->pa_pins, cia->pb_pins.
    bool (*inputs)(cia_t *cia, uint32_t levels, uint32_t in, uint32_t in_hi);
    // Sets the controller's output pins (ports, extra lines; not ~PC, see
    // pc_mask) from the port output levels, as for inputs(), and from
    // nothing else. Called after the ready flag, only when they changed, and
    // after a reset (all released).
    void (*outputs)(uint32_t levels);
    // The input pins inputs() reads.
    uint32_t in_mask, in_mask_hi;
    // ~PC in GPIO0 to GPIO31, open drain (output enable pulls it low; the
    // board sets its output level low), or 0 if it is not connected. The
    // loop drives it itself: it changes in the cycle after every port B
    // access.
    uint32_t pc_mask;
} cia_board_t;

#define CIA_BUS_KINDS_N 11

typedef struct {
    uint32_t cycles;
    uint32_t reads;
    uint32_t writes;
    uint32_t resets;
    uint32_t overruns;  // checks that found cycle samples lost: the loop was too slow
    uint32_t missed;    // polls (CIA_BUS_POLL_US) that found a read not driven: the loop was too late
    uint32_t quiet;     // cycles in which the model took its fast path
    uint32_t lagging;   // passes that began with their sample already waiting
    uint32_t ready_max; // longest time from taking a sample to the ready flag, in clocks
    uint64_t ready_sum; // sum of those, for the average
    uint32_t loop_max;  // longest pass of the loop, in clocks, from taking a sample
    uint64_t loop_sum;  // sum of all passes, for the average
    // Passes by kind (cia_bus.c): slow passes with no access, a read, a
    // write, each with a quiet or a full model cycle (index access * 2 +
    // full); 6: stretch; 7: medium; 8: event; 9: write pass; 10: timer
    // pass. Only with CIA_BUS_KINDS.
    uint32_t kind_n[CIA_BUS_KINDS_N], kind_max[CIA_BUS_KINDS_N];
    uint64_t kind_sum[CIA_BUS_KINDS_N];
} cia_bus_stats_t;

// Kept by core 0: cia_bus_poll() adds what core 1 counted since the last
// call, and passes changed settings (cia_bus_irq_push_pull, cia_bus_tod_pin)
// and lost samples on to the bus loop. Call it from a timer on core 0, every
// CIA_BUS_POLL_US; the loop itself spends no time on either.
#define CIA_BUS_POLL_US 250
extern volatile cia_bus_stats_t cia_bus_stats;
void cia_bus_poll(void);
void cia_bus_clear_stats(void);

// Tuning build: counts of reads, writes and quiet cycles, average and
// longest pass, and pass times by kind (cia_bus_stats, DUT command `kinds`),
// at a cost of a few dozen clocks per pass. Without it, the loop counts
// cycles, lagging passes and the longest time to ready.
#ifndef CIA_BUS_KINDS
#define CIA_BUS_KINDS 0
#endif

// Tuning build: the log of late reads (cia_bus.c), about 15 clocks per pass.
#ifndef CIA_BUS_LATE
#define CIA_BUS_LATE 0
#endif

// Tuning build: a trace of the passes of one batch, about 10 clocks per
// pass (DUT command `trace`).
#ifndef CIA_BUS_TRACE
#define CIA_BUS_TRACE 0
#endif
#define CIA_BUS_TRACE_N 600
extern uint32_t cia_bus_trace[CIA_BUS_TRACE_N][3];

// Late reads, with CIA_BUS_LATE (cia_bus.c).
#define CIA_BUS_LATE_N 16
#define CIA_BUS_LATE_LEN 8
extern volatile uint32_t cia_bus_late[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
// Per entry: clocks of the whole pass (bits 0 to 15), what it did (bits 16
// on: inputs, ports changed, outputs, TOD, ~FLAG, levels, request).
extern volatile uint32_t cia_bus_late2[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
extern volatile uint32_t cia_bus_late_n, cia_bus_late_min, cia_bus_period;

// TOD pin edges (50 or 60 Hz) to apply: core 0 increments it, core 1
// passes each increment to the model.
extern volatile uint32_t cia_bus_tod_edges;

// Bench settings (#182). tod_pin: TOD edges are the rising edges of GPIO18,
// driven by the exerciser, instead of cia_bus_tod_edges, so that the
// exerciser's model sees them in the same cycle. irq_push_pull: drive ~IRQ
// high as well as low, since the bench has no 3k3 pull-up on it.
extern volatile bool cia_bus_tod_pin;
extern volatile bool cia_bus_irq_push_pull;

// Pins and PIO. Call from core 1 before cia_bus_run().
void cia_bus_init(void);

// Bypass the input synchronizers of the bus pins (saves two clocks, at the
// risk of a metastable read on an edge).
void cia_bus_set_sync_bypass(bool on);

// The bus loop, on core 1, with interrupts off. Never returns.
void cia_bus_run(cia_t *cia, const cia_board_t *board) __attribute__((noreturn));

// The four RX FIFO words of the read driver for the model's state.
void cia_bus_image(const cia_t *cia, uint32_t out[4]);

#ifdef __cplusplus
}
#endif

#endif
