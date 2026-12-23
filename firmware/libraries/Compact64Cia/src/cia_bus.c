// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus interface of the CIA controllers, see cia_bus.h.

#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)

#include "cia_bus.h"

#include <string.h>

#include "cia_bus.pio.h"
#include "cia_core.h"
#include "cia_pass.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/busctrl.h"
#include "hardware/structs/nvic.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/syscfg.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico.h"

#pragma GCC optimize("O3")

#define SM_READ 0u
#define SM_CYCLE 1u
// The access sampler is on PIO2: with the delay before its sample (#247)
// the three programs no longer fit into PIO0's 32 instructions.
#define RISE_PIO pio2
#define SM_RISE 0u
#define EMPTY_CYCLE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_CYCLE))
#define EMPTY_RISE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_RISE))
// An image word as the read driver takes it (cia_bus.pio): the plain word
// (register 4n + k in bits 8k to 8k + 7) rotated left by 8, so that one
// `out pins` of 8 * (3 - k) bits, shifting left, drives register 4n + k.
#define IMAGE_WORD(w) (((uint32_t)(w) << 8) | ((uint32_t)(w) >> 24))
static inline uint32_t image_word(uint32_t w) { return IMAGE_WORD(w); }
// What `out pins, n` (OUT_COUNT 8, shifting left, n = 8 * (3 - k), 0 for 32)
// drives from the word w: register 4n + k must be byte k of the plain word.
#define OUT_BYTE(w, n) ((n) == 0 ? (uint32_t)(w) & 0xFFu : ((uint32_t)(w) >> (32u - (n))) & 0xFFu)
#define IMAGE_TEST 0x44332211u
_Static_assert(OUT_BYTE(IMAGE_WORD(IMAGE_TEST), 24) == 0x11u && OUT_BYTE(IMAGE_WORD(IMAGE_TEST), 16) == 0x22u &&
                   OUT_BYTE(IMAGE_WORD(IMAGE_TEST), 8) == 0x33u && OUT_BYTE(IMAGE_WORD(IMAGE_TEST), 0) == 0x44u,
               "image_word() and cia_read's `out pins, 8 * (3 - k)` disagree");

// The bits of the access word that the rise word does not have yet.
#define CIA_S_ACCESS ((0xFu << CIA_GPIO_A0) | CIA_S_RW | CIA_S_CS)

// Cortex-M33 cycle counter (DWT), per core.
#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

volatile cia_bus_stats_t cia_bus_stats;
#if CIA_BUS_TRACE == 1
// Every pass of the last batch (from its reset on): start, ready, the
// sample with, in bits 27 to 31, what the pass did (tuning only), the end of
// the clock, the end of the pins, of TOD and of the pass.
uint32_t cia_bus_trace[CIA_BUS_TRACE_N][CIA_BUS_TRACE_W];
static uint32_t *tr_p = cia_bus_trace[0];
#elif CIA_BUS_TRACE == 2
volatile cia_bus_count_t cia_bus_count = {.ready_min = 0xFFFFFFFFu};

// Core 0, after it printed them. A pass that ends meanwhile may be lost.
void cia_bus_count_clear(void) {
    volatile cia_bus_count_t *const n = &cia_bus_count;
    n->passes = 0;
    for (unsigned i = 0; i < CIA_TR_BITS; i++) {
        n->how[i] = 0;
    }
    for (unsigned i = 0; i < CIA_BUS_COUNT_BINS; i++) {
        n->ready_hist[i] = 0;
    }
    n->ready_min = 0xFFFFFFFFu;
    n->ready_max = 0;
}
#endif
static volatile uint32_t cia_bus_tod_edges;
volatile bool cia_bus_tod_pin;
volatile uint32_t __scratch_y("cia_watch_data") cia_bus_poll_run_us = 1000000;
volatile bool cia_bus_irq_push_pull;
volatile bool cia_bus_serial_push_pull;

// Bus inputs: A0 to A3, CNT, SP, ~RESET, ~FLAG, PHI2, R/~W, ~CS.
#define BUS_INPUTS                                                                  \
    ((0xFu << CIA_GPIO_A0) | (1u << CIA_GPIO_CNT) | (1u << CIA_GPIO_SP) |           \
     (1u << CIA_GPIO_RESET) | (1u << CIA_GPIO_FLAG) | (1u << CIA_GPIO_PHI2) |       \
     (1u << CIA_GPIO_RW) | (1u << CIA_GPIO_CS))

void cia_bus_set_sync_bypass(bool on) {
    syscfg_hw->proc_in_sync_bypass = on ? BUS_INPUTS | 0xFFu : 0u;
    pio0->input_sync_bypass = on ? BUS_INPUTS | 0xFFu : 0u;
    RISE_PIO->input_sync_bypass = on ? BUS_INPUTS : 0u;
    // CIA 2's bank program on PIO1 samples the same inputs (and D0, D1).
    pio1->input_sync_bypass = on ? BUS_INPUTS | 0xFFu : 0u;
}

_Static_assert(CIA_BUS_SAMPLE_CLOCKS >= 2 && CIA_BUS_SAMPLE_CLOCKS <= 64, "CIA_BUS_SAMPLE_CLOCKS: 2 to 64");

// The delay field of a PIO instruction (bits 8 to 12; no side-set here).
static uint16_t with_delay(uint16_t ins, uint32_t d) {
    return (uint16_t)((ins & ~0x1F00u) | (d << 8));
}

// d clocks of delay at pre and pre2 (up to 62).
static void set_delays(uint16_t *ins, unsigned pre, unsigned pre2, uint32_t d) {
    const uint32_t a = d > 31u ? 31u : d;
    ins[pre] = with_delay(ins[pre], a);
    ins[pre2] = with_delay(ins[pre2], d - a);
}

void cia_bus_set_sample(uint16_t *ins, unsigned pre, unsigned pre2) {
    // The wait and the instruction after it take a clock each.
    set_delays(ins, pre, pre2, CIA_BUS_SAMPLE_CLOCKS - 2u);
}

// The programs with the sample delays, in RAM, before they are loaded.
static uint16_t read_ins[sizeof(cia_read_program_instructions) / sizeof(uint16_t)];
static uint16_t rise_ins[sizeof(cia_rise_program_instructions) / sizeof(uint16_t)];

