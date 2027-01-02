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
#define EMPTY_CYCLE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_CYCLE))
// Both words of another cycle are in the cycle sampler's FIFO (it holds two
// or more), after a pass has taken its own: that cycle is over, too.
_Static_assert(SM_CYCLE == 1u, "the FIFO level's bits");
#define LEVEL_CYCLE (0xFu << PIO_FLEVEL_RX1_LSB)
#define LEVEL_OVER (0xEu << PIO_FLEVEL_RX1_LSB)
#define NEXT_OVER(pio) ((pio)->flevel & LEVEL_OVER)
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

// Cortex-M33 cycle counter (DWT), per core.
#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

volatile cia_bus_stats_t cia_bus_stats;
#if CIA_BUS_TRACE
#if CIA_BUS_TRACE == 1
uint32_t cia_bus_trace[CIA_BUS_TRACE_N][CIA_BUS_TRACE_WORDS];
static uint32_t *tr_p = cia_bus_trace[0];
#else
volatile cia_bus_count_t cia_bus_count;

// A pass in the counts. When it began late, its sample is one period after the
// last one's; the period is the shortest time between two that waited.
static inline void count_pass(uint32_t start, uint32_t ready, bool waited) {
    static uint32_t __scratch_x("cia_count") due, period, last;
    volatile cia_bus_count_t *const n = &cia_bus_count;
    if (waited) {
        if (last && start - last < period + 8u) {
            period = start - last;
        } else if (!period || start - last > 100000u) {
            period = 2000u;  // the start, or another speed perhaps
        }
        last = due = start;
    } else {
        last = 0;
        due += period;
    }
    const uint32_t t = ready - due;
    n->passes++;
    n->waited += waited;
    n->ready[t / 16u < CIA_BUS_COUNT_BINS ? t / 16u : CIA_BUS_COUNT_BINS - 1u]++;
    if (t > n->ready_max) {
        n->ready_max = t;
    }
}
#endif
#endif
static volatile uint32_t cia_bus_tod_edges;
volatile bool cia_bus_tod_pin;
volatile uint32_t __scratch_y("cia_watch_data") cia_bus_poll_run_us = 1000000;
#if CIA_WATCH_HOOK
uint32_t (*volatile __scratch_y("cia_watch_data") cia_bus_watch_hook)(void);
volatile uint32_t __scratch_y("cia_watch_data") cia_bus_hook_us = 1000;
bool (*volatile __scratch_y("cia_watch_data") cia_bus_watch_fast)(void);
volatile uint32_t __scratch_y("cia_watch_data") cia_bus_fast_low_hi;
#endif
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
    // CIA 2's bank program on PIO1 samples the same inputs (and D0, D1).
    pio1->input_sync_bypass = on ? BUS_INPUTS | 0xFFu : 0u;
}

_Static_assert(CIA_BUS_SAMPLE_CLOCKS >= 2 && CIA_BUS_SAMPLE_CLOCKS <= 64, "CIA_BUS_SAMPLE_CLOCKS: 2 to 64");

// The delay field of a PIO instruction (bits 8 to 12; no side-set here).
static uint16_t with_delay(uint16_t ins, uint32_t d) {
    return (uint16_t)((ins & ~0x1F00u) | (d << 8));
}

void cia_bus_set_sample(uint16_t *ins, unsigned pre, unsigned pre2) {
    // The wait and the instruction after it take a clock each.
    const uint32_t d = CIA_BUS_SAMPLE_CLOCKS - 2u;
    const uint32_t a = d > 31u ? 31u : d;
    ins[pre] = with_delay(ins[pre], a);
    ins[pre2] = with_delay(ins[pre2], d - a);
}

// The programs with the sample delays, in RAM, before they are loaded.
static uint16_t read_ins[sizeof(cia_read_program_instructions) / sizeof(uint16_t)];
static uint16_t cycle_ins[sizeof(cia_cycle_program_instructions) / sizeof(uint16_t)];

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

    memcpy(cycle_ins, cia_cycle_program_instructions, sizeof(cycle_ins));
    cia_bus_set_sample(cycle_ins, cia_cycle_offset_pre, cia_cycle_offset_pre2);
    prog = cia_cycle_program;
    prog.instructions = cycle_ins;
    off = pio_add_program(pio0, &prog);
    c = cia_cycle_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_jmp_pin(&c, CIA_GPIO_PHI2);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(pio0, SM_CYCLE, off, &c);

    // The board builds' gate (#276): nothing drives before core 0 opens it.
    if (cia_bus_hold_lo | cia_bus_hold_hi) {
        cia_bus_hold(true);
    }
    pio_set_sm_mask_enabled(pio0, (1u << SM_READ) | (1u << SM_CYCLE), true);

    // The bus loop gets the bus fabric first.
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
}

#define STALL_CYCLE (1u << (PIO_FDEBUG_RXSTALL_LSB + SM_CYCLE))

