// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus interface of the CIA controllers, see cia_bus.h.

#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)

#include "cia_bus.h"

#include <stddef.h>
#include <string.h>

#include "cia_bus.pio.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/busctrl.h"
#include "hardware/structs/sio.h"
#include "hardware/structs/syscfg.h"
#include "hardware/sync.h"
#include "pico.h"

#pragma GCC optimize("O3")

#if CIA_BUS_KINDS
#define COUNT(x) (x)
#else
#define COUNT(x)
#endif

// Clocks per part of a pass, by kind, in cia_bus_stats (tuning only,
// CIA_BUS_SEGS in cia_bus.h).
#if CIA_BUS_SEGS
#define SEG(v) const uint32_t v = DWT_CYCCNT
#else
#define SEG(v)
#endif

#define SM_READ 0u
#define SM_CYCLE 1u

volatile cia_bus_stats_t cia_bus_stats;
#if CIA_BUS_LATE
// Late reads (tuning only): the passes before a read whose image was ready
// later than cia_bus_late_min clocks after that cycle's PHI2 fall. The loop
// estimates the fall from passes that began on time (it waited for their
// sample) and the cycle period between two of them in a row. Entry: kind
// (bits 0 to 2), began late (bit 3), register (bits 4 to 7), clocks from the
// PHI2 fall to ready (bits 8 to 31); oldest first, the read last.
volatile uint32_t cia_bus_late[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
volatile uint32_t cia_bus_late2[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
volatile uint32_t cia_bus_late_n;
volatile uint32_t cia_bus_late_min = 230;
volatile uint32_t cia_bus_period;
static uint32_t ring[CIA_BUS_LATE_LEN], ring2[CIA_BUS_LATE_LEN];
static unsigned ring_i;
static uint32_t anchor, since_anchor, period = 300, prev_rf;
static bool prev_irq_chg;
static inline void note_pass(unsigned kind, bool late, unsigned reg, uint32_t t_start, uint32_t dr, bool irq_chg,
                             uint32_t dt, unsigned what) {
    if (!late) {
        if (since_anchor == 1 && t_start - anchor > 150 && t_start - anchor < 800) {
            period = t_start - anchor;
            cia_bus_period = period;
        }
        anchor = t_start;
        since_anchor = 0;
    }
    since_anchor++;
    const uint32_t fall = anchor + (since_anchor - 1) * period;
    const uint32_t rf = (t_start - fall) + dr;
    ring[ring_i] = kind | (late ? 8u : 0) | (reg << 4) | (irq_chg ? 1u << 8 : 0) | (rf << 9);
    ring2[ring_i] = (dt & 0xFFFFu) | (what << 16);
    ring_i = (ring_i + 1) & (CIA_BUS_LATE_LEN - 1);
    if ((kind == 2 || kind == 3 || prev_irq_chg) && prev_rf > cia_bus_late_min && cia_bus_late_n < CIA_BUS_LATE_N) {
        for (unsigned k = 0; k < CIA_BUS_LATE_LEN; k++) {
            cia_bus_late[cia_bus_late_n][k] = ring[(ring_i + k) & (CIA_BUS_LATE_LEN - 1)];
            cia_bus_late2[cia_bus_late_n][k] = ring2[(ring_i + k) & (CIA_BUS_LATE_LEN - 1)];
        }
        cia_bus_late_n = cia_bus_late_n + 1;
    }
    prev_rf = rf;
    prev_irq_chg = irq_chg;
}
#define NOTE(kind, late, reg, dr, irq_chg, dt) note_pass(kind, late, reg, t_start, dr, irq_chg, dt, what)
// What a pass did (late log): bits of WHAT_*.
#define WHAT(bit) (what |= (bit))
#else
#define NOTE(kind, late, reg, dr, irq_chg, dt)
#define WHAT(bit)
#endif
#define WHAT_INPUTS 0x01u   // board->inputs() called
#define WHAT_PORTS 0x02u    // ... and PRA/PRB changed
#define WHAT_OUTPUTS 0x04u  // board->outputs() called
#define WHAT_TOD 0x08u      // TOD edge
#define WHAT_FLAG 0x10u     // ~FLAG falling edge
#define WHAT_LEVELS 0x20u   // port levels may have changed
#define WHAT_PUBLISH 0x40u  // counters published
volatile uint32_t cia_bus_tod_edges;
volatile bool cia_bus_tod_pin;
volatile bool cia_bus_irq_push_pull;

// Bus inputs: A0 to A3, CNT, SP, ~RESET, ~FLAG, PHI2, R/~W, ~CS.
#define BUS_INPUTS                                                                  \
    ((0xFu << CIA_GPIO_A0) | (1u << CIA_GPIO_CNT) | (1u << CIA_GPIO_SP) |           \
     (1u << CIA_GPIO_RESET) | (1u << CIA_GPIO_FLAG) | (1u << CIA_GPIO_PHI2) |       \
     (1u << CIA_GPIO_RW) | (1u << CIA_GPIO_CS))

// Registers 0 to 3 and the TOD bytes are words in cia_t (cia6526.h).
_Static_assert(offsetof(cia_t, pa_pins) % 4 == 0 && offsetof(cia_t, pb_pins) == offsetof(cia_t, pa_pins) + 1 &&
                   offsetof(cia_t, ddra) == offsetof(cia_t, pa_pins) + 2 &&
                   offsetof(cia_t, ddrb) == offsetof(cia_t, pa_pins) + 3,
               "PRA, PRB, DDRA, DDRB in register order");
_Static_assert(offsetof(cia_t, tod) % 4 == 0 && offsetof(cia_t, tod_latch) % 4 == 0, "TOD words");

static inline uint32_t word_at(const uint8_t *p) {
    uint32_t w;
    memcpy(&w, p, sizeof(w));  // one load; little endian, register 4n in bits 0 to 7
    return w;
}

static inline uint32_t image_word(const cia_t *cia, unsigned i) {
    switch (i) {
    case 0:
        return word_at(&cia->pa_pins);
    case 1:
        return (uint32_t)cia->ta.counter | ((uint32_t)cia->tb.counter << 16);
    case 2:
        return word_at(cia->tod_latched ? cia->tod_latch : cia->tod);
    default:
        return (uint32_t)cia->sdr | ((uint32_t)(cia->icr | (cia->irq_out ? 0x80 : 0)) << 8) |
               ((uint32_t)cia->ta.cr << 16) | ((uint32_t)cia->tb.cr << 24);
    }
}

void __not_in_flash_func(cia_bus_image)(const cia_t *cia, uint32_t out[4]) {
    for (unsigned i = 0; i < 4; i++) {
        out[i] = image_word(cia, i);
    }
}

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

    pio_claim_sm_mask(pio0, (1u << SM_READ) | (1u << SM_CYCLE));

    uint off = pio_add_program(pio0, &cia_read_program);
    pio_sm_config c = cia_read_program_get_default_config(off);
    sm_config_set_in_pins(&c, CIA_GPIO_A0);
    sm_config_set_in_pin_count(&c, CIA_GPIO_CS - CIA_GPIO_A0 + 1);
    sm_config_set_in_shift(&c, false, false, 32);
    sm_config_set_out_pins(&c, CIA_GPIO_D0, 8);
    sm_config_set_out_shift(&c, true, false, 32);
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

    pio_set_sm_mask_enabled(pio0, (1u << SM_READ) | (1u << SM_CYCLE), true);

    // The bus loop gets the bus fabric first.
    busctrl_hw->priority = BUSCTRL_BUS_PRIORITY_PROC1_BITS;
}

// The image the read driver holds; only changed words are written.
static uint32_t shown[4];

static inline void put_word(io_rw_32 *rx, unsigned i, uint32_t w) {
    if (w != shown[i]) {
        rx[i] = w;
        shown[i] = w;
    }
}

// The counters (word 1) change in most cycles; the rest only after an
// access, a TOD edge, a full model cycle or a change on the port pins.
// words: the other words that may have changed (bit i: word i).
#define W_PORTS 0x1u  // PRA, PRB (the pins), DDRA, DDRB
#define W_TOD 0x4u
#define W_CTRL 0x8u  // SDR, ICR, CRA, CRB
#define W_ALL (W_PORTS | W_TOD | W_CTRL)
_Static_assert(CIA_TOD_REGS << 2 == W_TOD && CIA_TOD_ICR << 2 == W_CTRL, "cia_tod_tick() << 2 gives the words");
static inline void write_image(const cia_t *cia, unsigned words) {
    io_rw_32 *rx = pio0->rxf_putget[SM_READ];
    put_word(rx, 1, image_word(cia, 1));
    if (words & W_PORTS) {
        put_word(rx, 0, image_word(cia, 0));
    }
    if (words & W_TOD) {
        put_word(rx, 2, image_word(cia, 2));
    }
    if (words & W_CTRL) {
        put_word(rx, 3, image_word(cia, 3));
    }
}

// Cortex-M33 cycle counter (DWT), per core.
#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

// ~IRQ: open drain, low while the model's output is active; push-pull on
// the bench (cia_bus_irq_push_pull).
static inline void set_irq(bool active, bool push_pull) {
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

// Image words that reads with side effects change: the TOD latch (TOD
// 10ths, hours) and ICR.
// Writes that can change the port outputs: the ports, their directions and
// the control registers (PB6, PB7 timer outputs).
#define WRITE_OUTPUTS ((1u << CIA_PRA) | (1u << CIA_PRB) | (1u << CIA_DDRA) | (1u << CIA_DDRB) | \
                       (1u << CIA_CRA) | (1u << CIA_CRB))

// Counters kept in core 1's registers and stack, and published to
// cia_bus_stats about every PUBLISH passes, in a pass with time to spare (a
// stretch pass).
#define PUBLISH 256u

typedef struct {
    uint32_t passes, lagging, ready_max;
#if CIA_BUS_KINDS
    uint32_t reads, writes, quiet;
    uint32_t ready_sum, loop_sum, loop_max;
    uint32_t kind_n[7], kind_sum[7], kind_max[7];
#endif
#if CIA_BUS_SEGS
    uint32_t seg[6][6];
#endif
} acc_t;

static void __not_in_flash_func(publish)(acc_t *a, pio_hw_t *pio, uint32_t stall) {
    volatile cia_bus_stats_t *const st = &cia_bus_stats;
    st->cycles += a->passes;
    st->lagging += a->lagging;
    if (a->ready_max > st->ready_max) {
        st->ready_max = a->ready_max;
    }
#if CIA_BUS_KINDS
    st->reads += a->reads;
    st->writes += a->writes;
    st->quiet += a->quiet;
    st->ready_sum += a->ready_sum;
    st->loop_sum += a->loop_sum;
    if (a->loop_max > st->loop_max) {
        st->loop_max = a->loop_max;
    }
    for (unsigned k = 0; k < 7; k++) {
        st->kind_n[k] += a->kind_n[k];
        st->kind_sum[k] += a->kind_sum[k];
        if (a->kind_max[k] > st->kind_max[k]) {
            st->kind_max[k] = a->kind_max[k];
        }
    }
#endif
#if CIA_BUS_SEGS
    for (unsigned k = 0; k < 6; k++) {
        for (unsigned j = 0; j < 6; j++) {
            st->seg[k][j] += a->seg[k][j];
        }
    }
#endif
    // The PIO's stall flag is sticky: one or more samples were lost since
    // the last look.
    if (pio->fdebug & stall) {
        pio->fdebug = stall;
        st->overruns++;
    }
    for (uint32_t *w = (uint32_t *)a; w < (uint32_t *)(a + 1); w++) {
        *w = 0;
    }
}

// Quiet stretch. Once a quiet model cycle (cia_clock_quiet) has settled
// ~IRQ and ~PC, the quiet cycles after it change nothing but the counters
// of the timers that count PHI2. While nothing else happens (no access but
// a read without side effects, no TOD edge that sets the alarm, no change
// on CNT, ~FLAG,
// ~RESET or the port pins) and the model
// allows it (cia->quiet), the loop keeps both counters in one word,
// subtracts and shows it, and writes them back to the model when the
// stretch ends.
#ifndef CIA_BUS_TOD_STRETCH
#define CIA_BUS_TOD_STRETCH 1
#endif
#define STRETCH_WATCH (CIA_S_RESET | CIA_S_CNT | CIA_S_FLAG | CIA_S_TOD_BENCH)
// Reads with side effects on the state: ~PC (PRB), the TOD latch, ICR. A
// read of any other register changes nothing, so a stretch serves it from
// the image and goes on.
#define READ_EFFECTS ((1u << CIA_PRB) | (1u << CIA_TOD10) | (1u << CIA_TODHR) | (1u << CIA_ICR))

static inline bool stretch_access_ok(uint32_t s) {
    return (s & CIA_S_CS) || ((s & CIA_S_RW) && !((READ_EFFECTS >> cia_s_reg(s)) & 1u));
}

void __not_in_flash_func(cia_bus_run)(cia_t *cia, const cia_board_t *board) {
    (void)save_and_disable_interrupts();
    DEMCR |= 1u << 24;  // TRCENA
    DWT_CTRL |= 1u;     // CYCCNTENA
    pio_hw_t *const pio = pio0;
    const uint32_t empty = 1u << (PIO_FSTAT_RXEMPTY_LSB + SM_CYCLE);
    const uint32_t stall = 1u << (PIO_FDEBUG_RXSTALL_LSB + SM_CYCLE);
    uint32_t tod_seen = cia_bus_tod_edges;
    uint32_t prev = 0;
    bool in_reset = false;
    // A PB6 or PB7 timer output changed in the last cycle: in pulse mode it
    // goes back in this one, so the levels and pins are worked out again.
    bool pulse_prev = true;
    bool irq_shown = false;
    // Settings from core 0, read again when the counters are published.
    bool irq_pp = cia_bus_irq_push_pull;
    bool tod_pin = cia_bus_tod_pin;
    acc_t acc;
    for (uint32_t *w = (uint32_t *)&acc; w < (uint32_t *)(&acc + 1); w++) {
        *w = 0;
    }

    void (*const outputs)(cia_t *) = board->outputs;
    bool (*const inputs)(cia_t *, bool, uint32_t, uint32_t) = board->inputs;
    void (*const reset)(cia_t *) = board->reset;
    const uint32_t in_mask = board->in_mask, in_mask_hi = board->in_mask_hi;
    const uint32_t pc_mask = board->pc_mask;
    // Port output levels (cia_pa_out, cia_pb_out << 8) as last given to the
    // board; an impossible value makes the first pass give them.
    uint32_t shown_levels = 0xFFFFFFFFu;
    bool pc_shown = false;
    sio_hw->gpio_oe_clr = pc_mask;
    // The pins inputs() was last called with: it is only called again when
    // they or the port levels may have changed.
    uint32_t last_in, last_in_hi;
#if CIA_BUS_LATE
    unsigned what_next = 0;
#endif
    bool stretch = false;
    uint32_t st_w1 = 0, st_dec = 0, st_q = 0, st_in = 0, st_in_hi = 0;
    outputs(cia);
    last_in = sio_hw->gpio_in & in_mask;
    last_in_hi = sio_hw->gpio_hi_in & in_mask_hi;
    inputs(cia, true, last_in, last_in_hi);
    io_rw_32 *const rx = pio->rxf_putget[SM_READ];
    for (unsigned i = 0; i < 4; i++) {
        shown[i] = image_word(cia, i);  // all four, whatever the PIO held
        rx[i] = shown[i];
    }
    set_irq(false, irq_pp);
    pio->irq_force = 1u << CIA_PIO_IRQ_READY;
    pio->fdebug = stall;

    for (;;) {
        // A sample already waiting: the last pass ended after the next
        // PHI2 fall.
        const bool late = !(pio->fstat & empty);
        if (late) {
            acc.lagging++;
        } else {
            while (pio->fstat & empty) {
            }
        }
        const uint32_t s = pio->rxf[SM_CYCLE];
#if CIA_BUS_KINDS || CIA_BUS_LATE
        const uint32_t t_start = DWT_CYCCNT;
#endif
#if CIA_BUS_LATE
        unsigned what = what_next;  // a publish ends in the next pass's time
        what_next = 0;
#endif

        if (stretch) {
#if CIA_BUS_TOD_STRETCH
            const uint32_t chg = (s ^ prev) & STRETCH_WATCH;
            if (!(chg & ~(CIA_S_TOD_BENCH | CIA_S_FLAG)) && stretch_access_ok(s) && st_q &&
                (sio_hw->gpio_in & in_mask) == st_in && (sio_hw->gpio_hi_in & in_mask_hi) == st_in_hi) {
                // A ~FLAG edge that starts no interrupt and a TOD edge that
                // sets no alarm keep the stretch. Taken last, once nothing
                // else ends it (in the chip a write in the same cycle comes
                // first); ~FLAG first, as it may still end it.
                if (__builtin_expect(chg || (!tod_pin && cia_bus_tod_edges != tod_seen), 0)) {
                    if ((chg & CIA_S_TOD_BENCH) && !tod_pin) {
                        goto stretch_end;  // the bench TOD pin, not in use
                    }
                    if (chg & CIA_S_FLAG) {
                        cia->flag_in = s & CIA_S_FLAG;
                        if (!cia_flag_quiet(cia)) {
                            goto stretch_end;
                        }
                    }
                    unsigned tod = 0;
                    if (chg & CIA_S_TOD_BENCH) {
                        if (s & CIA_S_TOD_BENCH) {
                            tod = cia_tod_tick(cia);
                        }
                    } else if (!tod_pin && cia_bus_tod_edges != tod_seen) {
                        tod = cia_tod_tick(cia);
                        tod_seen++;
                    }
                    prev ^= chg;
                    if (tod) {
                        put_word(rx, 2, image_word(cia, 2));
                    }
                    if ((chg & CIA_S_FLAG) || (tod & CIA_TOD_ICR)) {
                        put_word(rx, 3, image_word(cia, 3));  // ICR bit 4 or 2
                    }
                    if (tod & CIA_TOD_ICR) {
                        // The alarm: a full cycle, in the normal path (the
                        // edges are taken: prev, tod_seen).
                        st_q = 0;
                        goto stretch_end;
                    }
                }
#else
            if (!((s ^ prev) & STRETCH_WATCH) && stretch_access_ok(s) && st_q &&
                (tod_pin || cia_bus_tod_edges == tod_seen) && (sio_hw->gpio_in & in_mask) == st_in &&
                (sio_hw->gpio_hi_in & in_mask_hi) == st_in_hi) {
#endif
                st_q--;
                st_w1 -= st_dec;
                rx[1] = st_w1;
                pio->irq_force = 1u << CIA_PIO_IRQ_READY;
                acc.passes++;
#if CIA_BUS_KINDS || CIA_BUS_LATE
                const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
                acc.reads += !(s & CIA_S_CS);
                acc.quiet++;
                acc.ready_sum += dt;
                acc.loop_sum += dt;
                acc.kind_n[6]++;
                acc.kind_sum[6] += dt;
                if (dt > acc.kind_max[6]) {
                    acc.kind_max[6] = dt;
                }
#endif
                NOTE(6, late, 0, dt, false, dt);
                if (acc.passes >= PUBLISH) {
                    publish(&acc, pio, stall);
#if CIA_BUS_LATE
                    what_next = WHAT_PUBLISH;
#endif
                    irq_pp = cia_bus_irq_push_pull;
                    tod_pin = cia_bus_tod_pin;
                    set_irq(irq_shown, irq_pp);
                }
                continue;
            }
#if CIA_BUS_TOD_STRETCH
        stretch_end:
#endif
            // The stretch ends: the model takes the counters back.
            cia->ta.counter = (uint16_t)st_w1;
            cia->tb.counter = (uint16_t)(st_w1 >> 16);
            cia->quiet = (uint16_t)st_q;
            shown[1] = st_w1;
            stretch = false;
        }

#if !(CIA_BUS_KINDS || CIA_BUS_LATE)
        const uint32_t t_start = DWT_CYCCNT;
#endif
        const bool tod_rise = (s & ~prev) & CIA_S_TOD_BENCH;
        prev = s;
        acc.passes++;

        if (!(s & CIA_S_RESET)) {
            if (!in_reset) {
                cia_bus_stats.resets++;
                in_reset = true;
            }
            cia_reset(cia);
            irq_shown = false;
            set_irq(false, irq_pp);
            pc_shown = false;
            sio_hw->gpio_oe_clr = pc_mask;
            shown_levels = 0xFFFFFFFFu;
            reset(cia);
            last_in = sio_hw->gpio_in & in_mask;
            last_in_hi = sio_hw->gpio_hi_in & in_mask_hi;
            inputs(cia, true, last_in, last_in_hi);
            write_image(cia, W_ALL);
            pio->irq_force = 1u << CIA_PIO_IRQ_READY;
            pulse_prev = true;
            continue;
        }
        in_reset = false;

        // ~IRQ first: this cycle's pin is ICR bit 7 as it was at the end of
        // the last cycle (cia_clock sets irq_pin from irq_prev), which
        // nothing in this pass can change. Driving it now takes it off the
        // critical path; the last check of the old level was before this
        // PHI2 fall.
        const bool irq = cia->irq_prev;
        const bool irq_chg = irq != irq_shown;
        if (irq_chg) {
            irq_shown = irq;
            set_irq(irq, irq_pp);
        }

        SEG(t_a);
        cia->cnt_in = s & CIA_S_CNT;
        cia->sp_in = s & CIA_S_SP;
        cia->flag_in = s & CIA_S_FLAG;
        unsigned kind = 0;   // see cia_bus_stats_t
        unsigned image = 0;  // image words besides the counters that may have changed
        bool levels = pulse_prev; // the port's output levels may have changed
        bool out;                 // the output pins must be set
        bool pulse = false;
        if (!(s & CIA_S_CS)) {
            const unsigned reg = cia_s_reg(s);
            if (s & CIA_S_RW) {
                cia_read_effects(cia, reg);
                kind = 2;
                image = reg == CIA_ICR ? W_CTRL : (reg == CIA_TOD10 || reg == CIA_TODHR) ? W_TOD : 0;
                COUNT(acc.reads++);
            } else {
                cia_write(cia, reg, (uint8_t)(s & CIA_S_D));
                kind = 4;
                // The written register's word; a TOD write may also set the
                // alarm in ICR. (Latches, ICR's mask and the port registers
                // only show through the counters, a full cycle or the pins.)
                image = (1u << (reg >> 2)) | ((reg >> 2) == 2 ? W_CTRL : 0);
                levels = (WRITE_OUTPUTS >> reg) & 1u;  // checked below
                COUNT(acc.writes++);
            }
        }
        if (tod_pin) {
            if (tod_rise) {
                WHAT(WHAT_TOD);
                image |= cia_tod_tick(cia) << 2;  // W_TOD, and W_CTRL for the alarm
            }
        } else if (cia_bus_tod_edges != tod_seen) {
            tod_seen++;
            WHAT(WHAT_TOD);
            image |= cia_tod_tick(cia) << 2;
        }
        SEG(t_b);
        if (!(s & CIA_S_FLAG) && cia->flag_prev) {
            image |= W_CTRL;  // a falling ~FLAG edge sets ICR bit 4, also in a quiet cycle
            WHAT(WHAT_FLAG);
        }
        // An interrupt in the pipeline sets ICR bit 7 in this cycle, also
        // in a quiet one; a ~FLAG edge (above) may start one.
        if (cia->irq_pipe) {
            image |= W_CTRL;
        }
        if (cia_clock_quiet(cia)) {
            COUNT(acc.quiet++);
        } else {
            cia_clock_full(cia);
            kind++;
            image |= W_CTRL;  // and the counters: ICR, CRA, CRB (one-shot), SDR
            // PB6, PB7: a timer output changes when the timer underflows.
            if ((cia->ta.underflow && (cia->ta.cr & 0x02)) || (cia->tb.underflow && (cia->tb.cr & 0x02))) {
                levels = pulse = true;
            }
        }
        SEG(t_c);
        // The port output levels may have changed: only if they did, the
        // board works out the inputs again and sets the pins. (A 6510
        // read-modify-write first writes the old value back.)
        if (levels) {
            const uint32_t lv = cia_pa_out(cia) | ((uint32_t)cia_pb_out(cia) << 8);
            levels = lv != shown_levels;
            shown_levels = lv;
        }
        out = levels;
        const uint32_t in = sio_hw->gpio_in & in_mask;
        const uint32_t in_hi = sio_hw->gpio_hi_in & in_mask_hi;
        if (levels || in != last_in || in_hi != last_in_hi) {
            last_in = in;
            last_in_hi = in_hi;
            WHAT(WHAT_INPUTS | (levels ? WHAT_LEVELS : 0));
            if (inputs(cia, levels, in, in_hi)) {
                image |= W_PORTS;
                WHAT(WHAT_PORTS);
            }
        }
        SEG(t_d);
        write_image(cia, image);
        // Ready: the read driver may drive this cycle's byte now.
        pio->irq_force = 1u << CIA_PIO_IRQ_READY;
        const uint32_t t_ready = DWT_CYCCNT;

        // Off the critical path: ~PC, low in the cycle after a port B
        // access; the output pins (the port B timer outputs also go back in
        // the cycle after), then the counters.
        if (cia->pc != pc_shown) {
            pc_shown = cia->pc;
            if (pc_shown) {
                sio_hw->gpio_oe_set = pc_mask;
            } else {
                sio_hw->gpio_oe_clr = pc_mask;
            }
        }
        if (out) {
            WHAT(WHAT_OUTPUTS);
            outputs(cia);
        }
        pulse_prev = pulse;
        const uint32_t dr = t_ready - t_start;
        if (dr > acc.ready_max) {
            acc.ready_max = dr;
        }
#if CIA_BUS_KINDS || CIA_BUS_LATE
        const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
        acc.ready_sum += dr;
        acc.loop_sum += dt;
        if (dt > acc.loop_max) {
            acc.loop_max = dt;
        }
#if CIA_BUS_SEGS
        acc.seg[kind][0] += t_a - t_start;
        acc.seg[kind][1] += t_b - t_a;
        acc.seg[kind][2] += t_c - t_b;
        acc.seg[kind][3] += t_d - t_c;
        acc.seg[kind][4] += t_ready - t_d;
        acc.seg[kind][5] += dt - (t_ready - t_start);
#endif
        acc.kind_n[kind]++;
        acc.kind_sum[kind] += dt;
        if (dt > acc.kind_max[kind]) {
            acc.kind_max[kind] = dt;
        }
#endif
        NOTE(kind, late, cia_s_reg(s), dr, irq_chg, dt);
        // A quiet cycle with ~IRQ and ~PC settled starts a stretch: no
        // interrupt in the pipeline either (cia_clock_quiet moves it on).
        if (kind == 0 && !out && !pulse && cia->quiet && !cia->pc && !cia->pc_next && !cia->irq_pipe &&
            cia->irq_pin == cia->irq_out && cia->irq_prev == cia->irq_out) {
            stretch = true;
            st_w1 = shown[1];
            st_dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
            st_q = cia->quiet;
            st_in = in;
            st_in_hi = in_hi;
        }
        // Usually in a stretch pass, which has the time; here only if no
        // stretch came for a while.
        if (acc.passes >= 4 * PUBLISH && kind == 0) {
            publish(&acc, pio, stall);
#if CIA_BUS_LATE
            what_next = WHAT_PUBLISH;
#endif
            irq_pp = cia_bus_irq_push_pull;
            tod_pin = cia_bus_tod_pin;
            set_irq(irq_shown, irq_pp);
        }
    }
}

#endif