void cia_bus_init(void) {
    // Every bus pin an input without pulls (erratum E9); D0 to D7 to PIO0,
    // released. ~IRQ, CNT and SP: open drain, released.
    for (uint gpio = 0; gpio <= CIA_GPIO_CS; gpio++) {
        if (gpio >= 14 && gpio <= 20 && gpio != CIA_GPIO_TOD_BENCH) {
            continue;  // controller pins, set up by the controller
        }
        gpio_init(gpio);
        gpio_disable_pulls(gpio);
        gpio_set_input_enabled(gpio, true);
    }
    for (uint gpio = CIA_GPIO_D0; gpio < CIA_GPIO_D0 + 8; gpio++) {
        gpio_set_drive_strength(gpio, GPIO_DRIVE_STRENGTH_4MA);
        pio_gpio_init(pio0, gpio);
    }
    gpio_put(CIA_GPIO_IRQ, false);
    gpio_set_dir(CIA_GPIO_IRQ, GPIO_IN);  // released; output enable pulls low

    pio_claim_sm_mask(pio0, (1u << SM_READ) | (1u << SM_CYCLE));
    pio_claim_sm_mask(RISE_PIO, 1u << SM_RISE);

    // cia_read: the sample CIA_BUS_SAMPLE_CLOCKS after the rise, and the
    // image still taken 71 clocks after it, as before #247: `mov x, status`
    // runs CIA_BUS_SAMPLE_CLOCKS + 10 clocks plus the delays at post1 and
    // post2 after the wait sees PHI2 high (later only for a sample after
    // clock 61).
    memcpy(read_ins, cia_read_program_instructions, sizeof(read_ins));
    cia_bus_set_sample(read_ins, cia_read_offset_pre, cia_read_offset_pre2);
    // From the sample (the instruction after pre2) to `mov x, status`
    // (read): 10 clocks without the delays at post1 and post2, which must
    // fit into their 5-bit fields (CIA_BUS_SAMPLE_CLOCKS is at least 2).
    _Static_assert(cia_read_offset_read - (cia_read_offset_pre2 + 1u) == 10u &&
                       cia_read_offset_pre2 < cia_read_offset_post1 && cia_read_offset_post1 < cia_read_offset_post2 &&
                       cia_read_offset_post2 < cia_read_offset_read,
                   "cia_read: 10 clocks from the sample to mov x, status, and 61 below");
    _Static_assert((61u - 2u) - (61u - 2u) / 2u <= 31u, "cia_read: post1 and post2 delays");
    {
        const uint32_t post = CIA_BUS_SAMPLE_CLOCKS <= 61 ? 61u - CIA_BUS_SAMPLE_CLOCKS : 0u;
        read_ins[cia_read_offset_post1] = with_delay(read_ins[cia_read_offset_post1], post / 2u);
        read_ins[cia_read_offset_post2] = with_delay(read_ins[cia_read_offset_post2], post - post / 2u);
    }
    pio_program_t prog = cia_read_program;
    prog.instructions = read_ins;
    uint off = pio_add_program(pio0, &prog);
    pio_sm_config c = cia_read_program_get_default_config(off);
    sm_config_set_in_pins(&c, CIA_GPIO_A0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS - CIA_GPIO_A0 + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_pins(&c, CIA_GPIO_D0, 8);
    sm_config_set_out_shift(&c, false, false, 32);  // left: see image_word()
    sm_config_set_jmp_pin(&c, CIA_GPIO_PHI2);
    sm_config_set_mov_status(&c, STATUS_IRQ_SET, CIA_PIO_IRQ_READY);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(pio0, SM_READ, off, &c);
    pio_sm_set_pindirs_with_mask(pio0, SM_READ, 0, 0xFFu << CIA_GPIO_D0);

    off = pio_add_program(pio0, &cia_cycle_program);
    c = cia_cycle_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_jmp_pin(&c, CIA_GPIO_PHI2);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(pio0, SM_CYCLE, off, &c);

    memcpy(rise_ins, cia_rise_program_instructions, sizeof(rise_ins));
    // cia_rise: besides the delays, its wait, the rise word's sample and
    // push, and the access word's sample take a clock each.
    set_delays(rise_ins, cia_rise_offset_pre, cia_rise_offset_pre2,
               CIA_BUS_SAMPLE_CLOCKS > 4 ? CIA_BUS_SAMPLE_CLOCKS - 4u : 0u);
    prog = cia_rise_program;
    prog.instructions = rise_ins;
    off = pio_add_program(RISE_PIO, &prog);
    c = cia_rise_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(RISE_PIO, SM_RISE, off, &c);

    pio_set_sm_mask_enabled(pio0, (1u << SM_READ) | (1u << SM_CYCLE), true);
    pio_sm_set_enabled(RISE_PIO, SM_RISE, true);

    // The bus loop gets the bus fabric first.
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
}

#define STALL_CYCLE (1u << (PIO_FDEBUG_RXSTALL_LSB + SM_CYCLE))
#define STALL_RISE (1u << (PIO_FDEBUG_RXSTALL_LSB + SM_RISE))

// In step with the samplers: right after a PHI2 fall, with both FIFOs
// empty, so that the next word is a rise word and each rise has its fall.
// The access sampler may still push its access word just after the fall, if
// it started with PHI2 high less than CIA_BUS_SAMPLE_CLOCKS before it (at the start):
// so its FIFO is emptied that long after the fall (the SMs run at the
// system clock), well before the next rise.
static void __not_in_flash_func(resync)(void) {
    pio_hw_t *const pio = pio0;
    while (!(pio->fstat & EMPTY_CYCLE)) {
        (void)pio->rxf[SM_CYCLE];
    }
    while (pio->fstat & EMPTY_CYCLE) {
    }
    busy_wait_at_least_cycles(CIA_BUS_SAMPLE_CLOCKS + 8u);
    while (!(RISE_PIO->fstat & EMPTY_RISE)) {
        (void)RISE_PIO->rxf[SM_RISE];
    }
    while (!(pio->fstat & EMPTY_CYCLE)) {
        (void)pio->rxf[SM_CYCLE];
    }
}

// What the loop keeps besides the model's core. Core 0 only touches the
// counters (which only count up), request and image_wanted.
typedef struct {
    uint32_t passes, lagging, early;
    volatile bool request;  // from core 0: take_request()
    volatile bool image_wanted;
    bool in_reset, serial_drives;
    bool irq_pp, serial_pp, tod_pin;  // settings, read again at a request
    uint32_t irq_shown;               // CIA_CORE_IRQ while ~IRQ is low
    volatile uint32_t *irq_togl, *cnt_sp_togl;
    uint32_t tod_seen;     // TOD edges taken from cia_bus_tod_edges
    // The port output levels as last given to the board: outputs() is only
    // called when they change.
    uint32_t levels;
    uint32_t cnt_sp;  // k.sr_out when CNT and SP were last set
    cia_core_t k;     // the model's core
    cia_core_before_t before;  // cia_core_before() for a write's cia_core_write_late()
    cia_t cia_m;      // and the rest of it: a copy of cia_bus_run()'s
    // The board's hooks (refresh()), last, as the loop seldom needs them:
    // where they do not move what it needs all the time.
    volatile bool board_changed;  // from core 0: cia_bus_board_changed()
    uint32_t levels_in_pins;      // the port output levels that pins() depends on (board->refresh())
    uint32_t timer_late;          // PB6 and PB7 among those, which outputs() takes
    uint32_t (*pins_fn)(uint32_t, uint32_t, uint32_t);  // board->pins, or ->pins_levels with levels_in_pins
    uint32_t port_a_given;  // PRA and DDRA bits 0 and 1 as last given to board->port_a, or ~0
} loop_t;

static loop_t __scratch_x("cia") L;

// A read of PRA or PRB must show a change on the port's pins made 300 ns
// (the 6526's port setup time, T_PS) or more before PHI2 rises (#184). A
// pass on core 1 looked at the pins before PHI2 fell, too early, and had no
// time to look again. So core 0 watches them (cia_bus_watch_ports()), and
// puts a new image of PRA and PRB in the read driver's entry 0 (PRA, PRB,
// DDRA, DDRB) each time they change, within about 130 clocks.
//
// The image also depends on DDRA, DDRB and the port output levels, which
// core 1 changes. A pass that changes them writes the image itself, before
// the ready flag (core 0 might be too late for a read in the next cycle),
// from core 0's last look (P.pins). Then it posts them in P.state and rings:
// a word in the SIO FIFO to core 0, which looks again with them. When the
// FIFO is full, core 0 has words still to take, and reads P.state after
// them.
typedef struct {
    volatile uint32_t state;  // from core 1: the levels in bits 0 to 15, DDRA and DDRB above
    volatile uint32_t pins;   // from core 0: what pins() returned last (cia_bus_image())
} ports_t;
static ports_t __scratch_x("cia_ports") P;  // with L: core 1 uses it more often

static inline void ring_core0(void) {
    __dmb();  // P.state, L.pins_fn before the word
    if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS) {
        sio_hw->fifo_wr = 0;
    }
}

