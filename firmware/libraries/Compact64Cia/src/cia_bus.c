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

#define SM_READ 0u
#define SM_CYCLE 1u
#define SM_RISE 2u
#define EMPTY_CYCLE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_CYCLE))
#define EMPTY_RISE (1u << (PIO_FSTAT_RXEMPTY_LSB + SM_RISE))

// The ready flag for the read in the next cycle, unless PHI2 has fallen
// again already: that read is over, and a flag set now would stay for the
// one after (the read driver clears it at the fall), which would drive this
// image. If the fall comes between the look and the flag, the flag is taken
// back (in time: the next read starts half a cycle later). late: the pass
// began after its cycle's rise; one that began on time and did little after
// the fall is far from the next one, and need not look again.
static inline __attribute__((always_inline)) void set_ready(pio_hw_t *pio, bool late) {
    if (pio->fstat & EMPTY_CYCLE) {
        pio->irq_force = 1u << CIA_PIO_IRQ_READY;
        if (late && !(pio->fstat & EMPTY_CYCLE)) {
            pio->irq = 1u << CIA_PIO_IRQ_READY;
        }
    }
}

// Cortex-M33 cycle counter (DWT), per core.
#define DEMCR (*(volatile uint32_t *)0xE000EDFCu)
#define DWT_CTRL (*(volatile uint32_t *)0xE0001000u)
#define DWT_CYCCNT (*(volatile uint32_t *)0xE0001004u)

