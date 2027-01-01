// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus interface of the CIA controllers (U1501, U1601) on the RP2354B: the
// 6510 reads and writes the 6526 model (cia6526.h) through two PIO state
// machines, and core 1 steps the model once per PHI2 cycle.
//
//   PIO0 SM0 cia_read   drives D0 to D7 for a read, from a register image
//                       the CPU writes into its RX FIFO registers
//   PIO0 SM1 cia_cycle  pushes two words per cycle: the access (A0 to A3,
//                       R/~W, ~CS) and the other inputs
//                       CIA_BUS_SAMPLE_CLOCKS after PHI2 rises, and all of
//                       them again when it falls, from just before (D0 to
//                       D7: a write's data)
//
// Per cycle, core 1 starts with the first word: it applies the side effects
// of a read and steps the model (cia_core.h). When the second one is there,
// PHI2 has fallen, and it drives ~IRQ, CNT, SP and the port pins
// (board->outputs) where the model's outputs changed, writes the register
// image for the next cycle and sets the ready flag (the read driver clears
// it at the fall). That has to be done before the read driver takes the
// image, 71 clocks after the next rise. A write's data count as they are
// in the second word; the model takes them earlier, and again if they have
// changed by then.
//
// A write's pass is still the longest. It writes no image, and the passes after
// it catch up: a 6510 never reads a CIA sooner than 4 cycles after it wrote
// one (tools/cia/test/busrules.c). Code run from the CIA's
// own registers and DMA from the expansion port can do so, and are not
// covered (firmware/bench/README.md).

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

// When the access is sampled, in PIO clocks after PHI2 rises (2 to 64): on
// the board ~CS can fall up to about 114 ns after the rise (#247,
// hardware/main-board/bus-timing.md). 40 clocks are 133 ns at 300 MHz, the
// clock of the CIA builds. 2 is about the sample at the rise of before #247.
#ifndef CIA_BUS_SAMPLE_CLOCKS
#define CIA_BUS_SAMPLE_CLOCKS 40
#endif

