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
// Every pass of the last batch (from its reset on): start, ready, and the
// sample with, in bits 27 to 31, what the pass did (TR_*; tuning only).
uint32_t cia_bus_trace[CIA_BUS_TRACE_N][3];
static uint32_t *tr_p = cia_bus_trace[0];
#endif
static volatile uint32_t cia_bus_tod_edges;
volatile bool cia_bus_tod_pin;
volatile bool cia_bus_irq_push_pull;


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
    // released. ~IRQ: open drain, released.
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

// ~IRQ: open drain, low while the model's output is active; push-pull on
// the bench (cia_bus_irq_push_pull).
static inline __attribute__((always_inline)) void set_irq(bool active, bool push_pull) {
    if (push_pull) {
        sio_hw->gpio_oe_set = 1u << CIA_GPIO_IRQ;
        if (active) {
            sio_hw->gpio_clr = 1u << CIA_GPIO_IRQ;
        } else {
            sio_hw->gpio_set = 1u << CIA_GPIO_IRQ;
        }
    } else if (active) {
        sio_hw->gpio_oe_set = 1u << CIA_GPIO_IRQ;
    } else {
        sio_hw->gpio_oe_clr = 1u << CIA_GPIO_IRQ;
    }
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
    bool irq_shown, in_reset;
    bool irq_pp, tod_pin;  // settings, read again at a request
    uint32_t tod_seen;     // TOD edges taken from cia_bus_tod_edges
    // The pins pins() was last called with, what it returned, and the port
    // output levels as last given to the board: the hooks are only called
    // when they change.
    uint32_t last_in, last_in_hi, pins, levels;
} loop_t;

static loop_t __scratch_x("cia") L;

// Bits of the bus sample whose edges a pass looks at. One the samples never
// set stands for an edge that core 0 counted, or the end of a reset.
#define EDGES (CIA_S_RESET | CIA_S_CNT | CIA_S_FLAG)
#define EDGE_OTHER 0x80000000u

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
    set_irq(L.irq_shown, L.irq_pp);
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
    return EDGES | EDGE_OTHER | (L.tod_pin ? CIA_S_TOD_BENCH : 0);
}