static inline void post_ports(const cia_t *cia, uint32_t levels) {
    P.state = cia_core_ports_word(cia, levels);
    ring_core0();
}

// ~IRQ, CNT and SP are open drain: the output enable pulls them low. On the
// bench they are push-pull (cia_bus_irq_push_pull, cia_bus_serial_push_pull),
// as it has no real pull-ups. The functions here set them up in full; after
// that the loop only toggles what changes, with one store to L.irq_togl or
// L.cnt_sp_togl: the output enables, or the levels.
static void __attribute__((noinline)) __not_in_flash_func(show_irq)(void) {
    const uint32_t pin = 1u << CIA_GPIO_IRQ;
    if (L.irq_pp) {
        L.irq_togl = &sio_hw->gpio_togl;
        if (L.irq_shown) {
            sio_hw->gpio_clr = pin;
        } else {
            sio_hw->gpio_set = pin;
        }
        sio_hw->gpio_oe_set = pin;
    } else {
        L.irq_togl = &sio_hw->gpio_oe_togl;
        if (L.irq_shown) {
            sio_hw->gpio_clr = pin;
            sio_hw->gpio_oe_set = pin;
        } else {
            sio_hw->gpio_oe_clr = pin;
            sio_hw->gpio_clr = pin;
        }
    }
}

#define SERIAL_PINS (CIA_CORE_CNT | CIA_CORE_SP)
_Static_assert(CIA_CORE_CNT == CIA_S_CNT && CIA_CORE_SP == CIA_S_SP, "CNT and SP in cia_core.h");

// The start or end of the serial port's output mode. levels:
// cia_core_t.sr_out, whose CNT and SP are the pins' bits.
static void __attribute__((noinline)) __not_in_flash_func(show_serial)(uint32_t levels, bool drives) {
    const uint32_t high = levels & SERIAL_PINS, low = high ^ SERIAL_PINS;
    L.cnt_sp = levels;
    L.serial_drives = drives;
    L.cnt_sp_togl = L.serial_pp ? &sio_hw->gpio_togl : &sio_hw->gpio_oe_togl;
    if (!drives) {
        // Push-pull drives them high first, as the bench's pull-ups take
        // microseconds.
        if (L.serial_pp) {
            sio_hw->gpio_set = SERIAL_PINS;
            busy_wait_at_least_cycles(15);  // 50 ns
        }
        sio_hw->gpio_oe_clr = SERIAL_PINS;
        sio_hw->gpio_clr = SERIAL_PINS;
    } else if (L.serial_pp) {
        sio_hw->gpio_set = high;
        sio_hw->gpio_clr = low;
        sio_hw->gpio_oe_set = SERIAL_PINS;
    } else {
        sio_hw->gpio_oe_clr = high;
        sio_hw->gpio_clr = SERIAL_PINS;
        sio_hw->gpio_oe_set = low;
    }
}

// EDGES, EDGE_OTHER and EDGE_OWN_CNT: cia_pass.h.

// What follows from refresh().
static void __not_in_flash_func(settle_board)(const cia_board_t *board) {
    L.timer_late = 0xC000u & L.levels_in_pins;
    L.pins_fn = L.levels_in_pins && board->pins_levels ? board->pins_levels : board->pins;
}

// The board's hooks give other results from now on: outputs() at once, and
// pins() on core 0 (cia_bus_watch_ports()).
static void __attribute__((noinline)) __not_in_flash_func(refresh)(const cia_board_t *board) {
    if (board->refresh) {
        L.levels_in_pins = board->refresh();
    }
    settle_board(board);
    board->outputs(L.levels, 0xFFFFu);
    ring_core0();  // pins() again
}