// Sets the delays of a program's instructions `pre` (a wait for PHI2 high)
// and `pre2` (the one after it) so that the instruction after them samples
// CIA_BUS_SAMPLE_CLOCKS after the wait sees PHI2 high. For a copy of the
// program in RAM, before it is loaded; CIA 2's bank program uses it too.
void cia_bus_set_sample(uint16_t *ins, unsigned pre, unsigned pre2);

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
    // The levels on the port's pins, PA0 to PA7 in bits 0 to 7, PB0 to PB7
    // in bits 8 to 15; 1 for one without a pin, which then reads as the port
    // drives it. in, in_hi: GPIO0 to GPIO31 and GPIO32 to GPIO47, masked with
    // in_mask and in_mask_hi. levels: as for outputs(). Called when in or
    // in_hi change, after refresh(), and when one of the levels that
    // refresh() named changes: the result must depend on nothing else. PB6 and
    // PB7 are always given as high: the loop takes away itself what they pull
    // low (#291, `joined` of refresh()). So levels may only add lows, each on
    // its own.
    uint32_t (*pins)(uint32_t in, uint32_t in_hi, uint32_t levels);
    // What the loop calls instead of pins() while refresh() names levels, so
    // that pins() itself can leave them out. 0 if there is no refresh().
    uint32_t (*pins_levels)(uint32_t in, uint32_t in_hi, uint32_t levels);
    // Sets the controller's output pins (ports, extra lines; not ~PC, see
    // pc_mask) from the port output levels, and from nothing else until the
    // next refresh(): cia_pa_out() | cia_pb_out() << 8. changed: the levels
    // that changed (after a reset, all). Called only when they did, before
    // the ready flag.
    void (*outputs)(uint32_t levels, uint32_t changed);
    // Or 0. What outputs() writes for these levels, to gpio_oe_clr,
    // gpio_oe_set, gpio_hi_oe_clr and gpio_hi_oe_set. While refresh() names
    // PB6 or PB7, the loop asks for their four levels in passes with time to
    // spare, and then writes them itself when only the timers change them:
    // outputs() takes too long for that (#291). About 80 clocks at most.
    void (*lines)(uint32_t levels, uint32_t oe[4]);
    // Or 0. Core 1, between passes: takes up what core 0 changed for pins()
    // and outputs() (cia_bus_board_changed()), sets the output pins for the
    // port output levels `levels`, as outputs() would, and returns the port
    // output levels (bits as for pins()) that pins_levels() depends on from
    // now on, 0 for none; outputs() then also takes those of PB6 and PB7
    // among them (see timer_togl). joined, for each level of PB6 and PB7: what
    // pins_levels() returns with all pins and the other levels high; not used
    // if refresh() returns 0. The loop calls pins() again after it. It must be
    // short, a few dozen clocks: the pass after it has to be in time (#290).
    // So core 0 works out all it can before (cia_bus_levels()). Also called
    // once at the start, with all levels high.
    uint32_t (*refresh)(uint32_t levels, uint32_t joined[4]);
    // The input pins that pins() looks at.
    uint32_t in_mask, in_mask_hi;
    // The port bits (as for pins()) that read their pin even where the port
    // drives 0. The others then read 0 at once, before outputs() has set the
    // pin.
    uint32_t pins_only;
    // ~PC in GPIO0 to GPIO31, open drain (output enable pulls it low; the
    // board sets its output level low), or 0 if it is not connected. The
    // loop drives it itself: it changes in the cycle after every port B
    // access.
    uint32_t pc_mask;
    // PB6 and PB7, when only the timers change them (bits 14 and 15 of the
    // levels): the loop writes the changed bits, shifted right by
    // timer_shift, to timer_togl, a toggle register (SIO's gpio_hi_oe_togl
    // for open-drain pins on GPIO32 up, for example), instead of calling
    // outputs(); not those that refresh() named, which outputs() takes. For
    // a board without them on pins: a word that nothing reads.
    volatile uint32_t *timer_togl;
    uint32_t timer_shift;
    // Or 0: takes PRA and DDRA after a write to either changed bits 0 or 1,
    // and after a reset: at the end of the next cycle's pass, so before a
    // 6510's next write to either (3 cycles later at the earliest). CIA 2
    // keeps the table of its VIC-II bank state machine with it, which sets
    // the bank lines itself when PHI2 falls (board_cia2.c).
    void (*port_a)(uint32_t pra, uint32_t ddra);
    // The heartbeat LED, as a bit of SIO's gpio_hi registers (GPIO32 up), or
    // 0 for none: cia_bus_watch_ports() toggles it every 500 ms, also while
    // PHI2 runs.
    uint32_t heartbeat_hi;
} cia_board_t;

typedef struct {
    uint32_t cycles;
    uint32_t resets;
    uint32_t overruns;  // checks that found cycle samples lost: the loop was too slow
    uint32_t missed;    // polls that found a read not driven (one or more): the loop was too late
    uint32_t lagging;   // passes that ended after the next cycle was over, too
    // Core 0: the longest time, in clocks, between two of its looks at the
    // port pins while PHI2 ran (cia_bus_watch_ports()), not counting the
    // look itself. Measured only in a build with CIA_BUS_AWAY 1, as the
    // cycle counter's reads add to it; 0 otherwise.
    uint32_t away;
} cia_bus_stats_t;