// In step with the sampler: in the low half of PHI2, with its FIFO empty, so
// that the next two words are those of the next cycle. The sampler may still
// push some just after the fall, if it started with PHI2 high less than
// CIA_BUS_SAMPLE_CLOCKS before it (at the start): so the FIFO is emptied that
// long after the fall (the state machine runs at the system clock).
static void __not_in_flash_func(resync)(void) {
    pio_hw_t *const pio = pio0;
    while (!(sio_hw->gpio_in & (1u << CIA_GPIO_PHI2))) {
    }
    while (sio_hw->gpio_in & (1u << CIA_GPIO_PHI2)) {
    }
    busy_wait_at_least_cycles(CIA_BUS_SAMPLE_CLOCKS + 8u);
    while (!(pio->fstat & EMPTY_CYCLE)) {
        (void)pio->rxf[SM_CYCLE];
    }
}

// What the loop keeps besides the model's core. Core 0 only touches the
// counters (which only count up), request and image_wanted.
typedef struct {
    uint32_t passes, lagging;
    // From core 0: work for core 1 between two passes, which take one of the
    // two at a time. A pass looks at both at once (any).
    union {
        volatile uint16_t any;
        struct {
            volatile bool request;        // take_request()
            volatile bool board_changed;  // cia_bus_board_changed(): take_board()
        };
    };
    volatile bool image_wanted;
    bool in_reset, serial_drives;
    bool irq_pp, serial_pp, tod_pin;  // settings, read again at a request
    uint32_t irq_shown;               // CIA_CORE_IRQ while ~IRQ is low
    volatile uint32_t *irq_togl, *cnt_sp_togl;
    volatile uint32_t *timer_togl;  // the board's, as timer_shift
    uint32_t timer_shift;
    uint32_t tod_seen;     // TOD edges taken from cia_bus_tod_edges
    // The port output levels as last given to the board: outputs() is only
    // called when they change.
    uint32_t levels;
    uint32_t cnt_sp;  // k.sr_out when CNT and SP were last set
    cia_core_t k;     // the model's core
    // The model as it was before pass before_pass, if that found the time
    // to copy it: for a write that does not wait for its data.
    uint32_t before_pass;
    cia_core_saved_t before;
    cia_t cia_m;      // and the rest of it: a copy of cia_bus_run()'s
    // The board's hooks (refresh()), last, as the loop seldom needs them:
    // where they do not move what it needs all the time.
    uint32_t levels_in_pins;      // the port output levels that pins() depends on (board->refresh())
    // board->lines() for each level of PB6 and PB7, with the other levels as
    // they are. known: which of the four are there; ask: work out the others.
    uint32_t lines[4][4];
    uint32_t lines_known;
    bool lines_ask;
    // The port bits that PB6 and PB7 pull low through what refresh() named
    // (keys), by their levels: 0 for those. And whether core 0 has to look
    // again after the next image.
    uint32_t joined[4];
    bool ring;
    uint32_t timer_quick;         // PB6 and PB7 (levels) unless among those: outputs() takes them then
    void (*outputs)(uint32_t, uint32_t);  // the board's
    uint32_t (*pins_fn)(uint32_t, uint32_t, uint32_t);   // board->pins, or 0 with levels_in_pins:
    uint32_t (*keyed_fn)(uint32_t, uint32_t, uint32_t);  // then board->pins_levels (look_keyed())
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
// from core 0's last look (P.pins). So both cores write the image. Each
// first posts its own part (P.state or P.pins), then reads the other's,
// writes the image, and looks once more whether the other's part is still
// the same. So the last image written is always from the latest of both.
// (No barriers: all of these are volatile accesses on the system bus of a
// Cortex-M33, which does them in program order.)
//
// While pins() depends on the levels (L.levels_in_pins: keys pressed), core 0
// has to look again after a write changed them: then core 1 rings, a word in
// the SIO FIFO to core 0. When the FIFO is full, core 0 has words still to
// take, and reads P.state after them. A ring at any other time would only
// keep core 0 from the pins.
//
// PB6 and PB7 can change every other cycle as timer outputs, and the next
// read cannot wait for core 0 (#291). So P.pins is as if both were high, and
// who writes the image takes away what they pull low through the keys
// (L.joined, image_mask()). Keys only add lows, so that gives the same.
typedef struct {
    volatile uint32_t state;  // from core 1: the levels in bits 0 to 15, DDRA and DDRB above
    volatile uint32_t pins;   // from core 0: what pins() returned last, for PB6 and PB7 high
} ports_t;
static ports_t __scratch_x("cia_ports") P;  // with L: core 1 uses it more often

static inline void ring_core0(void) {
    __dmb();  // P.state, L.pins_fn before the word
    if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS) {
        sio_hw->fifo_wr = 0;
    }
}