// What core 0 asked for: the settings, a TOD edge or an image for debugging.
// Rare, so a pass only looks at L.request. Returns the edges to look at from
// now on.
static uint32_t image_copy[4];
static uint32_t __attribute__((noinline)) __not_in_flash_func(take_request)(const cia_t *cia, const cia_board_t *board,
                                                                           uint32_t counters, uint32_t ctrl) {
    L.request = false;
    __dmb();  // what it is for, as it is after this
    L.irq_pp = cia_bus_irq_push_pull;
    L.tod_pin = cia_bus_tod_pin;
    show_irq();
    if (L.serial_pp != cia_bus_serial_push_pull) {
        L.serial_pp = cia_bus_serial_push_pull;
        show_serial(L.cnt_sp, L.serial_drives);
    }
    if (L.image_wanted) {
        image_copy[0] = cia_core_ports_word(cia, P.pins & (L.levels | board->pins_only));
        image_copy[1] = counters;
        image_copy[2] = cia_core_tod_word(cia);
        image_copy[3] = ctrl;
        __dmb();
        L.image_wanted = false;
    }
    if (L.tod_pin) {
        L.tod_seen = cia_bus_tod_edges;
    }
    if (L.board_changed) {
        refresh(board);
        __dmb();
        L.board_changed = false;
    }
    return EDGES | EDGE_OTHER | (L.tod_pin ? CIA_S_TOD_BENCH : 0);
}

void __attribute__((section(".scratch_y.cia_tod_edge"))) cia_bus_tod_edge(void) {
    cia_bus_tod_edges = cia_bus_tod_edges + 1;
    __dmb();
    L.request = true;
}

uint32_t cia_bus_tod_given(void) { return cia_bus_tod_edges; }

// The TOD reference from the crystal (#157), given by cia_bus_watch_ports():
// edge k of each second at k * 1,000,000 / hz us, so that 60 Hz takes 16,666
// or 16,667 us in turn and the edges do not drift.
static uint32_t __scratch_y("cia_tod") tod_hz, tod_k, tod_base, tod_due, tod_last;

void cia_bus_tod_rate(unsigned hz) {
    const uint32_t irqs = save_and_disable_interrupts();
    tod_hz = hz;
    tod_k = 0;
    tod_base = time_us_32();
    tod_due = tod_base + (hz ? 1000000u / hz : 0);
    restore_interrupts(irqs);
}

uint32_t cia_bus_tod_last_us(void) { return tod_last; }

void cia_bus_board_changed(void) {
    __dmb();  // what changed, first
    L.board_changed = true;
    __dmb();
    L.request = true;
}

bool cia_bus_board_pending(void) {
    const bool pending = L.board_changed;
    __dmb();
    return pending;
}

bool cia_bus_image(uint32_t out[4]) {
    L.image_wanted = true;
    __dmb();
    L.request = true;
    for (uint32_t t0 = time_us_32(); L.image_wanted;) {
        if (time_us_32() - t0 > 100000) {
            return false;  // no PHI2
        }
    }
    memcpy(out, image_copy, sizeof(image_copy));
    return true;
}

// Core 0: adds what core 1 counted since the last call to cia_bus_stats.
// In SCRATCH_Y, with its data, as cia_bus_watch_ports() calls it.
void __attribute__((noinline, section(".scratch_y.cia_poll"))) cia_bus_poll(void) {
    static uint32_t __scratch_y("cia_poll_data") passes, lagging, early;
    const uint32_t irqs = save_and_disable_interrupts();
    volatile cia_bus_stats_t *const st = &cia_bus_stats;
    volatile loop_t *const l = &L;
    uint32_t v = l->passes;
    st->cycles += v - passes;
    passes = v;
    v = l->lagging;
    st->lagging += v - lagging;
    lagging = v;
    v = l->early;
    st->early += v - early;
    early = v;
    // The read driver's flag for a read it gave up on is sticky: one or more
    // since the last look.
    if (pio0->irq & (1u << CIA_PIO_IRQ_MISSED)) {
        pio0->irq = 1u << CIA_PIO_IRQ_MISSED;
        st->missed++;
    }
    // So is the PIO's stall flag: one or more samples were lost.
    static bool __scratch_y("cia_poll_data") irq_pp, tod_pin;
    if ((pio0->fdebug & STALL_CYCLE) || (RISE_PIO->fdebug & STALL_RISE) || irq_pp != cia_bus_irq_push_pull || tod_pin != cia_bus_tod_pin) {
        irq_pp = cia_bus_irq_push_pull;
        tod_pin = cia_bus_tod_pin;
        __dmb();
        L.request = true;
    }
    restore_interrupts(irqs);
}

void cia_bus_clear_stats(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    cia_bus_poll();
    memset((void *)&cia_bus_stats, 0, sizeof(cia_bus_stats));
    restore_interrupts(irqs);
}

// ~RESET: the model, the port outputs, CNT, SP and ~PC as after a reset. The
// caller shows the image.
static void __attribute__((noinline)) __not_in_flash_func(reset)(cia_t *cia, cia_core_t *k, const cia_board_t *board) {
    if (!L.in_reset) {
        cia_bus_stats.resets++;
        L.in_reset = true;
    }
    cia_reset(cia);
    cia_core_init(k, cia);
    L.tod_seen = cia_bus_tod_edges;  // TOD stands still in a reset
    L.irq_shown = 0;
    show_irq();
    sio_hw->gpio_oe_clr = board->pc_mask;
    show_serial(CIA_CORE_CNT | CIA_CORE_SP, false);
    L.levels = cia_core_levels(k);  // all released
    board->outputs(L.levels, 0xFFFFu);
    L.port_a_given = ~0u;
}

// After a write to PRA or DDRA, or a reset: board->port_a, if bits 0 and 1
// of either changed (CIA 2's VIC-II bank; the board takes no more).
static void __attribute__((noinline)) __not_in_flash_func(port_a)(const cia_t *cia, const cia_board_t *board) {
    const uint32_t given = (cia->pra & 3u) | ((cia->ddra & 3u) << 2);
    if (given != L.port_a_given) {
        L.port_a_given = given;
        board->port_a(cia->pra, cia->ddra);
    }
}