// Kept by core 0: cia_bus_poll() adds what core 1 counted since the last
// call, and passes changed settings (cia_bus_irq_push_pull, cia_bus_tod_pin)
// and lost samples on to the bus loop. cia_bus_watch_ports() calls it:
// every CIA_BUS_POLL_US while the bus stands still, and every
// cia_bus_poll_run_us (1 s) while it runs: often enough for core 1's 32-bit
// counters, and a lost sample is rare. The loop itself spends no time on
// either. In RAM, as core 0 calls it while it watches the port pins. The
// bench sets cia_bus_poll_run_us lower to measure what a poll costs (DUT
// command `watch`).
#define CIA_BUS_POLL_US 250
extern volatile uint32_t cia_bus_poll_run_us;
#ifndef CIA_BUS_AWAY
#define CIA_BUS_AWAY 0
#endif
// cia_bus_watch_ports(): the bus stands still after this long without a
// pass of the loop: 10 cycles at the bench's slowest speed (20 %).
#define CIA_BUS_IDLE_US 50
extern volatile cia_bus_stats_t cia_bus_stats;
void cia_bus_poll(void);
void cia_bus_clear_stats(void);

// Tuning builds, DUT command `trace` (tools/cia/passes.py reads both):
//
// CIA_BUS_TRACE=1: every pass of the last batch, from its reset on, in DWT
// cycle counts: [0] the start (the cycle's first word taken), [1] the ready
// flag set, or left out, [2] the end, and [3] the word, with bit 31 set if
// the pass waited for it, so that it started right after the sample.
//
// CIA_BUS_TRACE=2: counts, of all passes since the last `trace`: how long
// after the sample the ready flag came, also in passes that began late, in
// bins of 16 clocks (a read takes the image a cycle and about 25 clocks
// after it: 71 clocks after the next rise).
//
// Both add about 10 clocks to a pass.
#ifndef CIA_BUS_TRACE
#define CIA_BUS_TRACE 0
#endif
#define CIA_BUS_TRACE_N 600
#define CIA_BUS_TRACE_WORDS 4
extern uint32_t cia_bus_trace[CIA_BUS_TRACE_N][CIA_BUS_TRACE_WORDS];
#define CIA_BUS_COUNT_BINS 32
typedef struct {
    uint32_t passes, waited;
    uint32_t ready_max;
    uint32_t ready[CIA_BUS_COUNT_BINS];  // [i]: 16 i to 16 i + 15 clocks; the last, all above
} cia_bus_count_t;
extern volatile cia_bus_count_t cia_bus_count;

// Core 0: the board's pins() or outputs() give other results from now on
// (CIA 1: the keys of its matrix changed): refresh(), which the board must
// have for this, takes it up at the end of the next cycle (pass). Until then
// cia_bus_board_pending() is true, and the board must not change what
// refresh() will take.
void cia_bus_board_changed(void);
bool cia_bus_board_pending(void);

// Core 0: the port output levels (as for cia_board_t.outputs()) as they are
// now; core 1 may change them at any time.
uint32_t cia_bus_levels(void);

// Core 0: a TOD pin edge (50 or 60 Hz).
void cia_bus_tod_edge(void);
// Core 0: TOD edges from the crystal at hz (50 or 60; 0 for none), given by
// cia_bus_watch_ports() (#157), and when it gave the last one (time_us_32()).
void cia_bus_tod_rate(unsigned hz);
uint32_t cia_bus_tod_last_us(void);
// Core 0: the edges given with cia_bus_tod_edge() so far.
uint32_t cia_bus_tod_given(void);

// Bench settings (#182). tod_pin: TOD edges are the rising edges of GPIO18,
// driven by the exerciser, instead of cia_bus_tod_edge(), so that the
// exerciser's model sees them in the same cycle. irq_push_pull: drive ~IRQ
// high as well as low, since the bench has no 3k3 pull-up on it.
// serial_push_pull: the same for CNT and SP while the serial port is in
// output mode.
extern volatile bool cia_bus_tod_pin;
extern volatile bool cia_bus_irq_push_pull;
extern volatile bool cia_bus_serial_push_pull;

// Pins and PIO. Call from core 1 before cia_bus_run().
void cia_bus_init(void);