// What the port output levels leave of P.pins, bits 0 to 15.
CIA_INLINE uint32_t image_mask(uint32_t levels, uint32_t pins_only) {
    uint32_t mask = levels | pins_only;
    if (__builtin_expect(L.levels_in_pins != 0, 0)) {
        mask &= L.joined[(levels >> 14) & 3u];
    }
    return mask;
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

// After outputs() was called for other levels than PB6 and PB7.
CIA_INLINE void forget_lines(const cia_board_t *board) {
    L.lines_known = 0;
    L.lines_ask = (L.levels_in_pins & 0xC000u) && board->lines;
}

// One of the lines not known yet.
static void __attribute__((noinline)) __not_in_flash_func(work_out_lines)(const cia_board_t *board) {
    const uint32_t left = ~L.lines_known & 0xFu;
    const uint32_t i = (uint32_t)__builtin_ctz(left);
    board->lines((L.levels & 0x3FFFu) | (i << 14), L.lines[i]);
    L.lines_known |= 1u << i;
    L.lines_ask = left & (left - 1u);
}

// What follows from refresh().
static void __not_in_flash_func(settle_board)(const cia_board_t *board) {
    forget_lines(board);
    L.timer_quick = 0xC000u & ~L.levels_in_pins;
    const bool keyed = L.levels_in_pins != 0;
    L.keyed_fn = keyed ? board->pins_levels : 0;
    __dmb();
    L.pins_fn = keyed ? 0 : board->pins;
}

// The board's hooks give other results from now on: the output pins at once,
// and pins() on core 0 (cia_bus_watch_ports()). Each key pressed or released
// comes here, between any two passes, so it must be short: about 200 clocks
// made the next pass too late now and then (#290).
static void __attribute__((noinline)) __not_in_flash_func(take_board)(const cia_board_t *board) {
    __dmb();  // what changed, after L.board_changed
    L.levels_in_pins = board->refresh(L.levels, L.joined);
    settle_board(board);
    __dmb();  // all of it before core 0 goes on
    L.board_changed = false;
    if (sio_hw->fifo_st & SIO_FIFO_ST_RDY_BITS) {
        sio_hw->fifo_wr = 0;  // pins() again
    }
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
        image_copy[0] = cia_core_ports_word(cia, P.pins & image_mask(L.levels, board->pins_only));
        image_copy[1] = counters;
        image_copy[2] = cia_core_tod_word(cia);
        image_copy[3] = ctrl;
        __dmb();
        L.image_wanted = false;
    }
    if (L.tod_pin) {
        L.tod_seen = cia_bus_tod_edges;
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
}

bool cia_bus_board_pending(void) {
    const bool pending = L.board_changed;
    __dmb();
    return pending;
}

uint32_t cia_bus_levels(void) { return ((volatile loop_t *)&L)->levels; }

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
    static uint32_t __scratch_y("cia_poll_data") passes, lagging;
    const uint32_t irqs = save_and_disable_interrupts();
    volatile cia_bus_stats_t *const st = &cia_bus_stats;
    volatile loop_t *const l = &L;
    uint32_t v = l->passes;
    st->cycles += v - passes;
    passes = v;
    v = l->lagging;
    st->lagging += v - lagging;
    lagging = v;
    // The read driver's flag for a read it gave up on is sticky: one or more
    // since the last look.
    if (pio0->irq & (1u << CIA_PIO_IRQ_MISSED)) {
        pio0->irq = 1u << CIA_PIO_IRQ_MISSED;
        st->missed++;
    }
    // So is the PIO's stall flag: one or more samples were lost.
    static bool __scratch_y("cia_poll_data") irq_pp, tod_pin;
    if ((pio0->fdebug & STALL_CYCLE) || irq_pp != cia_bus_irq_push_pull || tod_pin != cia_bus_tod_pin) {
        irq_pp = cia_bus_irq_push_pull;
        tod_pin = cia_bus_tod_pin;
        __dmb();
        L.request = true;
    }
    restore_interrupts(irqs);
}

uint32_t __attribute__((noinline, section(".scratch_y.cia_passes"))) cia_bus_passes(void) {
    return ((volatile loop_t *)&L)->passes;
}

uint32_t cia_bus_hold_lo, cia_bus_hold_hi;

void cia_bus_hold(bool on) {
    for (uint gpio = 0; gpio < 48; gpio++) {
        const uint32_t m = gpio < 32 ? cia_bus_hold_lo >> gpio : cia_bus_hold_hi >> (gpio - 32);
        if (m & 1u) {
            gpio_set_oeover(gpio, on ? GPIO_OVERRIDE_LOW : GPIO_OVERRIDE_NORMAL);
        }
    }
}

void cia_bus_clear_stats(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    cia_bus_poll();
    memset((void *)&cia_bus_stats, 0, sizeof(cia_bus_stats));
    restore_interrupts(irqs);
}