// One pass per cycle, the same for every cycle. It begins at the PHI2 rise
// (cia_rise's rise word), before the access is known: that comes
// CIA_BUS_SAMPLE_CLOCKS later (its access word, #247). Nearly always it runs
// the model's clock at once, as before #247, and takes the access after it
// (a short tail: cia_core_no_reload() says when the result is the same;
// a read of ICR then takes cia_core_read_icr_late()). In a cycle with a CNT
// or ~FLAG edge or a timer reload, or when the access word is in already
// (behind), the access comes first. Then it does all it can, waits for the
// fall (cia_cycle: the cycle's end, and a write's data), then shows the next
// cycle's image and sets the ready flag: the read driver clears the flag at
// the fall. In a cycle with a write the model's clock goes first, as nearly
// always nothing in it depends on the data (cia_core_write_late()); only the
// write itself and the pins are left for after the fall. TOD edges come after
// the pins.
//
// Behind (the next cycle's rise is in already), a pass looks at that cycle
// first: only for a read of the chip does it show the image, and work out
// what PRA and PRB read. So the loop catches up fast. At 300 MHz a cycle has
// about 304 clocks at 100 % PAL; a pass takes about 150 to 250, and about
// 300 if it takes a write, as that waits half a cycle for its data.
//
// The model (k and cia) is in L, with the loop's other data, so that one
// register addresses all of it. As a local, k took registers that the rest
// of the loop then spilled.

// In SCRATCH_Y, with its data: core 0 then fetches nothing from flash, whose
// misses took it away for up to 3.6 us, nor from the SRAM that core 1 uses.
// So are the functions it calls, cia_bus_poll() and cia_bus_tod_edge().
void __attribute__((noinline, section(".scratch_y.cia_watch"))) cia_bus_watch_ports(const cia_board_t *board,
                                                                                    uint32_t us, uint32_t run_us) {
    // ddrs: the upper half of state (DDRA, DDRB) as image_word() puts it.
    static uint32_t __scratch_y("cia_watch_data") last_in, last_in_hi, state, ddrs, t_poll, t_beat;
    static uint32_t (*__scratch_y("cia_watch_data") pins_fn)(uint32_t, uint32_t, uint32_t);
    const uint32_t in_mask = board->in_mask, in_mask_hi = board->in_mask_hi, pins_only = board->pins_only;
    const uint32_t t0 = time_us_32();
    // Interrupts wait while PHI2 runs: they would take core 0 away for
    // microseconds, and a read in that time would see old pins. They run
    // when the bus stands still (between the bench's batches). What core 0
    // has to do while PHI2 runs, it does every 16 looks, one thing at a
    // time: a TOD edge, cia_bus_poll() (every cia_bus_poll_run_us), or the
    // heartbeat.
#if CIA_BUS_AWAY
    static uint32_t __scratch_y("cia_watch_data") c_left;
    static bool __scratch_y("cia_watch_data") left_running;
    DEMCR |= 1u << 24;  // TRCENA: core 0's cycle counter
    DWT_CTRL |= 1u;     // CYCCNTENA
    if (left_running && DWT_CYCCNT - c_left > cia_bus_stats.away) {
        cia_bus_stats.away = DWT_CYCCNT - c_left;
    }
#endif
    const uint32_t irqs = save_and_disable_interrupts();
    uint32_t passes_seen = ~0u, t_moved = t0;
    bool fresh = true;  // look again: P.state or pins_fn may be new
    for (uint32_t n = 0;; n++) {
        if (fresh || (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS)) {
            while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) {
                (void)sio_hw->fifo_rd;
            }
            __dmb();
            state = P.state;
            ddrs = image_word(state & 0xFFFF0000u);
            pins_fn = L.pins_fn;
            fresh = true;
        }
        const uint32_t in = sio_hw->gpio_in & in_mask;
        const uint32_t in_hi = sio_hw->gpio_hi_in & in_mask_hi;
        if (fresh || in != last_in || in_hi != last_in_hi) {
            fresh = false;
            last_in = in;
            last_in_hi = in_hi;
            if (pins_fn) {
                const uint32_t levels = state & 0xFFFFu;
                const uint32_t pins = pins_fn(in, in_hi, levels);
                pio0->rxf_putget[SM_READ][0] = image_word(pins & (levels | pins_only)) | ddrs;
                P.pins = pins;
            }
        }
        if (n & 15u) {
            continue;
        }
#if CIA_BUS_AWAY
        const uint32_t c0 = DWT_CYCCNT;
#endif
        const uint32_t now = time_us_32();
        // The bus stands still when core 1 has made no pass for
        // CIA_BUS_IDLE_US. Sixteen looks take less than a cycle at low
        // speeds, so no new pass in them does not mean that.
        const uint32_t passes = ((volatile loop_t *)&L)->passes;
        if (passes != passes_seen) {
            passes_seen = passes;
            t_moved = now;
        }
        const bool idle = now - t_moved >= CIA_BUS_IDLE_US;
        if (tod_hz && (int32_t)(now - tod_due) >= 0) {
            cia_bus_tod_edge();
            tod_last = now;
            if ((int32_t)(now - tod_due) > 5000) {  // core 0 was away (start-up): no burst
                tod_base = now;
                tod_k = 0;
            } else if (++tod_k == tod_hz) {
                tod_k = 0;
                tod_base += 1000000u;
            }
            tod_due = tod_base + (tod_k + 1u) * 1000000u / tod_hz;
        } else if (now - t_poll >= (idle ? CIA_BUS_POLL_US : cia_bus_poll_run_us)) {
            t_poll = now;
            cia_bus_poll();
        } else if (now - t_beat >= 500000u) {
            t_beat = now;
            sio_hw->gpio_hi_togl = board->heartbeat_hi;
        }
        if (idle ? (nvic_hw->ispr[0] & nvic_hw->iser[0]) || (nvic_hw->ispr[1] & nvic_hw->iser[1]) || now - t0 >= us
                 : run_us && now - t0 >= run_us) {
#if CIA_BUS_AWAY
            left_running = !idle;
            c_left = DWT_CYCCNT;
#endif
            restore_interrupts(irqs);
            return;
        }
#if CIA_BUS_AWAY
        if (!idle && DWT_CYCCNT - c0 > cia_bus_stats.away) {
            cia_bus_stats.away = DWT_CYCCNT - c0;
        }
#endif
    }
}

// In chg, with CIA_CORE_PORTS, CIA_CORE_TOD, CIA_CORE_LEVELS and
// CIA_CORE_SERIAL.
#define CHG_PC 0x20u      // ~PC goes low: port B was accessed
#define CHG_PC_OFF 0x40u  // and goes high again in the cycle after
#define CHG_PORT_A_LATE 0x400u  // board->port_a waited a pass for time to spare