// The driver gate of the board builds (#276, cia_gate.h): the pins in
// these masks (bit n for GPIOn, and GPIO32 up in _hi) have their output
// enable forced off, whatever the PIO, SIO or bus loop set. Set them before
// cia_bus_init(), which forces them off before the state machines start;
// 0 (the bench builds) leaves every pin as it was. Only the pad overrides
// change, so the bus loop and cia_bus_watch_ports() keep their timing.
extern uint32_t cia_bus_hold_lo, cia_bus_hold_hi;
// Core 0: force the output enables of those pins off (true), or give them
// back (false).
void cia_bus_hold(bool on);

// Bypass the input synchronizers of the bus pins (saves two clocks, at the
// risk of a metastable read on an edge).
void cia_bus_set_sync_bypass(bool on);

// The bus loop, on core 1, with interrupts off. Never returns.
void cia_bus_run(cia_t *cia, const cia_board_t *board) __attribute__((noreturn));

// Core 0, again and again once core 1 runs cia_bus_run(): watches the port
// pins and puts what PRA and PRB read in the read driver's entry when they
// change (#184); gives the TOD edges of cia_bus_tod_rate() and calls
// cia_bus_poll(), and blinks the heartbeat. While PHI2 runs it does not
// return, and interrupts wait, so that core 0 is never away when a port line
// changes; only after `run_us` microseconds if that is not 0 (the bench, so
// that its serial commands are answered even if PHI2 never stops), and not
// even then if cia_bus_watch_stay says so. While
// the bus stands still it returns after `us` microseconds, or earlier when
// an interrupt is pending. A read of PRA or PRB shows the pins as they were
// at the last look.
void cia_bus_watch_ports(const cia_board_t *board, uint32_t us, uint32_t run_us);

// Core 0: 0, or what cia_bus_watch_ports() calls after run_us with PHI2
// running, before it returns (#385): true keeps it in the watcher for run_us
// more. The port pins wait for it, so it comes only in the high half of PHI2,
// as the hooks below, and must be short and not in flash. Interrupts are held.
// The board build checks PHI2's rate with it (firmware/cia/board_watch.h).
extern bool (*volatile cia_bus_watch_stay)(void);

// Core 0, in a build with CIA_WATCH_HOOK 1 (the supervisor's link, #229, and
// CIA 1 with the USB host, #228):
// cia_bus_watch_ports() also calls cia_bus_watch_hook, if it is set, every
// cia_bus_hook_us microseconds, while PHI2 runs too, in its turn with the
// TOD edges, the poll and the heartbeat. The port pins wait while it runs,
// so it must be short: the build with CIA_BUS_AWAY 1 counts it in `away`.
// The hook returns 0, or in how many microseconds it wants its next call
// (once), for work in two steps (RESTORE's pulse, #92).
// Other builds leave the watcher as it is.
#ifndef CIA_WATCH_HOOK
#define CIA_WATCH_HOOK 0
#endif
#if CIA_WATCH_HOOK
extern uint32_t (*volatile cia_bus_watch_hook)(void);
extern volatile uint32_t cia_bus_hook_us;
// The time that the watcher counts the next call's cia_bus_hook_us from: the
// hook ran at `now` and returned `wait`.
static inline uint32_t cia_bus_hook_from(uint32_t now, uint32_t wait, uint32_t hook_us) {
    return wait ? now + wait - hook_us : now;
}
// And cia_bus_watch_fast, if it is set, in the same turn and half of PHI2,
// but whenever one of the lines in cia_bus_fast_low_hi (GPIO32 up, as bits
// of gpio_hi_in) is low, or its last call returned true: for the
// supervisor's I2C link (#229), which needs a look while SCL is low.
extern bool (*volatile cia_bus_watch_fast)(void);
extern volatile uint32_t cia_bus_fast_low_hi;
#endif

// Core 0: core 1's passes so far, one per cycle of PHI2 (for the link's
// status, #229).
uint32_t cia_bus_passes(void);

// Core 0: the registers at the end of a cycle, four to a word, register 4n
// in bits 0 to 7 of word n. For debugging. False if PHI2 stands still.
bool cia_bus_image(uint32_t out[4]);

#ifdef __cplusplus
}
#endif

#endif
