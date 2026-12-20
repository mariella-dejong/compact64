// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus interface of the CIA controllers, see cia_bus.h.

#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)

#include "cia_bus.h"

#include <string.h>

#include "cia_bus.pio.h"
#include "cia_core.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/busctrl.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/syscfg.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "pico.h"

#pragma GCC optimize("O3")

#define SM_READ 0u
#define SM_CYCLE 1u
#define SM_RISE 2u
#define EMPTY_CYCLE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_CYCLE))
#define EMPTY_RISE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_RISE))

// Cortex-M33 cycle counter (DWT), per core.
#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

volatile cia_bus_stats_t cia_bus_stats;
#if CIA_BUS_TRACE
// Every pass of the last batch (from its reset on): start, ready, the
// sample with, in bits 27 to 31, what the pass did (tuning only), the end of
// the clock, the end of the pins, of TOD and of the pass.
uint32_t cia_bus_trace[CIA_BUS_TRACE_N][7];
static uint32_t *tr_p = cia_bus_trace[0];
#endif
static volatile uint32_t cia_bus_tod_edges;
volatile bool cia_bus_tod_pin;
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
}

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

    pio_claim_sm_mask(pio0, (1u << SM_READ) | (1u << SM_CYCLE) | (1u << SM_RISE));

    uint off = pio_add_program(pio0, &cia_read_program);
    pio_sm_config c = cia_read_program_get_default_config(off);
    sm_config_set_in_pins(&c, CIA_GPIO_A0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS - CIA_GPIO_A0 + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_pins(&c, CIA_GPIO_D0, 8);
    sm_config_set_out_shift(&c, true, false, 32);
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

    off = pio_add_program(pio0, &cia_rise_program);
    c = cia_rise_program_get_default_config(off);
    sm_config_set_in_pins(&c, 0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_fifo_join(&c, PIO_FIFO_JOIN_RX);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(pio0, SM_RISE, off, &c);

    pio_set_sm_mask_enabled(pio0, (1u << SM_READ) | (1u << SM_CYCLE) | (1u << SM_RISE), true);

    // The bus loop gets the bus fabric first.
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
}

#define STALL ((1u << (PIO_FDEBUG_RXSTALL_LSB + SM_CYCLE)) | (1u << (PIO_FDEBUG_RXSTALL_LSB + SM_RISE)))

// In step with the samplers: right after a PHI2 fall, with both FIFOs
// empty, so that the next word is a rise and each rise has its fall.
static void __not_in_flash_func(resync)(void) {
    pio_hw_t *const pio = pio0;
    while (!(pio->fstat & EMPTY_CYCLE)) {
        (void)pio->rxf[SM_CYCLE];
    }
    while (pio->fstat & EMPTY_CYCLE) {
    }
    while (!(pio->fstat & EMPTY_RISE)) {
        (void)pio->rxf[SM_RISE];
    }
    while (!(pio->fstat & EMPTY_CYCLE)) {
        (void)pio->rxf[SM_CYCLE];
    }
}

// What the loop keeps besides the model's core. Core 0 only touches the
// counters (which only count up), request and image_wanted.
typedef struct {
    uint32_t passes, lagging;
    volatile bool request;  // from core 0: take_request()
    volatile bool image_wanted;
    bool in_reset, serial_drives;
    bool irq_pp, serial_pp, tod_pin;  // settings, read again at a request
    uint32_t irq_shown;               // CIA_CORE_IRQ while ~IRQ is low
    volatile uint32_t *irq_togl, *cnt_sp_togl;
    uint32_t tod_seen;     // TOD edges taken from cia_bus_tod_edges
    // The pins pins() was last called with, what it returned, and the port
    // output levels as last given to the board: the hooks are only called
    // when they change.
    uint32_t last_in, last_in_hi, pins, levels;
    uint32_t cnt_sp;  // k.sr_out when CNT and SP were last set
    cia_core_t k;     // the model's core
    cia_t cia_m;      // and the rest of it: a copy of cia_bus_run()'s
    // The board's hooks (refresh()), last, as the loop seldom needs them:
    // where they do not move what it needs all the time.
    volatile bool board_changed;  // from core 0: cia_bus_board_changed()
    uint32_t levels_in_pins;      // the port output levels that pins() depends on (board->refresh())
    uint32_t timer_late;          // PB6 and PB7 among those, which outputs() takes
    uint32_t (*pins_fn)(uint32_t, uint32_t, uint32_t);  // board->pins, or ->pins_levels with levels_in_pins
} loop_t;

static loop_t __scratch_x("cia") L;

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

// Bits of the bus sample whose edges a pass looks at. One that the samples
// never set stands for an edge that core 0 counted, or the end of a reset;
// another, in prev only, for a change of CNT by the CIA itself in the last
// cycle.
#define EDGES (CIA_S_RESET | CIA_S_CNT | CIA_S_FLAG)
#define EDGE_OTHER 0x80000000u
#define EDGE_OWN_CNT 0x40000000u

// What follows from refresh().
static void __not_in_flash_func(settle_board)(const cia_board_t *board) {
    L.timer_late = 0xC000u & L.levels_in_pins;
    L.pins_fn = L.levels_in_pins && board->pins_levels ? board->pins_levels : board->pins;
}

// The board's hooks give other results from now on: outputs() at once, and
// pins() before the next read. L.last_in is never ~0 otherwise, as in_mask
// leaves out the bus pins.
static void __attribute__((noinline)) __not_in_flash_func(refresh)(const cia_board_t *board) {
    if (board->refresh) {
        L.levels_in_pins = board->refresh();
    }
    settle_board(board);
    board->outputs(L.levels, 0xFFFFu);
    L.last_in = ~0u;  // pins() again before the next read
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
        image_copy[0] = cia_core_ports_word(cia, L.pins & (L.levels | board->pins_only));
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

void cia_bus_tod_edge(void) {
    cia_bus_tod_edges = cia_bus_tod_edges + 1;
    __dmb();
    L.request = true;
}

uint32_t cia_bus_tod_given(void) { return cia_bus_tod_edges; }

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
void cia_bus_poll(void) {
    static uint32_t passes, lagging;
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
    static bool irq_pp, tod_pin;
    if ((pio0->fdebug & STALL) || irq_pp != cia_bus_irq_push_pull || tod_pin != cia_bus_tod_pin) {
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
    L.last_in = sio_hw->gpio_in & board->in_mask;
    L.last_in_hi = sio_hw->gpio_hi_in & board->in_mask_hi;
    L.pins = L.pins_fn(L.last_in, L.last_in_hi, L.levels);
}

// One pass per cycle, the same for every cycle. It begins at the PHI2 rise
// (cia_rise), when the access is known, does all it can, waits for the fall
// (cia_cycle: the cycle's end, and a write's data), then shows the next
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

// A read of PRA or PRB must show a change on the port's pins made 300 ns
// (the 6526's port setup time, T_PS) or more before PHI2 rises, and a pass
// that looks before PHI2 falls, as the passes did, looks too early for that.
// So the loop looks at the pins while it waits for the rise, and when they
// have changed, puts the new image of PRA and PRB in the read driver's
// entry. The read driver takes the entry 62 clocks (207 ns) after the rise
// (cia_bus.pio), so a look that ends a little after the rise still counts;
// a 6526 may take 320 ns (T_CO) to put its data out. A pass that is behind
// looks for a read of PRA or PRB, after the rise. A pass that ends after
// the next rise but was not behind when it looked does not look at all: a
// read after it shows the pins of the last look, from about a cycle before.
static void __attribute__((noinline)) __not_in_flash_func(late_pins)(uint32_t in, uint32_t in_hi,
                                                                    uint32_t pins_only) {
    L.last_in = in;
    L.last_in_hi = in_hi;
    L.pins = L.pins_fn(in, in_hi, L.levels);
    pio0->rxf_putget[SM_READ][0] = cia_core_ports_word(&L.cia_m, L.pins & (L.levels | pins_only));
}

// In chg, with CIA_CORE_PORTS, CIA_CORE_TOD, CIA_CORE_LEVELS and
// CIA_CORE_SERIAL.
#define CHG_PC 0x20u      // ~PC goes low: port B was accessed
#define CHG_PC_OFF 0x40u  // and goes high again in the cycle after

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
    pio->rxf_putget[SM_READ][0] = cia_core_ports_word(cia, L.pins & (L.levels | board.pins_only));
    pio->rxf_putget[SM_READ][1] = k.counters;
    pio->rxf_putget[SM_READ][2] = cia_core_tod_word(cia);
    pio->rxf_putget[SM_READ][3] = k.ctrl;
    pio->irq = 1u << CIA_PIO_IRQ_MISSED;  // from before the loop
    pio->irq_force = 1u << CIA_PIO_IRQ_READY;
    resync();
    pio->fdebug = STALL;

    uint32_t chg = 0;  // what is still to be shown or set
    for (;;) {
        // The rise between every two loads, so that the looks hardly delay it.
        while (pio->fstat & EMPTY_RISE) {
            const uint32_t in = sio_hw->gpio_in & board.in_mask;
            if (!(pio->fstat & EMPTY_RISE)) {
                break;
            }
            const uint32_t in_hi = sio_hw->gpio_hi_in & board.in_mask_hi;
            if (!(pio->fstat & EMPTY_RISE)) {
                break;
            }
            if (__builtin_expect(in != L.last_in || in_hi != L.last_in_hi, 0)) {
                late_pins(in, in_hi, board.pins_only);
            }
        }
        uint32_t s = pio->rxf[SM_RISE];
    cycle:;
#if CIA_BUS_TRACE
        const uint32_t t_start = DWT_CYCCNT;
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

#if CIA_BUS_TRACE
#define TR_FLAG(x) (tr_flags |= (x))
#else
#define TR_FLAG(x) ((void)0)
#endif
#define show_serial_now()                                                   \
    do {                                                                    \
        prev |= EDGE_OWN_CNT;                                               \
        TR_FLAG(1u << 30);                                                  \
        if (__builtin_expect(chg & CIA_CORE_SERIAL_DIR, 0)) {               \
            show_serial(k.sr_out, cia_core_serial_drives(&k));              \
        } else {                                                            \
            *L.cnt_sp_togl = (k.sr_out ^ L.cnt_sp) & SERIAL_PINS;           \
            L.cnt_sp = k.sr_out;                                            \
        }                                                                   \
        chg &= ~(CIA_CORE_SERIAL | CIA_CORE_SERIAL_DIR);                    \
    } while (0)

#if CIA_BUS_TRACE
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
        bool fell = false;        // PHI2 has fallen: the cycle sampler's word is taken
        uint32_t next = 0;

        // The inputs.
        if (prev & EDGE_OWN_CNT) {
            // The CIA's own CNT, which it may also count: as it was set in
            // the last cycle, even if that was too late for this sample, or
            // if the line rises slowly.
            s = (s & ~(uint32_t)CIA_S_CNT) | (L.cnt_sp & CIA_S_CNT);
        }
        const uint32_t edges = (s ^ prev) & watch;
        prev = s;
        if (__builtin_expect(edges != 0, 0)) {
            if (!(s & CIA_S_RESET)) {
                reset(cia, &k, &board);
                while (pio->fstat & EMPTY_CYCLE) {
                }
                (void)pio->rxf[SM_CYCLE];
                chg = CIA_CORE_PORTS | CIA_CORE_TOD;
                // The model's inputs are high after a reset; ~RESET stays
                // high in prev, so that each cycle of it comes here, and
                // the first one after it too.
                prev = EDGES | EDGE_OTHER | (s & CIA_S_TOD_BENCH);
                goto show;
            }
#if CIA_BUS_TRACE
            if (L.in_reset) {
                // Here and not in reset(): the exerciser ends a batch with
                // a reset, which would overwrite the batch's passes.
                tr_p = cia_bus_trace[0];
            }
#endif
            L.in_reset = false;
        }

        // The access. Nearly always the model's clock goes before a write,
        // so that little is left to do when its data comes, at the fall.
        bool write = false;
        const unsigned reg = cia_s_reg(s);
        cia_core_before_t before;
        if (!(s & CIA_S_CS)) {
            if (reg == CIA_PRB) {
                chg |= CHG_PC;
            }
            if (s & CIA_S_RW) {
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
                    before = cia_core_before(&k);
                }
            }
        }

        uint32_t step = 0;
        if (edges & (CIA_S_CNT | CIA_S_FLAG)) {
            if (edges & CIA_S_CNT) {
                step = cia_core_cnt(&k, cia, s & CIA_S_CNT, s & CIA_S_SP);
            }
            if (edges & ~s & CIA_S_FLAG) {
                cia_core_flag(&k);
            }
        }

        chg |= cia_core_clock(&k, cia, step);
#if CIA_BUS_TRACE
        t_clock = DWT_CYCCNT;
        tr_flags |= (k.pipes & CIA_CORE_BOTH(CIA_P_RELOAD)) ? 1u << 31 : 0;
#endif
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
            chg |= cia_core_write_late(&k, cia, &before, reg, d, s & CIA_S_CNT, edges & s & CIA_S_CNT, s & CIA_S_SP);
        }
        if (chg & (CIA_CORE_LEVELS | CIA_CORE_SERIAL)) {
            if (chg & CIA_CORE_LEVELS) {
                const uint32_t levels = cia_core_levels(&k);
                levels_chg = levels ^ L.levels;
                L.levels = levels;
                chg = (chg & ~CIA_CORE_LEVELS) | CIA_CORE_PORTS;
                if (levels_chg & L.levels_in_pins) {
                    L.last_in = ~0u;  // pins() again before the next read
                }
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
#if CIA_BUS_TRACE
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

        behind = !(pio->fstat & EMPTY_RISE);
        if (behind) {
            next = pio->rxf[SM_RISE];
        }
        if (!behind || (next & (CIA_S_CS | CIA_S_RW)) == CIA_S_RW) {
            // What PRA and PRB read, behind and for a read of them: the next
            // cycle has begun. Else the wait for the rise looks (late_pins()).
            if (behind && cia_s_reg(next) <= CIA_PRB) {
                const uint32_t in = sio_hw->gpio_in & board.in_mask;
                const uint32_t in_hi = sio_hw->gpio_hi_in & board.in_mask_hi;
                if (in != L.last_in || in_hi != L.last_in_hi) {
                    L.last_in = in;
                    L.last_in_hi = in_hi;
                    L.pins = L.pins_fn(in, in_hi, L.levels);
                    chg |= CIA_CORE_PORTS;
                }
            }
#if CIA_BUS_TRACE
            t_tod = DWT_CYCCNT;
#endif
            if (!fell) {
                // Behind, PHI2 has fallen: the next rise is in.
                while (!behind && (pio->fstat & EMPTY_CYCLE)) {
                }
                (void)pio->rxf[SM_CYCLE];
                show_irq_now();
            }
        show:
            pio->rxf_putget[SM_READ][1] = k.counters;
            pio->rxf_putget[SM_READ][3] = k.ctrl;
            if (chg & (CIA_CORE_PORTS | CIA_CORE_TOD)) {
                chg &= ~(CIA_CORE_PORTS | CIA_CORE_TOD);
                pio->rxf_putget[SM_READ][0] = cia_core_ports_word(cia, L.pins & (L.levels | board.pins_only));
                pio->rxf_putget[SM_READ][2] = cia_core_tod_word(cia);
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
#if CIA_BUS_TRACE
        {
            uint32_t *const q = tr_p;
            tr_q = q;
            q[0] = t_start;
            q[1] = DWT_CYCCNT;
            q[2] = (s & 0x07FFFFFFu) | ((uint32_t)fell << 27) | ((uint32_t)(levels_chg != 0) << 28) |
                   ((uint32_t)behind << 29) | tr_flags;
            q[3] = t_clock;
            q[4] = t_pins;
            q[5] = t_tod;
            if (q != cia_bus_trace[CIA_BUS_TRACE_N - 1]) {
                tr_p = q + 7;
            }
        }
#endif

        // Off the critical path: PB6 and PB7 as timer outputs, ~PC, CNT and
        // SP, the counters.
        if (levels_chg) {
            set_outputs();
        }
        if (chg & (CHG_PC | CHG_PC_OFF | CIA_CORE_SERIAL)) {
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
        }
#if CIA_BUS_TRACE
        tr_q[6] = DWT_CYCCNT;
#endif
        L.passes++;
        L.lagging += behind;
        if (__builtin_expect(L.request, 0)) {
            watch = take_request(cia, &board, k.counters, k.ctrl);
            prev |= EDGE_OTHER;  // a TOD edge
            if (pio->fdebug & STALL) {
                // Samples were lost.
                pio->fdebug = STALL;
                cia_bus_stats.overruns++;
                resync();
                continue;
            }
        }
        if (behind) {
            s = next;
            goto cycle;
        }
    }
}

#endif