volatile cia_bus_stats_t cia_bus_stats;
#if CIA_BUS_LATE
// Late reads (tuning only): the passes before a read whose image was shown
// later than cia_bus_late_min clocks after the PHI2 fall before that read's
// cycle. The fall is when the loop took the cycle sampler's word, or, if
// that was waiting already, the last fall plus the cycle period (measured
// between two falls the loop waited for). Entry: kind (bits 0 to 3), began
// late (bit 4), register (bits 5 to 8), ~IRQ changed (bit 9), clocks from
// the PHI2 fall to ready (bits 10 to 31); oldest first, the read last.
volatile uint32_t cia_bus_late[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
volatile uint32_t cia_bus_late2[CIA_BUS_LATE_N][CIA_BUS_LATE_LEN];
volatile uint32_t cia_bus_late_n;
volatile uint32_t cia_bus_late_min = 230;
volatile uint32_t cia_bus_period;
static uint32_t ring[CIA_BUS_LATE_LEN], ring2[CIA_BUS_LATE_LEN];
static unsigned ring_i;
static uint32_t t_fall, period = 300, prev_rf;
static bool fall_waited, prev_irq_chg;
// The fall of this pass's cycle, as the loop took the cycle sampler's word.
static void __attribute__((noinline)) __not_in_flash_func(note_fall)(bool waiting) {
    if (waiting) {
        const uint32_t now = DWT_CYCCNT;
        if (fall_waited && now - t_fall > 150 && now - t_fall < 800) {
            period = now - t_fall;
            cia_bus_period = period;
        }
        t_fall = now;
    } else {
        t_fall += period;
    }
    fall_waited = waiting;
}
static void __attribute__((noinline)) __not_in_flash_func(note_pass)(unsigned kind, bool late, uint32_t s, uint32_t t_ready, bool irq_chg, uint32_t dt,
                             unsigned what) {
    const uint32_t rf = t_ready - t_fall;
    ring[ring_i] = kind | (late ? 0x10u : 0) | (cia_s_reg(s) << 5) | (irq_chg ? 1u << 9 : 0) | (rf << 10);
    ring2[ring_i] = (dt & 0xFFFFu) | (what << 16);
    ring_i = (ring_i + 1) & (CIA_BUS_LATE_LEN - 1);
    // This pass's sample holds a read (served with the last pass's image),
    // or the last pass changed ~IRQ.
    // Or the read driver gave up on this pass's read (always logged).
    const bool read = !(s & CIA_S_CS) && (s & CIA_S_RW);
    const bool missed = pio0->irq & (1u << CIA_PIO_IRQ_MISSED);
    if (missed) {
        pio0->irq = 1u << CIA_PIO_IRQ_MISSED;
    }
    if ((missed || ((read || prev_irq_chg) && prev_rf > cia_bus_late_min)) && cia_bus_late_n < CIA_BUS_LATE_N) {
        for (unsigned k = 0; k < CIA_BUS_LATE_LEN; k++) {
            cia_bus_late[cia_bus_late_n][k] = ring[(ring_i + k) & (CIA_BUS_LATE_LEN - 1)];
            cia_bus_late2[cia_bus_late_n][k] = ring2[(ring_i + k) & (CIA_BUS_LATE_LEN - 1)];
        }
        cia_bus_late_n = cia_bus_late_n + 1;
    }
    prev_rf = rf;
    prev_irq_chg = irq_chg;
}
#define NOTE(kind, late, s, dr, irq_chg, dt) note_pass(kind, late, s, t_start + (dr), irq_chg, dt, what)
#define NOTE_FALL(waiting) note_fall(waiting)
// What a pass did (late log): bits of WHAT_*.
#define WHAT(bit) (what |= (bit))
#else
#define NOTE(kind, late, s, dr, irq_chg, dt)
#define NOTE_FALL(waiting)
#define WHAT(bit)
#endif
#define WHAT_INPUTS 0x01u   // board->inputs() called
#define WHAT_PORTS 0x02u    // ... and PRA/PRB changed
#define WHAT_OUTPUTS 0x04u  // board->outputs() called
#define WHAT_TOD 0x08u      // TOD edge
#define WHAT_FLAG 0x10u     // ~FLAG falling edge
#define WHAT_LEVELS 0x20u   // port levels may have changed
#define WHAT_REQUEST 0x40u  // core 0's request taken
#if CIA_BUS_TRACE
// Every pass of the last batch (from its reset on): start, ready, and the
// sample with the kind of pass in bits 27 to 31 (tuning only).
uint32_t cia_bus_trace[CIA_BUS_TRACE_N][3];
static uint32_t *tr_p = cia_bus_trace[0];
#define TRACE(kind, s, t_rdy)                                  \
    do {                                                       \
        uint32_t *const q_ = tr_p;                             \
        const uint32_t r_ = (t_rdy);                           \
        q_[0] = t_start;                                       \
        q_[1] = r_;                                            \
        q_[2] = ((s) & 0x07FFFFFFu) | ((uint32_t)(kind) << 27); \
        if (q_ != cia_bus_trace[CIA_BUS_TRACE_N - 1]) {        \
            tr_p = q_ + 3;                                     \
        }                                                      \
    } while (0)
#else
#define TRACE(kind, s, t_rdy)
#endif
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

static inline __attribute__((always_inline)) uint32_t word_at(const uint8_t *p) {
    uint32_t w;
    memcpy(&w, p, sizeof(w));  // one load; little endian, register 4n in bits 0 to 7
    return w;
}

static inline __attribute__((always_inline)) uint32_t image_word(const cia_t *cia, unsigned i) {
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

// The image the read driver holds; only changed words are written.
static uint32_t __scratch_x("cia") shown[4];

static inline __attribute__((always_inline)) void put_word(io_rw_32 *rx, unsigned i, uint32_t w) {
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
static inline __attribute__((always_inline)) void write_image(const cia_t *cia, unsigned words) {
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

// Image words that reads with side effects change: the TOD latch (TOD
// 10ths, hours) and ICR.
// Writes that can change the port outputs: the ports, their directions and
// the control registers (PB6, PB7 timer outputs).
#define WRITE_OUTPUTS ((1u << CIA_PRA) | (1u << CIA_PRB) | (1u << CIA_DDRA) | (1u << CIA_DDRB) | \
                       (1u << CIA_CRA) | (1u << CIA_CRB))

// Kinds of passes (cia_bus_stats_t).
enum {
    K_IDLE = 0,  // slow passes: no access, read, write; each + 1 with a full model cycle
    K_READ = 2,
    K_WRITE = 4,
    K_STRETCH = 6,
    K_MEDIUM = 7,
    K_EVENT = 8,
    K_LEAN_WRITE = 9,  // the write pass
    K_TIMER = 10,
};

// Counters of core 1, only ever counting up (the maxima aside): core 0
// collects them (cia_bus_poll), so that no pass has to.
typedef struct {
    uint32_t passes, lagging, ready_max;
#if CIA_BUS_KINDS
    uint32_t reads, writes, quiet;
    uint32_t ready_sum, loop_sum, loop_max;
    uint32_t kind_n[CIA_BUS_KINDS_N], kind_sum[CIA_BUS_KINDS_N], kind_max[CIA_BUS_KINDS_N];
#endif
} acc_t;

#define STALL ((1u << (PIO_FDEBUG_RXSTALL_LSB + SM_CYCLE)) | (1u << (PIO_FDEBUG_RXSTALL_LSB + SM_RISE)))

// Waits for the PHI2 fall of the cycle the pass works on (the cycle
// sampler's word) and returns that word. The next cycle's image and the
// ready flag are written only after it: the read driver clears the flag
// when PHI2 falls.
#if CIA_BUS_KINDS
static uint32_t fall_wait;  // clocks this pass waited for the fall
#endif
static inline __attribute__((always_inline)) uint32_t take_fall(void) {
#if CIA_BUS_LATE
    const bool waiting = pio0->fstat & EMPTY_CYCLE;
#endif
#if CIA_BUS_KINDS
    const uint32_t t0 = DWT_CYCCNT;
#endif
    while (pio0->fstat & EMPTY_CYCLE) {
    }
#if CIA_BUS_KINDS
    fall_wait += DWT_CYCCNT - t0;
#endif
    NOTE_FALL(waiting);
    return pio0->rxf[SM_CYCLE];
}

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

// The loop's state, shared by its passes. Core 0 only touches acc and
// request (cia_bus_poll).
typedef struct {
    cia_t *cia;
    bool (*inputs)(cia_t *, uint32_t, uint32_t, uint32_t);
    void (*outputs)(uint32_t);
    uint32_t in_mask, in_mask_hi, pc_mask;
    uint32_t prev;     // the last sample
    // From the timer passes (timer_pass()): the cycle they leave to the slow
    // pass, and whether the interrupt output or ~PC move in the next one.
    uint32_t s, t_start;
    bool move;
    unsigned image_next;  // image words a pass handing on to the slow pass changed (W_*)
    uint32_t tod_seen; // TOD edges taken from cia_bus_tod_edges
    // The pins inputs() was last called with: it is only called again when
    // they or the port levels may have changed.
    uint32_t last_in, last_in_hi;
    // Port output levels (cia_pa_out, cia_pb_out << 8) as last given to the
    // board; an impossible value makes the next slow pass give them.
    uint32_t shown_levels;
    bool irq_shown, pc_shown, in_reset;
    // A PB6 or PB7 timer output changed in the last cycle: in pulse mode it
    // goes back in this one, so the levels and pins are worked out again.
    bool pulse_prev;
    // Settings from core 0, read again when it asks for it (request).
    bool irq_pp, tod_pin;
    volatile bool request;
#if CIA_BUS_LATE
    unsigned what_next;  // a request taken ends in the next pass's time
#endif
    acc_t acc;
} loop_t;

static loop_t __scratch_x("cia") L;

// What core 0 asked for: the settings, and back in step with the samplers
// after lost samples. Rare, so a pass only looks at L.request.
static void __attribute__((noinline)) __not_in_flash_func(take_request)(void) {
    L.request = false;
    __dmb();  // the settings as they are after this
    L.irq_pp = cia_bus_irq_push_pull;
    L.tod_pin = cia_bus_tod_pin;
    set_irq(L.irq_shown, L.irq_pp);
    if (pio0->fdebug & STALL) {
        pio0->fdebug = STALL;
        cia_bus_stats.overruns++;
        resync();
    }
#if CIA_BUS_LATE
    L.what_next = WHAT_REQUEST;
#endif
}

// Core 0: adds what core 1 counted since the last call to cia_bus_stats.
void cia_bus_poll(void) {
    static acc_t last;
    const uint32_t irqs = save_and_disable_interrupts();
    volatile cia_bus_stats_t *const st = &cia_bus_stats;
    volatile acc_t *const a = &L.acc;
#define TAKE(field, sum)                    \
    do {                                    \
        const uint32_t v = a->field;        \
        sum += v - last.field;              \
        last.field = v;                     \
    } while (0)
#define TAKE_MAX(field, max)                \
    do {                                    \
        const uint32_t v = a->field;        \
        a->field = 0;                       \
        if (v > max) {                      \
            max = v;                        \
        }                                   \
    } while (0)
    TAKE(passes, st->cycles);
    TAKE(lagging, st->lagging);
    TAKE_MAX(ready_max, st->ready_max);
#if CIA_BUS_KINDS
    TAKE(reads, st->reads);
    TAKE(writes, st->writes);
    TAKE(quiet, st->quiet);
    TAKE(ready_sum, st->ready_sum);
    TAKE(loop_sum, st->loop_sum);
    TAKE_MAX(loop_max, st->loop_max);
    for (unsigned k = 0; k < CIA_BUS_KINDS_N; k++) {
        TAKE(kind_n[k], st->kind_n[k]);
        TAKE(kind_sum[k], st->kind_sum[k]);
        TAKE_MAX(kind_max[k], st->kind_max[k]);
    }
#endif
#undef TAKE
#undef TAKE_MAX
#if !CIA_BUS_LATE
    // The read driver's flag for a read it gave up on is sticky: one or more
    // since the last look. (The late log takes it itself.)
    if (pio0->irq & (1u << CIA_PIO_IRQ_MISSED)) {
        pio0->irq = 1u << CIA_PIO_IRQ_MISSED;
        st->missed++;
    }
#endif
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

#if CIA_BUS_KINDS
static void __attribute__((noinline)) __not_in_flash_func(count_kind)(unsigned kind, uint32_t dr, uint32_t dt) {
    dt -= fall_wait;  // the pass's work
    dr -= fall_wait;
    L.acc.ready_sum += dr;
    L.acc.loop_sum += dt;
    if (dt > L.acc.loop_max) {
        L.acc.loop_max = dt;
    }
    L.acc.kind_n[kind]++;
    L.acc.kind_sum[kind] += dt;
    if (dt > L.acc.kind_max[kind]) {
        L.acc.kind_max[kind] = dt;
    }
}
#endif

// Quiet cycles in which nothing happens but the counters are the usual
// case, and the loop has six kinds of passes. Each begins at its cycle's
// PHI2 rise (cia_rise), when the access is known, does what it can, waits
// for the fall (cia_cycle: a write's data, the cycle's end), finishes the
// cycle and sets the ready flag for the next one's read.
//
//   stretch  The model is in its quiet cycles (cia->quiet); no access but a
//            read without side effects, no edge on ~RESET, CNT or the TOD
//            pin, no change on the input pins. The loop keeps both counters
//            in one word (st_w1), subtracts and shows it, and hands them back
//            to the model when the stretch ends. About 70 clocks. Where
//            something else moves (move_step: the interrupt output's
//            pipeline, ~PC, a timer's pipeline after a control register
//            write or its loop on a latch of 0), or with a ~FLAG edge, it
//            moves that too. A stretch pass that finds the next cycle over
//            already takes it too, if it is one for a stretch (catching up
//            after a slower pass).
//   write    A write that keeps the model quiet, with a TOD or ~FLAG edge
//            and the input pins: the model takes the write (none if it
//            changes nothing, as the dummy write of a 6510
//            read-modify-write often does), the rest as a stretch. A write
//            that ends the quiet cycles goes on in the slow pass.
//   event    As a stretch, with what changes no more than the image, TOD and
//            ICR: a read of ICR with no interrupt, of TOD 10ths or hours, a
//            ~FLAG edge that starts no interrupt, a TOD edge, the input pins.
//   medium   The model stays in its quiet cycles, but something besides the
//            counters moves: a read with side effects (~PC, ICR), the
//            interrupt output's pipeline, ~PC. The model takes a quiet cycle.
//   timer    A timer underflows, or did in the last cycle (timer_pass): the
//            full model cycle for just that, with any read and most writes.
//            It goes on by itself until the model is quiet again.
//   slow     Everything else (slow_pass): full model cycles, CNT edges,
//            ~RESET, control register writes near an underflow.
//
// The read driver gives up on a read whose image is not ready by the fall:
// that read is not driven at all (cia_bus_stats.missed). ~IRQ for a cycle
// is set after the fall of the cycle before; a pass that ends after that
// fall sets it itself (irq_early), so that it need not wait for the next.
//
// The slow pass is a function of its own, so that the other passes keep
// their values in registers. Its state is in L.
#define STRETCH_WATCH (CIA_S_RESET | CIA_S_CNT | CIA_S_FLAG | CIA_S_TOD_BENCH)
// Reads with side effects on the state: ~PC (PRB), the TOD latch, ICR. A
// read of any other register changes nothing, so a stretch serves it from
// the image and goes on.
#define READ_EFFECTS ((1u << CIA_PRB) | (1u << CIA_TOD10) | (1u << CIA_TODHR) | (1u << CIA_ICR))

// At the end of a pass that ran past the next cycle's PHI2 fall: ~IRQ for
// the cycle after that may change now, so it need not wait for the next
// pass (which sets it after taking that fall).
static inline __attribute__((always_inline)) void irq_early(const cia_t *cia, pio_hw_t *pio) {
    if (cia->irq_prev != L.irq_shown && !(pio->fstat & EMPTY_CYCLE)) {
        L.irq_shown = cia->irq_prev;
        set_irq(L.irq_shown, L.irq_pp);
    }
}

// The port output levels, as the board hooks take them.
static inline __attribute__((always_inline)) uint32_t port_levels(const cia_t *c) {
    return cia_pa_out(c) | ((uint32_t)cia_pb_out(c) << 8);
}

static inline __attribute__((always_inline)) bool stretch_access_ok(uint32_t s) {
    return (s & CIA_S_CS) || ((s & CIA_S_RW) && !((READ_EFFECTS >> cia_s_reg(s)) & 1u));
}

// A timer whose pipeline moves (quiet_pipes) is at least 2 away from an
// underflow (st_w1: the counters), or the cycle is a full one with it.
static inline __attribute__((always_inline)) bool pipes_ok(const cia_t *c, uint32_t st_w1) {
    return !c->quiet_pipes ||
           (!((c->quiet_pipes & 1u) && (uint16_t)st_w1 < 2) && !((c->quiet_pipes & 2u) && (st_w1 >> 16) < 2));
}

// The model's interrupt output, ~PC or a timer pipeline still move in the
// next quiet cycle: the stretch pass moves them too.
static inline __attribute__((always_inline)) bool moving(const cia_t *c) {
    return c->irq_pipe || c->quiet_pipes || c->quiet_loop || c->pc || c->pc_next || c->irq_pin != c->irq_out ||
           c->irq_prev != c->irq_out;
}

// Whether this cycle has a TOD edge (tod_edge() takes it).
static inline __attribute__((always_inline)) bool tod_pending(uint32_t s, uint32_t prev) {
    return L.tod_pin ? ((s & ~prev) & CIA_S_TOD_BENCH) != 0 : cia_bus_tod_edges != L.tod_seen;
}

// The TOD edge of this cycle, if any (the bench pin's rising edge, or one
// from core 0): applied to the model; returns the image words it changed.
static inline __attribute__((always_inline)) unsigned tod_edge(cia_t *cia, uint32_t s, uint32_t prev) {
    if (L.tod_pin) {
        if ((s & ~prev) & CIA_S_TOD_BENCH) {
            return cia_tod_tick(cia) << 2;  // W_TOD, and W_CTRL for the alarm
        }
    } else if (cia_bus_tod_edges != L.tod_seen) {
        L.tod_seen++;
        return cia_tod_tick(cia) << 2;
    }
    return 0;
}

// A slow pass: the whole model cycle. Returns true if the next passes may
// be stretch or medium passes (the model's next cycle is quiet).
static bool __attribute__((noinline)) __not_in_flash_func(slow_pass)(uint32_t s, uint32_t t_start, bool late,
                                                                     bool fell, bool wrote) {
    (void)late;
    cia_t *const cia = L.cia;
    pio_hw_t *const pio = pio0;
#if CIA_BUS_LATE
    unsigned what = L.what_next;
    L.what_next = 0;
#endif
    const uint32_t prev = L.prev;
    L.prev = s;
    L.acc.passes++;

    if (!(s & CIA_S_RESET)) {
        if (!L.in_reset) {
            cia_bus_stats.resets++;
            L.in_reset = true;
#if CIA_BUS_TRACE
            tr_p = cia_bus_trace[0];
#endif
        }
        cia_reset(cia);
        L.irq_shown = false;
        set_irq(false, L.irq_pp);
        L.pc_shown = false;
        sio_hw->gpio_oe_clr = L.pc_mask;
        L.shown_levels = port_levels(cia);  // all released
        L.outputs(L.shown_levels);
        L.last_in = sio_hw->gpio_in & L.in_mask;
        L.last_in_hi = sio_hw->gpio_hi_in & L.in_mask_hi;
        L.inputs(cia, L.shown_levels, L.last_in, L.last_in_hi);
        if (!fell) {
            (void)take_fall();
        }
        write_image(cia, W_ALL);
        set_ready(pio, true);
        L.pulse_prev = true;
        return false;
    }
    L.in_reset = false;
    bool irq_chg_due = false;

    // ~IRQ in the next cycle: ICR bit 7 as it was at the end of the last
    // one (cia_clock sets irq_pin from irq_prev), which nothing in this pass
    // can change. A change is driven right after this cycle's PHI2 fall:
    // now if the pass began after it, else when it takes the fall.
    const bool irq = cia->irq_prev;
    const bool irq_chg = irq != L.irq_shown;
    if (irq_chg) {
        L.irq_shown = irq;
        if (fell || !(pio->fstat & EMPTY_CYCLE)) {
            set_irq(irq, L.irq_pp);
            irq_chg_due = false;
        } else {
            irq_chg_due = true;
        }
    }

    cia->cnt_in = s & CIA_S_CNT;
    cia->sp_in = s & CIA_S_SP;
    cia->flag_in = s & CIA_S_FLAG;
    unsigned kind = K_IDLE;
    unsigned image = L.image_next;  // image words besides the counters that may have changed
    L.image_next = 0;
    bool levels = L.pulse_prev;  // the port's output levels may have changed
    bool pulse = false;
    if (!(s & CIA_S_CS)) {
        const unsigned reg = cia_s_reg(s);
        if (s & CIA_S_RW) {
            cia_read_effects(cia, reg);
            kind = K_READ;
            image |= reg == CIA_ICR ? W_CTRL : (reg == CIA_TOD10 || reg == CIA_TODHR) ? W_TOD : 0;
            COUNT(L.acc.reads++);
        } else {
            // The data comes with the fall: everything before this point is
            // done while the pass waits for it. (A write pass may have done
            // the write already: wrote.)
            if (!fell) {
                s = (s & ~CIA_S_D) | (take_fall() & CIA_S_D);
                fell = true;
                if (irq_chg_due) {
                    set_irq(irq, L.irq_pp);
                    irq_chg_due = false;
                }
            }
            if (!wrote) {
                cia_write(cia, reg, (uint8_t)(s & CIA_S_D));
            }
            kind = K_WRITE;
            // The written register's word; a TOD write may also set the
            // alarm in ICR. (Latches, ICR's mask and the port registers
            // only show through the counters, a full cycle or the pins.)
            image |= (1u << (reg >> 2)) | ((reg >> 2) == 2 ? W_CTRL : 0);
            levels = (WRITE_OUTPUTS >> reg) & 1u;  // checked below
            COUNT(L.acc.writes++);
        }
    }
    const unsigned tod = tod_edge(cia, s, prev);
    if (tod) {
        WHAT(WHAT_TOD);
        image |= tod;
    }
    if (!(s & CIA_S_FLAG) && cia->flag_prev) {
        image |= W_CTRL;  // a falling ~FLAG edge sets ICR bit 4, also in a quiet cycle
        WHAT(WHAT_FLAG);
    }
    // An interrupt in the pipeline sets ICR bit 7 in this cycle, also in a
    // quiet one; a ~FLAG edge (above) may start one.
    if (cia->irq_pipe) {
        image |= W_CTRL;
    }
    if (cia_clock_quiet(cia)) {
        COUNT(L.acc.quiet++);
    } else {
        cia_clock_full(cia);
        kind++;
        image |= W_CTRL;  // and the counters: ICR, CRA, CRB (one-shot), SDR
        // PB6, PB7: a timer output changes when the timer underflows.
        if ((cia->ta.underflow && (cia->ta.cr & 0x02)) || (cia->tb.underflow && (cia->tb.cr & 0x02))) {
            levels = pulse = true;
        }
    }
    // The port output levels may have changed: only if they did, the board
    // works out the inputs again and sets the pins. (A 6510
    // read-modify-write first writes the old value back.)
    if (levels) {
        const uint32_t lv = port_levels(cia);
        levels = lv != L.shown_levels;
        L.shown_levels = lv;
    }
    const bool out = levels;  // the output pins must be set
    const uint32_t in = sio_hw->gpio_in & L.in_mask;
    const uint32_t in_hi = sio_hw->gpio_hi_in & L.in_mask_hi;
    if (levels || in != L.last_in || in_hi != L.last_in_hi) {
        L.last_in = in;
        L.last_in_hi = in_hi;
        WHAT(WHAT_INPUTS | (levels ? WHAT_LEVELS : 0));
        if (L.inputs(cia, L.shown_levels, in, in_hi)) {
            image |= W_PORTS;
            WHAT(WHAT_PORTS);
        }
    }
    if (!fell) {
        (void)take_fall();
    }
    if (irq_chg_due) {
        set_irq(irq, L.irq_pp);
    }
    write_image(cia, image);
    // Ready: the read driver may drive the next cycle's byte now.
    set_ready(pio, true);
    const uint32_t t_ready = DWT_CYCCNT;

    // Off the critical path: ~PC, low in the cycle after a port B access;
    // the output pins (the port B timer outputs also go back in the cycle
    // after), then the counters.
    if (cia->pc != L.pc_shown) {
        L.pc_shown = cia->pc;
        if (L.pc_shown) {
            sio_hw->gpio_oe_set = L.pc_mask;
        } else {
            sio_hw->gpio_oe_clr = L.pc_mask;
        }
    }
    if (out) {
        WHAT(WHAT_OUTPUTS);
        L.outputs(L.shown_levels);
    }
    irq_early(cia, pio);
    L.pulse_prev = pulse;
    const uint32_t dr = t_ready - t_start;
    if (dr > L.acc.ready_max) {
        L.acc.ready_max = dr;
    }
#if CIA_BUS_KINDS || CIA_BUS_LATE
    const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
    count_kind(kind, dr, dt);
#endif
    NOTE(kind, late, s, dr, irq_chg, dt);
    TRACE(kind, s, t_ready);
    if (L.request && kind == K_IDLE) {
        take_request();
    }
    return cia->quiet && !pulse;
}

// Timer passes: the cycles in which a timer underflows, and those right
// after it (the reload, timer B counting timer A), until the model is quiet
// again for at least a cycle. Each is cia_clock_full() for a state that was
// quiet before the underflow, so that each timer is steady or counts PHI2
// with its pipeline full, with any read, TOD or ~FLAG edge and change on the
// input pins. The counters, their step and what follows an underflow stay in
// registers from pass to pass; on return the model holds the whole state.
//
// Takes the cycle of sample s and the ones after it. Returns T_DONE if the
// next cycle is for another pass to begin, else T_SLOW with that cycle's
// sample and start in L.s and L.t_start: one that is not for these passes
// (a control register write, a CNT edge, ~RESET, the serial port, a latch of
// 0, a control register's pipeline), which the slow pass takes.
#define AFTER_A 1u        // timer A underflowed in the last cycle
#define AFTER_B 2u        // timer B did
#define AFTER_COUNT_B 4u  // timer B counts an underflow of timer A now
enum { T_DONE, T_SLOW };
static unsigned __attribute__((noinline)) __not_in_flash_func(timer_pass)(uint32_t s, uint32_t prev, uint32_t t_start,
                                                                          uint32_t w1) {
    cia_t *const cia = L.cia;
    pio_hw_t *const pio = pio0;
    uint32_t ca = w1 & 0xFFFFu, cb = w1 >> 16;
    uint32_t da = cia->quiet_dec_a, db = cia->quiet_dec_b;
    uint32_t after = 0, q = 0;
    unsigned result = T_SLOW;
    bool move = true;
    if (cia->quiet_pipes || cia->quiet_loop) {
        goto leave;
    }
    for (;;) {
        const uint32_t cra = cia->ta.cr, crb = cia->tb.cr;
        uint32_t next = 0;
        if (after) {
            if (((after & AFTER_A) && (!cia->ta.latch || ((crb & 0x41u) == 0x41u && !cb))) ||
                ((after & AFTER_B) && !cia->tb.latch)) {
                break;
            }
        }
        if (da && ca == 1 && !(after & AFTER_A)) {
            next = AFTER_A;
            if (cra & 0x40u) {
                break;  // the serial port shifts
            }
        }
        if (db && cb == 1 && !(after & AFTER_B)) {
            next |= AFTER_B;
        }
        if ((s ^ prev) & (CIA_S_RESET | CIA_S_CNT)) {
            break;
        }
        // A write: not of a control register, of SDR in output mode, of a
        // stopped timer's latch (it loads the counter) or of one the reload
        // in this cycle takes (it may be 0).
        const bool write = !(s & (CIA_S_CS | CIA_S_RW));
        if (write) {
            uint32_t ok = (1u << CIA_PRA) | (1u << CIA_PRB) | (1u << CIA_DDRA) | (1u << CIA_DDRB) | (1u << CIA_TOD10) |
                          (1u << CIA_TODSEC) | (1u << CIA_TODMIN) | (1u << CIA_TODHR) | (1u << CIA_ICR);
            if (!(after & (AFTER_A | AFTER_B))) {
                ok |= (1u << CIA_TALO) | (1u << CIA_TBLO) | ((cra & 1u) << CIA_TAHI) | ((crb & 1u) << CIA_TBHI);
            }
            if (!(cra & 0x40u)) {
                ok |= 1u << CIA_SDR;
            }
            if (!((ok >> cia_s_reg(s)) & 1u)) {
                break;
            }
        }

        // The read, the TOD and ~FLAG edges.
        const bool irq = cia->irq_prev;
        const bool irq_chg = irq != L.irq_shown;
        unsigned image = 0;
        bool levels = false;
        if (write) {
            const uint32_t d = take_fall() & CIA_S_D;
            if (irq_chg) {
                L.irq_shown = irq;
                set_irq(irq, L.irq_pp);
            }
            const unsigned reg = cia_s_reg(s);
            cia_write(cia, reg, (uint8_t)d);
            image = W_PORTS | W_TOD;
            levels = reg <= CIA_DDRB;
            COUNT(L.acc.writes++);
        } else if (!(s & CIA_S_CS)) {
            const unsigned reg = cia_s_reg(s);
            if ((READ_EFFECTS >> reg) & 1u) {
                cia_read_effects(cia, reg);
                image = W_TOD;
            }
            COUNT(L.acc.reads++);
        }
        if (tod_pending(s, prev)) {
            image |= tod_edge(cia, s, prev);
        }
        uint32_t icr = cia->icr;
        if ((s ^ prev) & CIA_S_FLAG) {
            const bool flag = s & CIA_S_FLAG;
            if (!flag) {
                icr |= CIA_INT_FLAG;
            }
            cia->flag_in = flag;
            cia->flag_prev = flag;
        }

        // Timer A.
        if (after & AFTER_A) {
            ca = cia->ta.latch;
            const uint32_t one = (cra & 0x08u) ? CIA_P_ONESHOT0 : 0;
            cia->ta.underflow = false;
            da = cra & 1u;
            cia->ta.pipe = (uint8_t)(da ? CIA_P_COUNT2 | CIA_P_COUNT3 | one : one);
            cia->ta_underflow_prev = false;
        } else if (next & AFTER_A) {
            ca = cia->ta.latch;
            cia->ta.underflow = true;
            cia->ta.toggle = !cia->ta.toggle;
            if (cra & 0x08u) {
                cia->ta.cr = (uint8_t)(cra & ~1u);
                cia->ta.pipe = CIA_P_RELOAD | CIA_P_ONESHOT0;
            } else {
                cia->ta.pipe = CIA_P_RELOAD | CIA_P_COUNT2;
            }
            icr |= CIA_INT_TA;
            cia->ta_underflow_prev = true;
        } else {
            ca -= da;
        }
        // Timer B.
        if (after & AFTER_B) {
            cb = cia->tb.latch;
            const uint32_t one = (crb & 0x08u) ? CIA_P_ONESHOT0 : 0;
            cia->tb.underflow = false;
            db = crb & 1u;
            cia->tb.pipe = (uint8_t)(db ? CIA_P_COUNT2 | CIA_P_COUNT3 | one : one);
        } else if (next & AFTER_B) {
            cb = cia->tb.latch;
            cia->tb.underflow = true;
            cia->tb.toggle = !cia->tb.toggle;
            if (crb & 0x08u) {
                cia->tb.cr = (uint8_t)(crb & ~1u);
                cia->tb.pipe = CIA_P_RELOAD | CIA_P_ONESHOT0;
            } else {
                cia->tb.pipe = CIA_P_RELOAD | CIA_P_COUNT2;
            }
            icr |= CIA_INT_TB;
        } else {
            cb -= db;
            // Timer B counts timer A's underflows (while CNT is high): one
            // is in its pipeline in the cycle after it, then counted.
            if ((after & (AFTER_A | AFTER_COUNT_B)) && (crb & 0x41u) == 0x41u) {
                uint32_t pipe = (crb & 0x08u) ? CIA_P_ONESHOT0 : 0;
                if (after & AFTER_COUNT_B) {
                    cb--;
                }
                if ((after & AFTER_A) && (!(crb & 0x20u) || (s & CIA_S_CNT))) {
                    pipe |= CIA_P_COUNT3;
                    next |= AFTER_COUNT_B;
                }
                cia->tb.pipe = (uint8_t)pipe;
            }
        }

        // The interrupt output and ~PC, as in cia_clock_full().
        bool out = cia->irq_out || cia->irq_pipe == 1;
        uint32_t ip = 0;
        if (!out && (icr & cia->imr)) {
            if (cia->model == CIA_MODEL_8521) {
                out = true;
            } else {
                ip = 1;
            }
        }
        cia->icr = (uint8_t)icr;
        cia->irq_pipe = (uint8_t)ip;
        cia->irq_out = out;
        cia->irq_prev = out;
        cia->irq_pin = irq;
        const bool pc = cia->pc_next;
        cia->pc = pc;
        cia->pc_next = false;

        // PB6, PB7: a timer output may change in the cycle of an underflow
        // and in the one after it.
        bool out_pins = false;
        const uint32_t touched = next | after;
        if (levels || ((touched & AFTER_A) && (cra & 0x02u)) || ((touched & AFTER_B) && (crb & 0x02u))) {
            const uint32_t lv = port_levels(cia);
            out_pins = lv != L.shown_levels;
            L.shown_levels = lv;
        }
        const uint32_t in = sio_hw->gpio_in & L.in_mask;
        const uint32_t in_hi = sio_hw->gpio_hi_in & L.in_mask_hi;
        if (out_pins || in != L.last_in || in_hi != L.last_in_hi) {
            L.last_in = in;
            L.last_in_hi = in_hi;
            if (L.inputs(cia, L.shown_levels, in, in_hi)) {
                image |= W_PORTS;
            }
        }
        const uint32_t w3 = image_word(cia, 3);
        if (!write) {
            (void)take_fall();
            if (irq_chg) {
                L.irq_shown = irq;
                set_irq(irq, L.irq_pp);
            }
        }
        w1 = ca | (cb << 16);
        pio->rxf_putget[SM_READ][1] = w1;
        pio->rxf_putget[SM_READ][3] = w3;
        if (image & (W_PORTS | W_TOD)) {
            put_word(pio->rxf_putget[SM_READ], 0, image_word(cia, 0));
            put_word(pio->rxf_putget[SM_READ], 2, image_word(cia, 2));
        }
        set_ready(pio, true);
        const uint32_t t_ready = DWT_CYCCNT;
        shown[3] = w3;
        if (pc != L.pc_shown) {
            L.pc_shown = pc;
            if (pc) {
                sio_hw->gpio_oe_set = L.pc_mask;
            } else {
                sio_hw->gpio_oe_clr = L.pc_mask;
            }
        }
        if (out_pins) {
            L.outputs(L.shown_levels);
        }
        if (out != irq) {
            irq_early(cia, pio);
        }
        L.acc.passes++;
        const uint32_t dr = t_ready - t_start;
        if (dr > L.acc.ready_max) {
            L.acc.ready_max = dr;
        }
#if CIA_BUS_KINDS
        count_kind(K_TIMER, dr, DWT_CYCCNT - t_start);
#endif
        TRACE(K_TIMER, s, t_ready);
        prev = s;
        after = next;
        if (!next) {
            q = 0xFFFF;
            if (da) {
                q = ca - 1u;
            }
            if (db && cb - 1u < q) {
                q = cb - 1u;
            }
            if (q) {
                move = ip || pc || irq != out;
                result = T_DONE;
                break;
            }
        }
        // The next cycle.
        if (pio->fstat & EMPTY_RISE) {
            while (pio->fstat & EMPTY_RISE) {
            }
        } else {
            L.acc.lagging++;
        }
        s = pio->rxf[SM_RISE];
        t_start = DWT_CYCCNT;
    }
leave:
    // The model takes the state back.
    cia->ta.counter = (uint16_t)ca;
    cia->tb.counter = (uint16_t)cb;
    cia->quiet = (uint16_t)q;
    cia->quiet_dec_a = (uint8_t)da;
    cia->quiet_dec_b = (uint8_t)db;
    shown[1] = w1;
    L.move = move;
    L.prev = prev;
    L.s = s;
    L.t_start = t_start;
    // The slow pass sets PB6 and PB7 back after an underflow.
    L.pulse_prev = ((after & AFTER_A) && (cia->ta.cr & 0x02u)) || ((after & AFTER_B) && (cia->tb.cr & 0x02u));
    return result;
}

// The model cycle of a stretch or write pass in which the interrupt output,
// ~PC, a timer pipeline or a timer's loop move: cia_clock_quiet(), less what
// the pass has checked (quiet cycles left, no ~FLAG or CNT edge,
// pipes_ok()). The counters (w1), their step (dec) and the quiet cycles left
// (q) are the pass's. Returns whether ICR changed; *move, whether they still
// move.
static inline __attribute__((always_inline)) bool move_step(cia_t *cia, uint32_t *w1, uint32_t *dec, uint32_t *q,
                                                             bool *move, bool flag_start) {
    (*q)--;
    *w1 -= *dec;
    uint8_t qp = cia->quiet_pipes;
    if (qp) {
        // The model's counters and quiet count stay behind: the loop
        // stores them before it hands the model on.
        cia_quiet_pipes_w(cia, w1, q);
        *dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
        qp = cia->quiet_pipes;
    }
    const uint8_t icr0 = cia->icr;
    const bool start = (cia->quiet_loop && cia_quiet_loop(cia)) || flag_start;
    const bool out0 = cia->irq_out;
    bool out = out0;
    const uint8_t ip = cia->irq_pipe;
    cia->irq_pin = cia->irq_prev;
    if (ip == 1) {
        out = true;
        cia->irq_out = true;
        cia->irq_pipe = 0;
    } else if (start || ip) {
        if (cia->model == CIA_MODEL_8521) {
            out = true;
            cia->irq_out = true;
            cia->irq_pipe = 0;
        } else {
            cia->irq_pipe = 1;
        }
    }
    cia->irq_prev = out;
    const bool pc = cia->pc_next;
    cia->pc = pc;
    cia->pc_next = false;
    *move = cia->irq_pipe || qp || cia->quiet_loop || pc || cia->irq_pin != out;
    return out != out0 || cia->icr != icr0;
}

void __not_in_flash_func(cia_bus_run)(cia_t *cia, const cia_board_t *board) {
    (void)save_and_disable_interrupts();
    DEMCR |= 1u << 24;  // TRCENA
    DWT_CTRL |= 1u;     // CYCCNTENA
    pio_hw_t *const pio = pio0;
    io_rw_32 *const rx = pio->rxf_putget[SM_READ];

    memset(&L, 0, sizeof(L));
    L.cia = cia;
    L.inputs = board->inputs;
    L.outputs = board->outputs;
    L.in_mask = board->in_mask;
    L.in_mask_hi = board->in_mask_hi;
    L.pc_mask = board->pc_mask;
    L.tod_seen = cia_bus_tod_edges;
    L.pulse_prev = true;
    L.irq_pp = cia_bus_irq_push_pull;
    L.tod_pin = cia_bus_tod_pin;
    L.shown_levels = port_levels(cia);
    sio_hw->gpio_oe_clr = L.pc_mask;
    L.outputs(L.shown_levels);
    L.last_in = sio_hw->gpio_in & L.in_mask;
    L.last_in_hi = sio_hw->gpio_hi_in & L.in_mask_hi;
    L.inputs(cia, L.shown_levels, L.last_in, L.last_in_hi);
    for (unsigned i = 0; i < 4; i++) {
        shown[i] = image_word(cia, i);  // all four, whatever the PIO held
        rx[i] = shown[i];
    }
    set_irq(false, L.irq_pp);
    pio->irq = 1u << CIA_PIO_IRQ_MISSED;  // from before the loop
    pio->irq_force = 1u << CIA_PIO_IRQ_READY;
    resync();
    pio->fdebug = STALL;

    bool (*const inputs)(cia_t *, uint32_t, uint32_t, uint32_t) = board->inputs;
    const uint32_t in_mask = board->in_mask, in_mask_hi = board->in_mask_hi;
    // Stretch and medium passes (fast): the counters (st_w1) and the quiet
    // cycles left (st_q) are here, not in the model; the counters' step per
    // cycle; the interrupt output or ~PC moving (a medium pass next); the
    // last sample and the pins inputs() last had (as in L).
    bool fast = false;
    uint32_t st_w1 = 0, st_dec = 0, st_q = 0;
    bool move = true;
    uint32_t prev = 0, in_lo = 0, in_hi = 0;
    // A rise a stretch pass took but left to the next pass (catching up).
    bool pending = false;
    uint32_t pend_s = 0;

    for (;;) {
        // A cycle begins for the loop when PHI2 rises: the access is known.
        // A rise already waiting: the last pass ended after it.
        uint32_t s;
        bool late;
        if (pending) {
            pending = false;
            s = pend_s;
            late = true;
            L.acc.lagging++;
        } else {
            late = !(pio->fstat & EMPTY_RISE);
            if (late) {
                L.acc.lagging++;
            } else {
                while (pio->fstat & EMPTY_RISE) {
                }
            }
            s = pio->rxf[SM_RISE];
        }
        // A write: a slow pass, which takes the data from the fall.
        const bool wr = !(s & (CIA_S_CS | CIA_S_RW));
        const uint32_t t_start = DWT_CYCCNT;
#if CIA_BUS_KINDS
        fall_wait = 0;
#endif

        bool wrote = false;
        if (fast && wr && st_q) {
            const uint32_t chg = (s ^ prev) & STRETCH_WATCH;
            const uint32_t in = sio_hw->gpio_in & in_mask;
            const uint32_t in2 = sio_hw->gpio_hi_in & in_mask_hi;
            if (!(!(chg & ~(CIA_S_FLAG | CIA_S_TOD_BENCH)) && (!move || pipes_ok(cia, st_w1)))) {
                goto leave;
            }
            // Write pass: a write in a quiet cycle that keeps it quiet, with
            // a TOD or ~FLAG edge, the input pins. Else the slow pass takes
            // it on from the write (and the TOD edge).
            const unsigned reg = cia_s_reg(s);
            const bool irq_chg = cia->irq_prev != L.irq_shown;
            L.irq_shown = cia->irq_prev;
            cia->ta.counter = (uint16_t)st_w1;
            cia->tb.counter = (uint16_t)(st_w1 >> 16);
            cia->quiet = (uint16_t)st_q;
            shown[1] = st_w1;
            const uint32_t d = take_fall() & CIA_S_D;
            if (irq_chg) {
                set_irq(L.irq_shown, L.irq_pp);
            }
            s = (s & ~CIA_S_D) | d;
            COUNT(L.acc.writes++);
            const bool noop = cia_write_noop(cia, reg, (uint8_t)d);
            // The port levels may change: a port register, or a control
            // register write with PB6/PB7 as timer output before or after.
            bool levels = false;
            if (!noop) {
                if ((WRITE_OUTPUTS >> reg) & 1u) {
                    levels = reg < CIA_CRA || ((d | (reg == CIA_CRA ? cia->ta.cr : cia->tb.cr)) & 0x02u);  // PBON
                }
                cia_write(cia, reg, (uint8_t)d);
            }
            unsigned image = tod_edge(cia, s, prev);  // the alarm ends the quiet cycles
            if (!noop || image) {
                st_w1 = (uint32_t)cia->ta.counter | ((uint32_t)cia->tb.counter << 16);
                if (!cia->quiet || !pipes_ok(cia, st_w1)) {
                    L.prev = s;  // the TOD edge is taken: its image word too
                    if (image & W_TOD) {
                        put_word(rx, 2, image_word(cia, 2));
                    }
                    fast = false;
                    wrote = true;
                    goto slow;
                }
                st_dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
                st_q = cia->quiet;
                if (!noop) {
                    image |= (1u << (reg >> 2)) | ((reg >> 2) == 2 ? W_CTRL : 0);
                }
                // What a write can set moving: a timer pipeline, ~PC, the
                // interrupt (ICR).
                move = move || cia->quiet_pipes || cia->pc_next || cia->irq_pipe;
            }
            bool start = false;
            if (chg & CIA_S_FLAG) {
                cia->flag_in = s & CIA_S_FLAG;
                start = cia_flag_edge(cia);
                image |= W_CTRL;
                move = move || start;
            }
            if (move) {
                if (move_step(cia, &st_w1, &st_dec, &st_q, &move, start)) {
                    image |= W_CTRL;
                }
            } else {
                st_q--;
                st_w1 -= st_dec;
            }
            bool out = false;
            if (levels) {
                const uint32_t lv = port_levels(cia);
                if (lv != L.shown_levels) {
                    L.shown_levels = lv;
                    out = true;
                }
            }
            if (out || in != in_lo || in2 != in_hi) {
                in_lo = in;
                in_hi = in2;
                L.last_in = in;
                L.last_in_hi = in2;
                if (inputs(cia, L.shown_levels, in, in2)) {
                    image |= W_PORTS;
                }
            }
            rx[1] = st_w1;
            if (image & W_PORTS) {
                put_word(rx, 0, image_word(cia, 0));
            }
            if (image & W_TOD) {
                put_word(rx, 2, image_word(cia, 2));
            }
            if (image & W_CTRL) {
                put_word(rx, 3, image_word(cia, 3));
            }
            set_ready(pio, true);
            const uint32_t t_ready = DWT_CYCCNT;
            if (cia->pc != L.pc_shown) {
                L.pc_shown = cia->pc;
                if (L.pc_shown) {
                    sio_hw->gpio_oe_set = L.pc_mask;
                } else {
                    sio_hw->gpio_oe_clr = L.pc_mask;
                }
            }
            if (out) {
                L.outputs(L.shown_levels);
            }
            irq_early(cia, pio);
            prev = s;
            L.acc.passes++;
            const uint32_t dr = t_ready - t_start;
            if (dr > L.acc.ready_max) {
                L.acc.ready_max = dr;
            }
#if CIA_BUS_KINDS || CIA_BUS_LATE
            const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
            L.acc.quiet++;
            count_kind(K_LEAN_WRITE, dr, dt);
#endif
#if CIA_BUS_LATE
            unsigned what = L.what_next;
            L.what_next = 0;
#endif
            NOTE(K_LEAN_WRITE, late, s, dr, irq_chg, dt);
            TRACE(K_LEAN_WRITE, s, t_ready);
            continue;
        }
        if (fast) {
            if (__builtin_expect(!st_q, 0)) {
                // A timer underflows.
                const unsigned r = timer_pass(s, prev, t_start, st_w1);
                prev = L.prev;
                if (r == T_SLOW) {
                    fast = false;
                    s = L.s;
                    if (slow_pass(s, L.t_start, true, false, false)) {
                        goto resume;
                    }
                    continue;
                }
                st_w1 = shown[1];
                st_dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
                st_q = cia->quiet;
                move = L.move;
                in_lo = L.last_in;
                in_hi = L.last_in_hi;
                continue;
            }
            const uint32_t chg = (s ^ prev) & STRETCH_WATCH;
            const uint32_t in = sio_hw->gpio_in & in_mask;
            const uint32_t in2 = sio_hw->gpio_hi_in & in_mask_hi;
            if (__builtin_expect(!(chg & ~CIA_S_FLAG) && st_q && stretch_access_ok(s) &&
                                     (L.tod_pin || cia_bus_tod_edges == L.tod_seen) && (!move || pipes_ok(cia, st_w1)),
                                 1)) {
                // Stretch pass, also with a ~FLAG edge. Behind (the next
                // cycle's rise and fall are in already, so this pass's image
                // comes too late for its read), it takes that cycle too if
                // it is a stretch one; else that rise is left to the next
                // pass. The input pins are taken once, at the end.
                bool ctrl = false;
                uint32_t edge = chg;
                for (;;) {
                    bool chg_irq = false, start = false;
                    if (__builtin_expect(edge != 0, 0)) {
                        cia->flag_in = s & CIA_S_FLAG;
                        start = cia_flag_edge(cia);
                        ctrl = true;
                        move = move || start;
                    }
                    if (__builtin_expect(move, 0)) {
                        // The model's interrupt output, ~PC, timer
                        // pipelines and loops move. ~IRQ in the next cycle
                        // is bit 7 as it was at the end of the last one,
                        // driven after the fall.
                        chg_irq = cia->irq_prev != L.irq_shown;
                        L.irq_shown = cia->irq_prev;
                        if (move_step(cia, &st_w1, &st_dec, &st_q, &move, start)) {
                            ctrl = true;
                        }
                        (void)take_fall();
                        if (chg_irq) {
                            set_irq(L.irq_shown, L.irq_pp);
                        }
                        if (cia->pc != L.pc_shown) {
                            L.pc_shown = cia->pc;
                            if (L.pc_shown) {
                                sio_hw->gpio_oe_set = L.pc_mask;
                            } else {
                                sio_hw->gpio_oe_clr = L.pc_mask;
                            }
                        }
                    } else {
                        st_q--;
                        st_w1 -= st_dec;
                        (void)take_fall();
                    }
                    if (pio->fstat & (EMPTY_RISE | EMPTY_CYCLE)) {
                        break;
                    }
                    const uint32_t s2 = pio->rxf[SM_RISE];
                    edge = (s2 ^ s) & STRETCH_WATCH;
                    if ((edge & ~CIA_S_FLAG) || !st_q || !stretch_access_ok(s2) ||
                        (!L.tod_pin && cia_bus_tod_edges != L.tod_seen) || (move && !pipes_ok(cia, st_w1))) {
                        pending = true;
                        pend_s = s2;
                        break;
                    }
                    s = s2;
                    L.acc.passes++;
                    L.acc.lagging++;
                    COUNT(L.acc.quiet++);
                }
                bool ports = false;
                {
                    const uint32_t in3 = sio_hw->gpio_in & in_mask;
                    const uint32_t in4 = sio_hw->gpio_hi_in & in_mask_hi;
                    if (__builtin_expect(in3 != in_lo || in4 != in_hi, 0)) {
                        in_lo = in3;
                        in_hi = in4;
                        L.last_in = in3;
                        L.last_in_hi = in4;
                        ports = inputs(cia, L.shown_levels, in3, in4);
                    }
                }
                prev = s;
                rx[1] = st_w1;
                if (ports) {
                    put_word(rx, 0, image_word(cia, 0));
                }
                if (ctrl) {
                    put_word(rx, 3, image_word(cia, 3));
                }
                set_ready(pio, late);
                TRACE(K_STRETCH, s, DWT_CYCCNT);
                L.acc.passes++;
#if CIA_BUS_KINDS || CIA_BUS_LATE
                const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
                L.acc.reads += !(s & CIA_S_CS);
                L.acc.quiet++;
                count_kind(K_STRETCH, dt, dt);
#endif
#if CIA_BUS_LATE
                unsigned what = L.what_next;
                L.what_next = 0;
                NOTE(K_STRETCH, late, s, dt, false, dt);
#endif
                if (__builtin_expect(L.request, 0)) {
                    take_request();
                }
                continue;
            }
            const bool sel = !(s & CIA_S_CS);
            const unsigned reg = cia_s_reg(s);
            if (!(chg & (CIA_S_RESET | CIA_S_CNT)) && st_q && !move && (!sel || (s & CIA_S_RW)) &&
                !(sel && (reg == CIA_PRB || (reg == CIA_ICR && (cia->irq_out || tod_pending(s, prev))))) &&
                !((chg & CIA_S_FLAG) && !(s & CIA_S_FLAG) && (cia->imr & CIA_INT_FLAG) && !cia->irq_out)) {
                // Event pass: a stretch pass that also takes what changes
                // nothing but the image (and the model's TOD and ICR): a read
                // of ICR with no interrupt and no TOD edge (it clears the
                // sources that wait, the alarm too),
                // of TOD 10ths or hours (the latch), a ~FLAG edge that starts
                // no interrupt, a TOD edge, the input pins.
#if CIA_BUS_LATE
                unsigned what = L.what_next;
                L.what_next = 0;
#endif
                unsigned image = 0;
                if (sel) {
                    if (reg == CIA_ICR) {
                        if (cia->icr) {
                            cia->icr = 0;
                            image = W_CTRL;
                        }
                    } else if (reg == CIA_TOD10) {
                        if (cia->tod_latched) {
                            cia->tod_latched = false;
                            image = W_TOD;
                        }
                    } else if (reg == CIA_TODHR) {
                        cia_read_effects(cia, CIA_TODHR);  // the latch holds what the image shows
                    }
                    COUNT(L.acc.reads++);
                }
                if (chg & CIA_S_FLAG) {
                    WHAT(WHAT_FLAG);
                    cia->flag_in = s & CIA_S_FLAG;
                    (void)cia_flag_quiet(cia);  // starts no interrupt (checked above)
                    image |= W_CTRL;
                }
                const unsigned tod = tod_edge(cia, s, prev);
                if (tod) {
                    WHAT(WHAT_TOD);
                    if (tod & W_CTRL) {
                        // The alarm (ICR bit 2, which may start the
                        // interrupt): on in a slow pass, which takes the
                        // read's side effects again (they do nothing the
                        // second time: an ICR read with a TOD edge is not
                        // an event pass) but not the TOD edge (taken:
                        // L.prev, L.tod_seen).
                        st_q = 0;
                        prev = s;
                        L.image_next = image | tod;
                        goto leave;
                    }
                    image |= tod;
                }
                if (in != in_lo || in2 != in_hi) {
                    in_lo = in;
                    in_hi = in2;
                    L.last_in = in;
                    L.last_in_hi = in2;
                    WHAT(WHAT_INPUTS);
                    if (inputs(cia, L.shown_levels, in, in2)) {
                        image |= W_PORTS;
                        WHAT(WHAT_PORTS);
                    }
                }
                st_q--;
                st_w1 -= st_dec;
                (void)take_fall();
                rx[1] = st_w1;
                if (image & W_PORTS) {
                    put_word(rx, 0, image_word(cia, 0));
                }
                if (image & W_TOD) {
                    put_word(rx, 2, image_word(cia, 2));
                }
                if (image & W_CTRL) {
                    put_word(rx, 3, image_word(cia, 3));
                }
                set_ready(pio, late);
                const uint32_t t_ready = DWT_CYCCNT;
                prev = s;
                L.acc.passes++;
                const uint32_t dr = t_ready - t_start;
                if (dr > L.acc.ready_max) {
                    L.acc.ready_max = dr;
                }
#if CIA_BUS_KINDS || CIA_BUS_LATE
                const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
                L.acc.quiet++;
                count_kind(K_EVENT, dr, dt);
#endif
                NOTE(K_EVENT, late, s, dr, false, dt);
                TRACE(K_EVENT, s, t_ready);
                continue;
            }
            if (!(chg & (CIA_S_RESET | CIA_S_CNT)) && st_q && (s & (CIA_S_CS | CIA_S_RW)) && pipes_ok(cia, st_w1)) {
                // Medium pass: a quiet model cycle, no write.
#if CIA_BUS_LATE
                unsigned what = L.what_next;
                L.what_next = 0;
#endif
                // ~IRQ in the next cycle, as in slow_pass().
                const bool irq = cia->irq_prev;
                const bool irq_chg = irq != L.irq_shown;
                bool irq_chg_due = false;
                if (irq_chg) {
                    L.irq_shown = irq;
                    if (!(pio->fstat & EMPTY_CYCLE)) {
                        set_irq(irq, L.irq_pp);
                    } else {
                        irq_chg_due = true;
                    }
                }
                cia->flag_in = s & CIA_S_FLAG;
                unsigned image = 0;
                if (!(s & CIA_S_CS)) {
                    const unsigned reg = cia_s_reg(s);
                    cia_read_effects(cia, reg);
                    image = reg == CIA_ICR ? W_CTRL : (reg == CIA_TOD10 || reg == CIA_TODHR) ? W_TOD : 0;
                    COUNT(L.acc.reads++);
                }
                const unsigned tod = tod_edge(cia, s, prev);
                if (tod) {
                    WHAT(WHAT_TOD);
                    image |= tod;
                }
                if (!(s & CIA_S_FLAG) && cia->flag_prev) {
                    image |= W_CTRL;
                    WHAT(WHAT_FLAG);
                }
                if (cia->irq_pipe) {
                    image |= W_CTRL;
                }
                cia->ta.counter = (uint16_t)st_w1;
                cia->tb.counter = (uint16_t)(st_w1 >> 16);
                cia->quiet = (uint16_t)st_q;
                if (!cia_clock_quiet(cia)) {
                    // The TOD alarm ended the quiet cycles. The timers are
                    // still at least 2 away from an underflow, so the full
                    // cycle changes no port output.
                    cia_clock_full(cia);
                    image |= W_CTRL;
                }
                // A timer whose pipeline moved may count now.
                st_dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
                COUNT(L.acc.quiet++);
                st_w1 = (uint32_t)cia->ta.counter | ((uint32_t)cia->tb.counter << 16);
                st_q = cia->quiet;
                if (in != in_lo || in2 != in_hi) {
                    in_lo = in;
                    in_hi = in2;
                    L.last_in = in;
                    L.last_in_hi = in2;
                    WHAT(WHAT_INPUTS);
                    if (inputs(cia, L.shown_levels, in, in2)) {
                        image |= W_PORTS;
                        WHAT(WHAT_PORTS);
                    }
                }
                (void)take_fall();
                if (irq_chg_due) {
                    set_irq(irq, L.irq_pp);
                }
                rx[1] = st_w1;
                if (image & W_PORTS) {
                    put_word(rx, 0, image_word(cia, 0));
                }
                if (image & W_TOD) {
                    put_word(rx, 2, image_word(cia, 2));
                }
                if (image & W_CTRL) {
                    put_word(rx, 3, image_word(cia, 3));
                }
                set_ready(pio, true);
                const uint32_t t_ready = DWT_CYCCNT;
                if (cia->pc != L.pc_shown) {
                    L.pc_shown = cia->pc;
                    if (L.pc_shown) {
                        sio_hw->gpio_oe_set = L.pc_mask;
                    } else {
                        sio_hw->gpio_oe_clr = L.pc_mask;
                    }
                }
                irq_early(cia, pio);
                move = moving(cia);
                prev = s;
                L.acc.passes++;
                const uint32_t dr = t_ready - t_start;
                if (dr > L.acc.ready_max) {
                    L.acc.ready_max = dr;
                }
#if CIA_BUS_KINDS || CIA_BUS_LATE
                const uint32_t dt = DWT_CYCCNT - t_start;
#endif
#if CIA_BUS_KINDS
                count_kind(K_MEDIUM, dr, dt);
#endif
                NOTE(K_MEDIUM, late, s, dr, irq_chg, dt);
                TRACE(K_MEDIUM, s, t_ready);
                continue;
            }
        leave:
            // The stretch ends: the model takes the counters back.
            cia->ta.counter = (uint16_t)st_w1;
            cia->tb.counter = (uint16_t)(st_w1 >> 16);
            cia->quiet = (uint16_t)st_q;
            shown[1] = st_w1;
            L.prev = prev;
            fast = false;
        }

    slow:
        if (slow_pass(s, t_start, late, wrote, wrote)) {
        resume:
            fast = true;
            st_w1 = shown[1];
            st_dec = cia->quiet_dec_a | ((uint32_t)cia->quiet_dec_b << 16);
            st_q = cia->quiet;
            move = moving(cia);
            prev = s;
            in_lo = L.last_in;
            in_hi = L.last_in_hi;
        }
    }
}

#endif