// ~RESET: the model, the port outputs, CNT, SP and ~PC as after a reset. The
// caller shows the image. Each pass with ~RESET low comes here, but only the
// first does all of it: it takes longer than a cycle. A few such passes in a
// row would overflow the cycle sampler's FIFO, which holds four cycles, and
// the missed cycles would be too many for the board builds' gate (cia_gate.h),
// which counts passes. Nothing changes the model until ~RESET is high again,
// so the others only set the port outputs again (CIA 2's bank lines follow a
// write even then).
static void __attribute__((noinline)) __not_in_flash_func(reset)(cia_t *cia, cia_core_t *k, const cia_board_t *board) {
    L.tod_seen = cia_bus_tod_edges;  // TOD stands still in a reset
    if (L.in_reset) {
        board->outputs(L.levels, 0xFFFFu);
        forget_lines(board);
        return;
    }
    cia_bus_stats.resets++;
    L.in_reset = true;
    cia_reset(cia);
    cia_core_init(k, cia);
    L.irq_shown = 0;
    show_irq();
    sio_hw->gpio_oe_clr = board->pc_mask;
    show_serial(CIA_CORE_CNT | CIA_CORE_SP, false);
    L.levels = cia_core_levels(k);  // all released
    L.ring = L.levels_in_pins != 0;
    board->outputs(L.levels, 0xFFFFu);
    forget_lines(board);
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

// One pass per cycle. It begins with the cycle's first word (cia_cycle): the
// access and the other inputs, 40 clocks after PHI2 rises. It steps the model
// as cia6526.c does, waits for the second word, which says that PHI2 has
// fallen, and only then shows what changed: ~IRQ, CNT, SP, the port lines,
// and the image of the next cycle with the ready flag (the read driver
// clears the flag at the fall). The read driver takes the image 71 clocks
// after the next rise, so a pass has until then a cycle and about 25 clocks:
// 301 at 110 % PAL and 300 MHz.
//
// A write needs its data before the model's clock (a write to a port register
// only after it). They count at the fall, in the second word, which leaves
// half a cycle less for the same work. So the pass takes them from the pins
// as soon as it runs, and does its work again if they were others at the
// fall (write_early()). It leaves out the image: no read comes in the next
// three cycles. Its pass may still end after the next one should have begun,
// but that one and those after it have time to spare, and take the words
// that wait for them in the FIFO at once.
//
// If the next cycle is over as well when the image is due, no read can want
// it, and the pass leaves it out, too.
//
// The model (k and cia) is in L, with the loop's other data, so that one
// register addresses all of it. As a local, k took registers that the rest
// of the loop then spilled.

// The same as in cia_bus_watch_ports() while pins() depends on the levels. Not
// there: even one more variable in its loop took a register from it, and each
// look at the pins was then too slow for the port setup time.
static void __attribute__((noinline)) __not_in_flash_func(look_keyed)(uint32_t in, uint32_t in_hi, uint32_t pins_only) {
    uint32_t (*const fn)(uint32_t, uint32_t, uint32_t) = L.keyed_fn;
    if (!fn) {
        return;
    }
    const uint32_t pins = fn(in, in_hi, (P.state & 0xFFFFu) | 0xC000u);
    uint32_t state;
    P.pins = pins;
    do {  // see ports_t
        state = P.state;
        pio0->rxf_putget[SM_READ][0] =
            image_word((pins & image_mask(state & 0xFFFFu, pins_only)) | (state & 0xFFFF0000u));
    } while (P.state != state);
}

bool (*volatile __scratch_y("cia_watch_data") cia_bus_watch_stay)(void);

// run_us is over while PHI2 runs: what the watcher does now. On its own, not
// inlined, as watch_hooks() below, and like that only in the high half of PHI2.
// In RAM, as look_keyed(): SCRATCH_Y is full, and this is rare.
enum { WATCH_LEAVE, WATCH_STAY, WATCH_LATER };
static uint32_t __attribute__((noinline)) __not_in_flash_func(watch_over)(void) {
    bool (*const stay)(void) = cia_bus_watch_stay;
    if (!stay) {
        return WATCH_LEAVE;
    }
    if (!(sio_hw->gpio_in & (1u << CIA_GPIO_PHI2))) {
        return WATCH_LATER;
    }
    return stay() ? WATCH_STAY : WATCH_LEAVE;
}

#if CIA_WATCH_HOOK
static bool __scratch_y("cia_watch_data") fast_busy;

// The hooks' turn in the watcher (cia_bus.h). On their own, not inlined:
// their variables would cost the watcher's loop registers, and so time in
// every look at the port pins.
static void __attribute__((noinline, section(".scratch_y.cia_hooks"))) watch_hooks(uint32_t now, bool idle) {
    static uint32_t __scratch_y("cia_watch_data") t_hook;
    // While PHI2 runs, only in its high half: every change made up to 300 ns
    // before this rise is in the image already, and one made from now on
    // counts for the next cycle's read, so a hook has the rest of the cycle
    // before it is late.
    if (!idle && !(sio_hw->gpio_in & (1u << CIA_GPIO_PHI2))) {
        return;
    }
    if (cia_bus_watch_hook && now - t_hook >= cia_bus_hook_us) {
        t_hook = cia_bus_hook_from(now, cia_bus_watch_hook(), cia_bus_hook_us);
    } else if (cia_bus_watch_fast && (fast_busy || (~sio_hw->gpio_hi_in & cia_bus_fast_low_hi))) {
        fast_busy = cia_bus_watch_fast();
    }
}
#endif

// In SCRATCH_Y, with its data: core 0 then fetches nothing from flash, whose
// misses took it away for up to 3.6 us, nor from the SRAM that core 1 uses.
// So are the functions it calls, cia_bus_poll() and cia_bus_tod_edge().
void __attribute__((noinline, section(".scratch_y.cia_watch"))) cia_bus_watch_ports(const cia_board_t *board,
                                                                                    uint32_t us, uint32_t run_us) {
    static uint32_t __scratch_y("cia_watch_data") last_in, last_in_hi, t_poll, t_beat;
    static uint32_t (*__scratch_y("cia_watch_data") pins_fn)(uint32_t, uint32_t, uint32_t);
    const uint32_t in_mask = board->in_mask, in_mask_hi = board->in_mask_hi, pins_only = board->pins_only;
    uint32_t t0 = time_us_32();
    // Interrupts wait while PHI2 runs: they would take core 0 away for
    // microseconds, and a read in that time would see old pins. They run
    // when the bus stands still (between the bench's batches). What core 0
    // has to do while PHI2 runs, it does every 16 looks, in four steps with
    // looks between them, as all of it at once takes about 85 clocks: the
    // time and whether the bus runs; a TOD edge; one of cia_bus_poll() (every
    // cia_bus_poll_run_us), the heartbeat and the hooks (CIA_WATCH_HOOK,
    // watch_hooks()); and whether to return (watch_over()).
#if CIA_BUS_AWAY
    static uint32_t __scratch_y("cia_watch_data") c_left;
    static bool __scratch_y("cia_watch_data") left_running;
    DEMCR |= 1u << 24;  // TRCENA: core 0's cycle counter
    DWT_CTRL |= 1u;     // CYCCNTENA
    if (left_running && DWT_CYCCNT - c_left > cia_bus_stats.away) {
        cia_bus_stats.away = DWT_CYCCNT - c_left;
    }
#endif
#if CIA_WATCH_HOOK
    fast_busy = true;  // a STOP may have come since the last call: SCL is high after it
#endif
    const uint32_t irqs = save_and_disable_interrupts();
    uint32_t passes_seen = ~0u, t_moved = t0, now = t0;
    bool idle = false;
    bool fresh = true;  // look again: the levels or pins_fn may be new
    for (uint32_t n = 0;; n++) {
        if (fresh || (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS)) {
            while (sio_hw->fifo_st & SIO_FIFO_ST_VLD_BITS) {
                (void)sio_hw->fifo_rd;
            }
            __dmb();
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
                uint32_t state, state_was;
                const uint32_t pins = pins_fn(in, in_hi, P.state & 0xFFFFu);
                P.pins = pins;
                do {  // see ports_t
                    state = P.state;
                    pio0->rxf_putget[SM_READ][0] =
                        image_word((pins & ((state & 0xFFFFu) | pins_only)) | (state & 0xFFFF0000u));
                    state_was = state;
                } while (P.state != state_was);
            } else {
                look_keyed(in, in_hi, pins_only);
            }
        }
        if (n & 3u) {
            continue;
        }
#if CIA_BUS_AWAY
        const uint32_t c0 = DWT_CYCCNT;
#endif
        const uint32_t step = n & 12u;
        if (step == 0) {
            now = time_us_32();
            // The bus stands still when core 1 has made no pass for
            // CIA_BUS_IDLE_US. Sixteen looks take less than a cycle at low
            // speeds, so no new pass in them does not mean that.
            const uint32_t passes = ((volatile loop_t *)&L)->passes;
            if (passes != passes_seen) {
                passes_seen = passes;
                t_moved = now;
            }
            idle = now - t_moved >= CIA_BUS_IDLE_US;
        } else if (step == 4u) {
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
            }
        } else if (step == 8u) {
            if (now - t_poll >= (idle ? CIA_BUS_POLL_US : cia_bus_poll_run_us)) {
                t_poll = now;
                cia_bus_poll();
            } else if (now - t_beat >= 500000u) {
                t_beat = now;
                sio_hw->gpio_hi_togl = board->heartbeat_hi;
#if CIA_WATCH_HOOK
            } else {
                watch_hooks(now, idle);
#endif
            }
        } else if (idle ? (nvic_hw->ispr[0] & nvic_hw->iser[0]) || (nvic_hw->ispr[1] & nvic_hw->iser[1]) ||
                              now - t0 >= us
                        : run_us && now - t0 >= run_us) {
            const uint32_t over = idle ? WATCH_LEAVE : watch_over();
            if (over == WATCH_LEAVE) {
#if CIA_BUS_AWAY
                left_running = !idle;
                c_left = DWT_CYCCNT;
#endif
                restore_interrupts(irqs);
                return;
            }
            if (over == WATCH_STAY) {
                t0 = now;
            }
        }
#if CIA_BUS_AWAY
        if (!idle && DWT_CYCCNT - c0 > cia_bus_stats.away) {
            cia_bus_stats.away = DWT_CYCCNT - c0;
        }
#endif
    }
}