void __not_in_flash_func(cia_bus_run)(cia_t *cia_given, const cia_board_t *board_flash) {
    (void)save_and_disable_interrupts();
#if CIA_BUS_TRACE
    DEMCR |= 1u << 24;  // TRCENA
    DWT_CTRL |= 1u;     // CYCCNTENA
#endif
    pio_hw_t *const pio = pio0;
    const cia_board_t board = *board_flash;

    memset(&L, 0, sizeof(L));
    // The model in L, as the loop's other data, so that one register
    // addresses all of it.
    L.cia_m = *cia_given;
#define cia (&L.cia_m)
#define k L.k
    if (board.refresh) {
        L.levels_in_pins = board.refresh();
    }
    settle_board(&board);
    reset(cia, &k, &board);
    uint32_t watch = take_request(cia, &board, k.counters, k.ctrl);
    uint32_t prev = EDGES;
    post_ports(cia, L.levels);
    pio->rxf_putget[SM_READ][1] = image_word(k.counters);
    pio->rxf_putget[SM_READ][2] = image_word(cia_core_tod_word(cia));
    pio->rxf_putget[SM_READ][3] = image_word(k.ctrl);
    pio->irq = 1u << CIA_PIO_IRQ_MISSED;  // from before the loop
    pio->irq_force = 1u << CIA_PIO_IRQ_READY;
    resync();
    pio->fdebug = STALL_CYCLE;
    RISE_PIO->fdebug = STALL_RISE;

    uint32_t chg = CIA_CORE_PORT_A;  // what is still to be shown or set
    uint32_t a = 0;                  // the access word, once have_a
    bool have_a;
#if CIA_BUS_TRACE
    uint32_t tr_how;  // CIA_TR_*: what the pass did
#endif
    for (;;) {
#if CIA_BUS_TRACE
        tr_how = (RISE_PIO->fstat & EMPTY_RISE) ? CIA_TR_WAITED : 0;
#endif
        while (RISE_PIO->fstat & EMPTY_RISE) {
        }
        uint32_t s = RISE_PIO->rxf[SM_RISE];  // the rise word
        have_a = false;
    cycle:;
#if CIA_BUS_TRACE
        const uint32_t t_start = DWT_CYCCNT;
#if CIA_BUS_TRACE == 1
        uint32_t t_clock0 = 0, t_a = 0;
#endif
        if (have_a) {
            tr_how |= CIA_TR_HAD_A;
        }
#endif
        // ~IRQ in the next cycle: ICR bit 7 as it was at the end of the last
        // one. Driven right after this cycle's fall.
        const uint32_t irq = k.ctrl & CIA_CORE_IRQ;

#define show_irq_now()                          \
    do {                                        \
        if (irq != L.irq_shown) {               \
            L.irq_shown = irq;                  \
            *L.irq_togl = 1u << CIA_GPIO_IRQ;   \
        }                                       \
    } while (0)

#if CIA_BUS_TRACE == 1
#define TR_FLAG(x) (tr_flags |= (x))
#else
#define TR_FLAG(x) ((void)0)
#endif
#define show_serial_now()                                                   \
    do {                                                                    \
        prev |= cia_pass_own_cnt(&k);                                       \
        TR_FLAG(1u << 30);                                                  \
        if (__builtin_expect(chg & CIA_CORE_SERIAL_DIR, 0)) {               \
            show_serial(k.sr_out, cia_core_serial_drives(&k));              \
        } else {                                                            \
            *L.cnt_sp_togl = (k.sr_out ^ L.cnt_sp) & SERIAL_PINS;           \
            L.cnt_sp = k.sr_out;                                            \
        }                                                                   \
        chg &= ~(CIA_CORE_SERIAL | CIA_CORE_SERIAL_DIR);                    \
    } while (0)

#if CIA_BUS_TRACE == 1
        uint32_t t_clock = 0, t_pins = 0, t_tod = 0, *tr_q, tr_flags = 0;
#endif
#define set_outputs()                                               \
    do {                                                            \
        if (!(levels_chg & ~0xC000u) && !(levels_chg & L.timer_late)) { \
            *board.timer_togl = levels_chg >> board.timer_shift;    \
        } else {                                                    \
            board.outputs(L.levels, levels_chg);                    \
        }                                                           \
    } while (0)

        uint32_t levels_chg = 0;  // port output levels that change
        bool behind = false;      // the next cycle's rise is in: next
        bool tail = false;        // the clock before the access (cia_pass_tail())
        bool fell = false;        // PHI2 has fallen: the cycle sampler's word is taken
        uint32_t next = 0, next_a = 0;
        bool next_have_a = false;

        // The inputs.
        const uint32_t edges = cia_pass_edges(&s, &prev, watch, L.cnt_sp);
        if (__builtin_expect(edges != 0, 0)) {
            if (!(s & CIA_S_RESET)) {
                reset(cia, &k, &board);
                while (pio->fstat & EMPTY_CYCLE) {
                }
                (void)pio->rxf[SM_CYCLE];
                if (!have_a) {
                    (void)RISE_PIO->rxf[SM_RISE];  // pushed before the fall
                }
                chg = CIA_CORE_PORTS | CIA_CORE_TOD | CIA_CORE_PORT_A;
                // The model's inputs are high after a reset; ~RESET stays
                // high in prev, so that each cycle of it comes here, and
                // the first one after it too.
                prev = EDGES | EDGE_OTHER | (s & CIA_S_TOD_BENCH);
                goto show;
            }
#if CIA_BUS_TRACE == 1
            if (L.in_reset) {
                // Here and not in reset(): the exerciser ends a batch with
                // a reset, which would overwrite the batch's passes.
                tr_p = cia_bus_trace[0];
            }
#endif
            L.in_reset = false;
        }

        // The access word, if it is in already (a pass that is behind).
        if (!have_a && !(RISE_PIO->fstat & EMPTY_RISE)) {
            a = RISE_PIO->rxf[SM_RISE];
            have_a = true;
#if CIA_BUS_TRACE
            tr_how |= CIA_TR_FOUND_A;
#endif
        }
        bool write = false;
        unsigned reg = 0;
        uint32_t step = 0;
        // In time, and the access can follow the clock (cia_pass_tail()):
        // the clock at once, as before #247, and the access after it, when
        // its word is in (the tail below). Nearly every cycle.
        tail = CIA_BUS_EARLY && cia_pass_tail(have_a, edges, &k);
#if CIA_BUS_TRACE
        // Why not the tail: every reason that holds, not only the first.
        tr_how |= ((edges & CIA_S_CNT) ? CIA_TR_CNT : 0) | ((edges & CIA_S_FLAG) ? CIA_TR_FLAG : 0) |
                  (cia_core_no_reload(&k) ? 0 : CIA_TR_RELOAD);
#endif
        if (__builtin_expect(tail, 1)) {
            L.before = cia_core_before(&k);  // in memory: the loop has no registers to spare
#if CIA_BUS_TRACE
            tr_how |= CIA_TR_EARLY;
#endif
        } else {
            // The order of cia_core.h: the access first.
            if (!have_a) {
                while (RISE_PIO->fstat & EMPTY_RISE) {
                }
                a = RISE_PIO->rxf[SM_RISE];
                have_a = true;
            }
#if CIA_BUS_TRACE == 1
            t_a = DWT_CYCCNT;
#endif
            // Nearly always the model's clock goes before a write, so that
            // little is left to do when its data comes, at the fall.
            reg = cia_s_reg(a);
            if (!(a & CIA_S_CS)) {
                if (reg == CIA_PRB) {
                    chg |= CHG_PC;
                }
                if (a & CIA_S_RW) {
                    chg |= cia_core_read_effects(&k, cia, reg);
                } else {
                    if (__builtin_expect(cia_core_write_first(&k, reg, edges & s & CIA_S_CNT), 0)) {
                        while (pio->fstat & EMPTY_CYCLE) {
                        }
                        const uint32_t d = pio->rxf[SM_CYCLE] & CIA_S_D;
                        fell = true;
                        show_irq_now();
                        chg |= cia_core_write(&k, cia, reg, d, s & CIA_S_CNT);
                    } else {
                        write = true;
                        L.before = cia_core_before(&k);
                    }
                }
            }
            if (edges & (CIA_S_CNT | CIA_S_FLAG)) {
                if (edges & CIA_S_CNT) {
                    step = cia_core_cnt(&k, cia, s & CIA_S_CNT, s & CIA_S_SP);
                }
                if (edges & ~s & CIA_S_FLAG) {
                    cia_core_flag(&k);
                }
            }
        }

#if CIA_BUS_TRACE == 1
        t_clock0 = DWT_CYCCNT;
#endif
        chg |= cia_core_clock(&k, cia, step);
#if CIA_BUS_TRACE == 1
        t_clock = DWT_CYCCNT;
        tr_flags |= (k.pipes & CIA_CORE_BOTH(CIA_P_RELOAD)) ? 1u << 31 : 0;
#endif

        if (__builtin_expect(tail, 1)) {
            // The tail: the access, CIA_BUS_SAMPLE_CLOCKS after the rise.
#if CIA_BUS_TRACE
            if (RISE_PIO->fstat & EMPTY_RISE) {
                tr_how |= CIA_TR_WAITED_A;
            }
#endif
            while (RISE_PIO->fstat & EMPTY_RISE) {
            }
            a = RISE_PIO->rxf[SM_RISE];
#if CIA_BUS_TRACE == 1
            t_a = DWT_CYCCNT;
#endif
            reg = cia_s_reg(a);
            if (!(a & CIA_S_CS)) {
                if (reg == CIA_PRB) {
                    chg |= CHG_PC;
                }
                if (!(a & CIA_S_RW)) {
                    write = true;
                } else if (__builtin_expect(reg == CIA_ICR, 0)) {
                    cia_core_read_icr_late(&k);
#if CIA_BUS_TRACE
                    tr_how |= CIA_TR_ICR_LATE;
#endif
                } else {
                    chg |= cia_core_read_effects(&k, cia, reg);
                }
            }
        }
        if (write) {
            while (pio->fstat & EMPTY_CYCLE) {
            }
            const uint32_t d = pio->rxf[SM_CYCLE] & CIA_S_D;
            fell = true;
            show_irq_now();
            if (reg == CIA_PRB) {
                // ~PC at once; CHG_PC, at the end, has it go high again a
                // cycle later.
                sio_hw->gpio_oe_set = board.pc_mask;
            }
            chg |= cia_core_write_late(&k, cia, &L.before, reg, d, s & CIA_S_CNT, edges & s & CIA_S_CNT, s & CIA_S_SP);
        }
        if (chg & (CIA_CORE_LEVELS | CIA_CORE_SERIAL)) {
            if (chg & CIA_CORE_LEVELS) {
                const uint32_t levels = cia_core_levels(&k);
                levels_chg = levels ^ L.levels;
                L.levels = levels;
                chg = (chg & ~CIA_CORE_LEVELS) | CIA_CORE_PORTS;
            }
            // The port lines, CNT or SP: at once if PHI2 has fallen, as in a
            // cycle with a write (the VIC-II bank and the serial bus are on
            // them). Else at the end, and so for PB6 and PB7 as timer outputs
            // that take outputs() (timer_late) in a pass without a write:
            // there is no time for it before the image at every underflow.
            if (fell || !(pio->fstat & EMPTY_CYCLE)) {
                if (levels_chg && !(__builtin_expect(L.timer_late != 0, 0) && !fell &&
                                    !(levels_chg & ~L.timer_late))) {
                    set_outputs();
                    levels_chg = 0;
                }
                if (chg & CIA_CORE_SERIAL) {
                    show_serial_now();
                }
            }
        }
#if CIA_BUS_TRACE == 1
        t_pins = DWT_CYCCNT;
#endif
        if (edges & (CIA_S_TOD_BENCH | EDGE_OTHER)) {
            if (edges & s & CIA_S_TOD_BENCH) {
                chg |= cia_core_tod(&k, cia);
            } else if ((edges & EDGE_OTHER) && !L.tod_pin && L.tod_seen != cia_bus_tod_edges) {
                L.tod_seen++;
                chg |= cia_core_tod(&k, cia);
                if (L.tod_seen != cia_bus_tod_edges) {
                    prev |= EDGE_OTHER;  // one per cycle
                }
            }
        }

        // Behind: the next rise word is in, and maybe its access word. If
        // that is not in yet, as if the next cycle reads the chip.
        behind = !(RISE_PIO->fstat & EMPTY_RISE);
        if (behind) {
            next = RISE_PIO->rxf[SM_RISE];
            if (!(RISE_PIO->fstat & EMPTY_RISE)) {
                next_a = RISE_PIO->rxf[SM_RISE];
                next_have_a = true;
            }
        }
        if (!behind || !next_have_a || (next_a & (CIA_S_CS | CIA_S_RW)) == CIA_S_RW) {
#if CIA_BUS_TRACE == 1
            t_tod = DWT_CYCCNT;
#endif
            if (!fell) {
                // CIA 2's VIC-II bank table after a write to PRA or DDRA, in
                // the wait for the fall, if PHI2 has not fallen yet. The
                // next write to either comes 3 cycles later at the earliest,
                // after 2 cycles without a write.
                if (__builtin_expect(chg & CIA_CORE_PORT_A, 0) && !behind && (pio->fstat & EMPTY_CYCLE)) {
                    chg &= ~(CIA_CORE_PORT_A | CHG_PORT_A_LATE);
                    if (board.port_a) {
                        port_a(cia, &board);
                    }
                }
                // Behind, PHI2 has fallen: the next rise is in.
                while (!behind && (pio->fstat & EMPTY_CYCLE)) {
                }
                (void)pio->rxf[SM_CYCLE];
                show_irq_now();
            }
        show:
            pio->rxf_putget[SM_READ][1] = image_word(k.counters);
            pio->rxf_putget[SM_READ][3] = image_word(k.ctrl);
            if (chg & (CIA_CORE_PORTS | CIA_CORE_TOD)) {
                if (chg & CIA_CORE_PORTS) {
                    // The image with core 0's last look, before the ready
                    // flag, as core 0 may be too late for the next read;
                    // then core 0 looks again with the new levels and DDRs.
                    const uint32_t state = cia_core_ports_word(cia, L.levels);
                    pio->rxf_putget[SM_READ][0] =
                        image_word(cia_core_ports_word(cia, P.pins & (L.levels | board.pins_only)));
                    P.state = state;
                    ring_core0();
                }
                chg &= ~(CIA_CORE_PORTS | CIA_CORE_TOD);
                pio->rxf_putget[SM_READ][2] = image_word(cia_core_tod_word(cia));
            }
            // The ready flag for the read in the next cycle. If PHI2 has
            // fallen again already, that read is over, and the flag would
            // stay for the one after, which would drive this image: so it
            // is taken back then (in time: the next read starts half a cycle
            // later). Set first, as most passes are in time.
            pio->irq_force = 1u << CIA_PIO_IRQ_READY;
            if (!(pio->fstat & EMPTY_CYCLE)) {
                pio->irq = 1u << CIA_PIO_IRQ_READY;
            }
        } else if (!fell) {
            (void)pio->rxf[SM_CYCLE];  // in before the next rise
            show_irq_now();
        }
#if CIA_BUS_TRACE == 1
        {
            uint32_t *const q = tr_p;
            tr_q = q;
            q[0] = t_start;
            q[1] = DWT_CYCCNT;
            q[2] = (((s & ~CIA_S_ACCESS) | (a & CIA_S_ACCESS)) & 0x07FFFFFFu) | ((uint32_t)fell << 27) | ((uint32_t)(levels_chg != 0) << 28) |
                   ((uint32_t)behind << 29) | tr_flags;
            q[3] = t_clock;
            q[4] = t_pins;
            q[5] = t_tod;
            q[7] = t_clock0;
            q[8] = t_a;
            q[9] = tr_how;
            if (q != cia_bus_trace[CIA_BUS_TRACE_N - 1]) {
                tr_p = q + CIA_BUS_TRACE_W;
            }
        }
#elif CIA_BUS_TRACE == 2
        {
            // The light trace: counters only, a few clocks per pass.
            const uint32_t ready = DWT_CYCCNT - t_start;
            volatile cia_bus_count_t *const n = &cia_bus_count;
            n->passes++;
            for (uint32_t h = tr_how; h; h &= h - 1u) {
                n->how[__builtin_ctz(h)]++;
            }
            if (tr_how & CIA_TR_WAITED) {
                // From the rise: the passes that waited for it.
                n->ready_hist[ready >= 16u * (CIA_BUS_COUNT_BINS - 1u) ? CIA_BUS_COUNT_BINS - 1u : ready / 16u]++;
                if (ready < n->ready_min) {
                    n->ready_min = ready;
                }
                if (ready > n->ready_max) {
                    n->ready_max = ready;
                }
            }
        }
#endif

        // Off the critical path: PB6 and PB7 as timer outputs, ~PC, CNT and
        // SP, CIA 2's VIC-II bank (board->port_a), the counters.
        if (levels_chg) {
            set_outputs();
        }
        if (chg & (CHG_PC | CHG_PC_OFF | CIA_CORE_SERIAL | CIA_CORE_PORT_A)) {
            if (chg & CIA_CORE_SERIAL) {
                show_serial_now();
            }
            if (chg & CHG_PC) {
                sio_hw->gpio_oe_set = board.pc_mask;
                chg = (chg & ~CHG_PC) | CHG_PC_OFF;
            } else if (chg & CHG_PC_OFF) {
                sio_hw->gpio_oe_clr = board.pc_mask;
                chg &= ~CHG_PC_OFF;
            }
            // The bank table, if the next pass had no time to spare for it
            // in its wait for the fall (above): here, one cycle after the
            // write.
            if (chg & CIA_CORE_PORT_A) {
                if (chg & CHG_PORT_A_LATE) {
                    chg &= ~(CIA_CORE_PORT_A | CHG_PORT_A_LATE);
                    if (board.port_a) {
                        port_a(cia, &board);
                    }
                } else {
                    chg |= CHG_PORT_A_LATE;
                }
            }
        }
#if CIA_BUS_TRACE == 1
        tr_q[6] = DWT_CYCCNT;
#endif
        L.passes++;
        L.lagging += behind;
        L.early += tail;
        if (__builtin_expect(L.request, 0)) {
            watch = take_request(cia, &board, k.counters, k.ctrl);
            prev |= EDGE_OTHER;  // a TOD edge
            if ((pio->fdebug & STALL_CYCLE) || (RISE_PIO->fdebug & STALL_RISE)) {
                // Samples were lost.
                pio->fdebug = STALL_CYCLE;
                RISE_PIO->fdebug = STALL_RISE;
                cia_bus_stats.overruns++;
                resync();
                continue;
            }
        }
        if (behind) {
            s = next;
            a = next_a;
            have_a = next_have_a;
#if CIA_BUS_TRACE
            tr_how = 0;
#endif
            goto cycle;
        }
    }
}

#endif