void cia_bus_tod_edge(void) {
    cia_bus_tod_edges = cia_bus_tod_edges + 1;
    __dmb();
    L.request = true;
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

// ~RESET: the model, the port outputs and ~PC as after a reset. The caller
// shows the image.
static void __attribute__((noinline)) __not_in_flash_func(reset)(cia_t *cia, cia_core_t *k, const cia_board_t *board) {
    if (!L.in_reset) {
        cia_bus_stats.resets++;
        L.in_reset = true;
#if CIA_BUS_TRACE
        tr_p = cia_bus_trace[0];
#endif
    }
    cia_reset(cia);
    cia_core_init(k, cia);
    L.tod_seen = cia_bus_tod_edges;  // TOD stands still in a reset
    L.irq_shown = false;
    set_irq(false, L.irq_pp);
    sio_hw->gpio_oe_clr = board->pc_mask;
    L.levels = cia_core_levels(k);  // all released
    board->outputs(L.levels, 0xFFFFu);
    L.last_in = sio_hw->gpio_in & board->in_mask;
    L.last_in_hi = sio_hw->gpio_hi_in & board->in_mask_hi;
    L.pins = board->pins(L.last_in, L.last_in_hi);
}

// One pass per cycle, the same for every cycle. It begins at the PHI2 rise
// (cia_rise), when the access is known, does all it can, waits for the fall
// (cia_cycle: the cycle's end, and a write's data), then shows the next
// cycle's image and sets the ready flag: the read driver clears the flag at
// the fall. A write's pass does its work after the fall.
//
// Behind (the next cycle's rise is in already), a pass looks at that cycle
// first: only for a read of the chip does it show the image, and work out
// what PRA and PRB read. So the loop catches up fast. At 300 MHz a cycle has
// about 304 clocks at 100 % PAL; a pass takes about 150 to 170, and 300 to
// 400 if it takes a write, as that waits half a cycle for its data.
//
// The model's core is in registers (k): nothing may take its address, or
// the compiler keeps it in memory.

// In chg, with CIA_CORE_PORTS, CIA_CORE_TOD and CIA_CORE_LEVELS.
#define CHG_PC 0x20u      // ~PC goes low: port B was accessed
#define CHG_PC_OFF 0x40u  // and goes high again in the cycle after

void __not_in_flash_func(cia_bus_run)(cia_t *cia, const cia_board_t *board_flash) {
    (void)save_and_disable_interrupts();
#if CIA_BUS_TRACE
    DEMCR |= 1u << 24;  // TRCENA
    DWT_CTRL |= 1u;     // CYCCNTENA
#endif
    pio_hw_t *const pio = pio0;
    const cia_board_t board = *board_flash;

    memset(&L, 0, sizeof(L));
    cia_core_t k;
    {
        cia_core_t k0;
        reset(cia, &k0, &board);
        k = k0;
    }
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
        while (pio->fstat & EMPTY_RISE) {
        }
        uint32_t s = pio->rxf[SM_RISE];
    cycle:;
#if CIA_BUS_TRACE
        const uint32_t t_start = DWT_CYCCNT;
#endif
        // ~IRQ in the next cycle: ICR bit 7 as it was at the end of the last
        // one. Driven right after this cycle's fall.
        const uint32_t irq = k.ctrl & CIA_CORE_IRQ;

        uint32_t levels_chg = 0;  // port output levels that change
        bool behind = false;      // the next cycle's rise is in: next
        uint32_t next = 0;

        // The access.
        bool fell = false;
        if (!(s & CIA_S_CS)) {
            const unsigned reg = cia_s_reg(s);
            if (reg == CIA_PRB) {
                chg |= CHG_PC;
            }
            if (s & CIA_S_RW) {
                chg |= cia_core_read_effects(&k, cia, reg);
            } else {
                while (pio->fstat & EMPTY_CYCLE) {
                }
                const uint32_t d = pio->rxf[SM_CYCLE] & CIA_S_D;
                fell = true;
                if ((bool)irq != L.irq_shown) {
                    L.irq_shown = irq;
                    set_irq(irq, L.irq_pp);
                }
                chg |= cia_core_write(&k, cia, reg, d, s & CIA_S_CNT);
                if (reg <= CIA_DDRB) {
                    // The port lines follow at once: the VIC-II bank and the
                    // serial bus are on them. PB6 and PB7 as timer outputs
                    // are still as in the last cycle; the clock below tells
                    // when they change.
                    const uint32_t levels = cia_core_levels(&k);
                    const uint32_t diff = levels ^ L.levels;
                    if (diff) {
                        L.levels = levels;
                        board.outputs(levels, diff);
                    }
                    chg = (chg & ~CIA_CORE_LEVELS) | CIA_CORE_PORTS;
                }
            }
        }

        // The inputs.
        uint32_t step = 0;
        const uint32_t edges = (s ^ prev) & watch;
        prev = s;
        if (__builtin_expect(edges != 0, 0)) {
            if (!(s & CIA_S_RESET)) {
                cia_core_t k0;
                reset(cia, &k0, &board);
                k = k0;
                if (!fell) {
                    while (pio->fstat & EMPTY_CYCLE) {
                    }
                    (void)pio->rxf[SM_CYCLE];
                }
                chg = CIA_CORE_PORTS | CIA_CORE_TOD;
                // The model's inputs are high after a reset; ~RESET stays
                // high in prev, so that each cycle of it comes here, and
                // the first one after it too.
                prev = EDGES | EDGE_OTHER | (s & CIA_S_TOD_BENCH);
                goto show;
            }
            L.in_reset = false;
            if (edges & CIA_S_CNT) {
                step = cia_core_cnt(&k, cia, s & CIA_S_CNT, s & CIA_S_SP);
            }
            if (edges & ~s & CIA_S_FLAG) {
                cia_core_flag(&k);
            }
            if (edges & s & CIA_S_TOD_BENCH) {
                chg |= cia_core_tod(&k, cia);
            } else if (!L.tod_pin && L.tod_seen != cia_bus_tod_edges) {
                L.tod_seen++;
                chg |= cia_core_tod(&k, cia);
                if (L.tod_seen != cia_bus_tod_edges) {
                    prev ^= EDGE_OTHER;  // one per cycle
                }
            }
        }

        if (cia_core_clock(&k, cia, step)) {
            chg |= CIA_CORE_LEVELS;
        }
        if (chg & CIA_CORE_LEVELS) {
            const uint32_t levels = cia_core_levels(&k);
            levels_chg = levels ^ L.levels;
            L.levels = levels;
            chg = (chg & ~CIA_CORE_LEVELS) | CIA_CORE_PORTS;
            if (fell && levels_chg) {
                // PB6 or PB7, in a cycle with a write (CRA or CRB, mostly).
                // Without one it is too early here: PHI2 may still be high.
                board.outputs(levels, levels_chg);
                levels_chg = 0;
            }
        }

        behind = !(pio->fstat & EMPTY_RISE);
        if (behind) {
            next = pio->rxf[SM_RISE];
            L.lagging++;
        }
        if (!behind || (next & (CIA_S_CS | CIA_S_RW)) == CIA_S_RW) {
            // What PRA and PRB read.
            const uint32_t in = sio_hw->gpio_in & board.in_mask;
            const uint32_t in_hi = sio_hw->gpio_hi_in & board.in_mask_hi;
            if (in != L.last_in || in_hi != L.last_in_hi) {
                L.last_in = in;
                L.last_in_hi = in_hi;
                L.pins = board.pins(in, in_hi);
                chg |= CIA_CORE_PORTS;
            }
            if (!fell) {
                while (pio->fstat & EMPTY_CYCLE) {
                }
                (void)pio->rxf[SM_CYCLE];
                if ((bool)irq != L.irq_shown) {
                    L.irq_shown = irq;
                    set_irq(irq, L.irq_pp);
                }
            }
        show:
            pio->rxf_putget[SM_READ][1] = k.counters;
            pio->rxf_putget[SM_READ][3] = k.ctrl;
            if (chg & (CIA_CORE_PORTS | CIA_CORE_TOD)) {
                chg &= ~(CIA_CORE_PORTS | CIA_CORE_TOD);
                pio->rxf_putget[SM_READ][0] = cia_core_ports_word(cia, L.pins & (L.levels | board.pins_only));
                pio->rxf_putget[SM_READ][2] = cia_core_tod_word(cia);
            }
            // The ready flag for the read in the next cycle, unless PHI2 has
            // fallen again already: that read is over, and a flag set now
            // would stay for the one after, which would drive this image. If
            // the fall comes between the look and the flag, the flag is
            // taken back (in time: the next read starts half a cycle later).
            if (pio->fstat & EMPTY_CYCLE) {
                pio->irq_force = 1u << CIA_PIO_IRQ_READY;
                if (!(pio->fstat & EMPTY_CYCLE)) {
                    pio->irq = 1u << CIA_PIO_IRQ_READY;
                }
            }
        } else if (!fell) {
            (void)pio->rxf[SM_CYCLE];  // in before the next rise
            if ((bool)irq != L.irq_shown) {
                L.irq_shown = irq;
                set_irq(irq, L.irq_pp);
            }
        }
#if CIA_BUS_TRACE
        {
            uint32_t *const q = tr_p;
            q[0] = t_start;
            q[1] = DWT_CYCCNT;
            q[2] = (s & 0x07FFFFFFu) | ((uint32_t)fell << 27) | ((uint32_t)(levels_chg != 0) << 28) |
                   ((uint32_t)behind << 29);
            if (q != cia_bus_trace[CIA_BUS_TRACE_N - 1]) {
                tr_p = q + 3;
            }
        }
#endif

        // Off the critical path: PB6 and PB7 as timer outputs, ~PC, the
        // counters.
        if (levels_chg) {
            board.outputs(L.levels, levels_chg);
        }
        if (chg & (CHG_PC | CHG_PC_OFF)) {
            if (chg & CHG_PC) {
                sio_hw->gpio_oe_set = board.pc_mask;
                chg = (chg & ~CHG_PC) | CHG_PC_OFF;
            } else {
                sio_hw->gpio_oe_clr = board.pc_mask;
                chg &= ~CHG_PC_OFF;
            }
        }
        L.passes++;
        if (__builtin_expect(L.request, 0)) {
            watch = take_request(cia, &board, k.counters, k.ctrl);
            prev ^= EDGE_OTHER;  // a TOD edge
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