// The second word of the cycle: PHI2 has fallen. ~IRQ changes then.
#define wait_fall(d)                            \
    do {                                        \
        while (pio->fstat & EMPTY_CYCLE) {      \
        }                                       \
        d = pio->rxf[SM_CYCLE];                 \
        if ((irq) != L.irq_shown) {               \
            L.irq_shown = irq;                  \
            *L.irq_togl = 1u << CIA_GPIO_IRQ;   \
        }                                       \
    } while (0)

// The edges of CNT and ~FLAG, and the model's clock. Returns CIA_CORE_*.
CIA_INLINE uint32_t clock_model(uint32_t s, uint32_t edges) {
    uint32_t step = 0;
    if (edges & (CIA_S_CNT | CIA_S_FLAG)) {
        if (edges & CIA_S_CNT) {
            step = cia_core_cnt(&L.k, &L.cia_m, s & CIA_S_CNT, s & CIA_S_SP);
        }
        if (edges & ~s & CIA_S_FLAG) {
            cia_core_flag(&L.k);
        }
    }
    return cia_core_clock(&L.k, &L.cia_m, step);
}

// Only PB6 or PB7 changed, and they have keys: sets the pins if the lines for
// these levels are there.
CIA_INLINE bool lines_timer(uint32_t levels) {
    const uint32_t i = (levels >> 14) & 3u;
    if (!((L.lines_known >> i) & 1u)) {
        return false;
    }
    const uint32_t *const oe = L.lines[i];
    sio_hw->gpio_oe_clr = oe[0];
    sio_hw->gpio_oe_set = oe[1];
    sio_hw->gpio_hi_oe_clr = oe[2];
    sio_hw->gpio_hi_oe_set = oe[3];
    return true;
}

// The write and the clock again, with the data d as they were at the fall,
// from the copy that the last pass left.
static uint32_t __attribute__((noinline)) __not_in_flash_func(write_again)(uint32_t s, uint32_t edges, uint32_t d) {
    cia_core_restore(&L.before, &L.k, &L.cia_m);
    const uint32_t chg = cia_core_write(&L.k, &L.cia_m, cia_s_reg(s), d & CIA_S_D, s & CIA_S_CNT);
    return chg | clock_model(s, edges);
}

// A pass's work on the model in a cycle with a write to reg (not to a port
// register), up to the fall of PHI2. Returns what changed (CIA_CORE_*).
CIA_INLINE uint32_t write_early(uint32_t s, uint32_t edges, unsigned reg) {
    // Not to wait for the fall: the data as they are now, about 85 clocks
    // after the rise. A 6510 has them out after 200 ns, 60 clocks. If they
    // are others at the fall, all is done again.
    uint32_t d = sio_hw->gpio_in;
    pio_hw_t *const pio = pio0;
    const uint32_t irq = L.k.ctrl & CIA_CORE_IRQ;
    bool release = false;
    bool early = L.before_pass == L.passes && (pio->fstat & EMPTY_CYCLE) && cia_core_can_redo(reg);
    if (!early) {
        wait_fall(d);
    }
    d &= CIA_S_D;
    uint32_t chg = cia_core_write(&L.k, &L.cia_m, reg, d, s & CIA_S_CNT);
    if (reg == CIA_CRA && __builtin_expect(chg & CIA_CORE_SERIAL_DIR, 0)) {
        // CNT and SP change direction right after the fall, before the clock:
        // with both timers at zero, this pass ends after the next sample. A
        // CNT released from low would be seen high a cycle late there, and a
        // timer that counts it would be late as well. The clock does not
        // change them in this cycle: no byte is being shifted now.
        if (early) {
            uint32_t d_fall;
            wait_fall(d_fall);
            if (__builtin_expect((d_fall & CIA_S_D) != d, 0)) {
                return write_again(s, edges, d_fall);
            }
            early = false;
        }
        release = L.serial_pp && !cia_core_serial_drives(&L.k);
        if (release) {
            // As show_serial(), but the time for which push-pull drives them
            // high is that of the clock: PB6 and PB7 cannot wait for it.
            sio_hw->gpio_set = SERIAL_PINS;
            L.cnt_sp = L.k.sr_out;
            L.serial_drives = false;
            L.cnt_sp_togl = &sio_hw->gpio_togl;
        } else {
            show_serial(L.k.sr_out, cia_core_serial_drives(&L.k));
        }
    }
    chg |= clock_model(s, edges);
    // The port lines right after the fall: the caller is some 50 clocks
    // later, which can be too late for PB6 and PB7.
    uint32_t levels = L.levels;
    if (chg & CIA_CORE_LEVELS) {
        levels = cia_core_levels(&L.k);
    }
    if (early) {
        uint32_t d_fall;
        wait_fall(d_fall);
        if (__builtin_expect((d_fall & CIA_S_D) != d, 0)) {
            return write_again(s, edges, d_fall);
        }
    }
    if (__builtin_expect(chg & CIA_CORE_SERIAL, 0)) {
        // CNT and SP first, for the same reason; the caller finds them set.
        *L.cnt_sp_togl = (L.k.sr_out ^ L.cnt_sp) & SERIAL_PINS;
        L.cnt_sp = L.k.sr_out;
    }
    const uint32_t changed = levels ^ L.levels;
    if (changed) {
        L.levels = levels;
        if (!(changed & ~L.timer_quick)) {
            *L.timer_togl = changed >> L.timer_shift;
        } else if (!lines_timer(levels)) {
            L.outputs(levels, changed);
        }
        chg |= CIA_CORE_PORTS;
    }
    if (__builtin_expect(release, 0)) {
        sio_hw->gpio_oe_clr = SERIAL_PINS;
        sio_hw->gpio_clr = SERIAL_PINS;
    }
    chg &= ~CIA_CORE_LEVELS;
    return chg;
}

// Not in cia_bus_run(): its registers are better spent on the other passes.
// The control registers apart, as their writes take the longest, and PB6 and
// PB7 have to follow in time.
static uint32_t __attribute__((noinline)) __not_in_flash_func(write_cra)(uint32_t s, uint32_t edges) {
    return write_early(s, edges, CIA_CRA);
}
static uint32_t __attribute__((noinline)) __not_in_flash_func(write_crb)(uint32_t s, uint32_t edges) {
    return write_early(s, edges, CIA_CRB);
}
// The port registers: the clock does not need their data.
static uint32_t __attribute__((noinline)) __not_in_flash_func(write_port)(uint32_t s, uint32_t edges) {
    pio_hw_t *const pio = pio0;
    const uint32_t irq = L.k.ctrl & CIA_CORE_IRQ;
    const uint32_t chg = clock_model(s, edges);
    uint32_t d;
    wait_fall(d);
    return chg | cia_core_write_port(&L.k, &L.cia_m, cia_s_reg(s), d & CIA_S_D);
}
static uint32_t __attribute__((noinline)) __not_in_flash_func(write_other)(uint32_t s, uint32_t edges) {
    return write_early(s, edges, cia_s_reg(s));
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
    L.before_pass = ~0u;
    L.timer_togl = board.timer_togl;
    L.timer_shift = board.timer_shift;
    L.outputs = board.outputs;
#define cia (&L.cia_m)
#define k L.k
    if (board.refresh) {
        L.levels_in_pins = board.refresh(0xFFFFu, L.joined);
    }
    settle_board(&board);
    reset(cia, &k, &board);
    uint32_t watch = take_request(cia, &board, k.counters, k.ctrl);
    // As after a reset (below): the first pass with ~RESET high ends this one.
    uint32_t prev = EDGES | EDGE_OTHER;
    post_ports(cia, L.levels);
    pio->rxf_putget[SM_READ][1] = image_word(k.counters);
    pio->rxf_putget[SM_READ][2] = image_word(cia_core_tod_word(cia));
    pio->rxf_putget[SM_READ][3] = image_word(k.ctrl);
    pio->irq = 1u << CIA_PIO_IRQ_MISSED;  // from before the loop
    pio->irq_force = 1u << CIA_PIO_IRQ_READY;
    resync();
    pio->fdebug = STALL_CYCLE;

    uint32_t chg = CIA_CORE_PORT_A;  // what is still to be shown or set
    uint32_t level = 0;              // not 0: the next cycle's first word is there
    for (;;) {
#if CIA_BUS_TRACE
        const bool waited = !level && (pio->fstat & EMPTY_CYCLE);
#endif
        if (!level) {
            while (pio->fstat & EMPTY_CYCLE) {
            }
        }
        uint32_t s = pio->rxf[SM_CYCLE];
#if CIA_BUS_TRACE
        const uint32_t t_start = DWT_CYCCNT;
#endif
        // ~IRQ in the next cycle: ICR bit 7 as it was before this one.
        const uint32_t irq = k.ctrl & CIA_CORE_IRQ;

#define show_serial_now()                                                   \
    do {                                                                    \
        prev |= EDGE_OWN_CNT; /* it only shifts out while it drives CNT */  \
        *L.cnt_sp_togl = (k.sr_out ^ L.cnt_sp) & SERIAL_PINS;               \
        L.cnt_sp = k.sr_out;                                                \
        chg &= ~CIA_CORE_SERIAL;                                            \
    } while (0)

#define set_outputs()                                               \
    do {                                                            \
        if (!(levels_chg & ~L.timer_quick)) {                       \
            *L.timer_togl = levels_chg >> L.timer_shift;            \
        } else if (levels_chg & ~0xC000u) {                         \
            board.outputs(L.levels, levels_chg);                    \
            forget_lines(&board);                                   \
        } else if (!lines_timer(L.levels)) {                        \
            board.outputs(L.levels, levels_chg);                    \
        }                                                           \
    } while (0)

        uint32_t levels_chg = 0;  // port output levels that change
        bool write = false;

        // The inputs.
        const uint32_t edges = cia_pass_edges(&s, &prev, watch, L.cnt_sp);
        if (__builtin_expect(edges != 0, 0)) {
            if (!(s & CIA_S_RESET)) {
                reset(cia, &k, &board);
                while (pio->fstat & EMPTY_CYCLE) {
                }
                (void)pio->rxf[SM_CYCLE];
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

        // The access and the clock.
        const unsigned reg = cia_s_reg(s);
        if (!(s & CIA_S_CS)) {
            if (reg == CIA_PRB) {
                chg |= CHG_PC;
            }
            if (s & CIA_S_RW) {
                chg |= cia_core_read_effects(&k, cia, reg);
            } else {
                write = true;
            }
        }
        if (!write) {
            chg |= clock_model(s, edges);
        } else {
            chg |= reg == CIA_CRA     ? write_cra(s, edges)
                   : reg == CIA_CRB   ? write_crb(s, edges)
                   : reg <= CIA_DDRB ? write_port(s, edges)
                                      : write_other(s, edges);
            if (chg & CIA_CORE_SERIAL) {
                if (__builtin_expect(chg & CIA_CORE_SERIAL_DIR, 0)) {
                    if (L.serial_drives != cia_core_serial_drives(&k)) {
                        show_serial(k.sr_out, cia_core_serial_drives(&k));  // after write_again()
                    }
                    prev |= cia_pass_own_cnt(&k);
                    chg &= ~(CIA_CORE_SERIAL | CIA_CORE_SERIAL_DIR);
                } else {
                    show_serial_now();
                }
            }
        }
        if (chg & CIA_CORE_LEVELS) {
            const uint32_t levels = cia_core_levels(&k);
            levels_chg = levels ^ L.levels;
            L.levels = levels;
            chg = (chg & ~CIA_CORE_LEVELS) | CIA_CORE_PORTS;
            if (write && levels_chg) {
                L.ring = L.levels_in_pins != 0;
                set_outputs();  // PHI2 has fallen
                levels_chg = 0;
            }
        }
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

        if (!write) {
            uint32_t d;
            wait_fall(d);
            (void)d;
            if (chg & CIA_CORE_SERIAL) {
                show_serial_now();
            }
            // PB6 and PB7, before the image: they can be high for one cycle
            // only, and after a write to CRA or CRB this pass starts late.
            if (levels_chg) {
                set_outputs();
            }
        }
        // No image after a write, for the same reason: the next pass has it.
        if (!write && !NEXT_OVER(pio)) {
        show:
            pio->rxf_putget[SM_READ][1] = image_word(k.counters);
            pio->rxf_putget[SM_READ][3] = image_word(k.ctrl);
            if (chg & (CIA_CORE_PORTS | CIA_CORE_TOD)) {
                if (chg & CIA_CORE_PORTS) {
                    // The image with core 0's last look, before the ready
                    // flag, as core 0 may be too late for the next read
                    // (see ports_t).
                    P.state = cia_core_ports_word(cia, L.levels);
                    const uint32_t mask = image_mask(L.levels, board.pins_only);
                    uint32_t pins = P.pins, pins_was;
                    do {
                        pio->rxf_putget[SM_READ][0] = image_word(cia_core_ports_word(cia, pins & mask));
                        pins_was = pins;
                        pins = P.pins;
                    } while (__builtin_expect(pins != pins_was, 0));
                    if (__builtin_expect(L.ring, 0)) {
                        L.ring = false;
                        ring_core0();
                    }
                }
                if (chg & CIA_CORE_TOD) {
                    pio->rxf_putget[SM_READ][2] = image_word(cia_core_tod_word(cia));
                }
                chg &= ~(CIA_CORE_PORTS | CIA_CORE_TOD);
            }
            // The ready flag for the read in the next cycle. If PHI2 has
            // fallen again already, that read is over, and the flag would
            // stay for the one after, which would drive this image: so it
            // is taken back then (in time: the next read starts half a cycle
            // later). Set first, as most passes are in time.
            pio->irq_force = 1u << CIA_PIO_IRQ_READY;
            if (NEXT_OVER(pio)) {
                pio->irq = 1u << CIA_PIO_IRQ_READY;
            }
        }
#if CIA_BUS_TRACE
        const uint32_t t_ready = DWT_CYCCNT;
#endif

        // Off the critical path: ~PC, CIA 2's VIC-II bank (board->port_a), the
        // counters.
        if (chg & (CHG_PC | CHG_PC_OFF | CIA_CORE_PORT_A)) {
            if (chg & CHG_PC) {
                sio_hw->gpio_oe_set = board.pc_mask;
                chg = (chg & ~CHG_PC) | CHG_PC_OFF;
            } else if (chg & CHG_PC_OFF) {
                sio_hw->gpio_oe_clr = board.pc_mask;
                chg &= ~CHG_PC_OFF;
            }
            // The bank table one cycle after the write, whose own pass is
            // the longer one. The next write to PRA or DDRA comes 3 cycles
            // after this one at the earliest.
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
        tr_p[0] = t_start;
        tr_p[1] = t_ready;
        tr_p[2] = DWT_CYCCNT;
        tr_p[3] = (s & 0x07FFFFFFu) | ((uint32_t)waited << 31);
        if (tr_p != cia_bus_trace[CIA_BUS_TRACE_N - 1]) {
            tr_p += CIA_BUS_TRACE_WORDS;
        }
#elif CIA_BUS_TRACE == 2
        count_pass(t_start, t_ready, waited);
#endif
        L.passes++;
        // One look at the FIFO for all that follows, and for the start of the
        // next pass: a late one has no time for more.
        level = pio->flevel & LEVEL_CYCLE;
        if (level & LEVEL_OVER) {
            L.lagging++;
            // Samples lost? Then a cycle's first word may have been taken for
            // its second one, and that would go on for all cycles after it.
            // So not only when core 0 finds it (cia_bus_poll()).
            if (__builtin_expect(pio->fdebug & STALL_CYCLE, 0)) {
                L.request = true;
            }
        }
        if (__builtin_expect(L.any, 0)) {
            if (L.board_changed) {
                take_board(&board);
            } else {
                watch = take_request(cia, &board, k.counters, k.ctrl);
                prev |= EDGE_OTHER;  // a TOD edge
            }
            if (pio->fdebug & STALL_CYCLE) {
                // Samples were lost.
                pio->fdebug = STALL_CYCLE;
                cia_bus_stats.overruns++;
                resync();
                level = 0;
            }
        }
        // While PHI2 is low the next pass is at least 40 clocks away: time
        // for the copy that write_early() may need.
        if (!level && !(sio_hw->gpio_in & (1u << CIA_GPIO_PHI2))) {
            if (__builtin_expect(!cia->tod_next_ok, 0)) {
                cia_core_tod_prepare(cia);  // the copy again after the next pass
            } else {
                cia_core_save(&L.before, &k, cia);
                L.before_pass = L.passes;
                if (__builtin_expect(L.lines_ask, 0)) {
                    work_out_lines(&board);
                }
            }
        }
    }
}

#endif
