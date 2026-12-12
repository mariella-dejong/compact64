// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Cycle-exact model of the MOS 6526 CIA, see cia6526.h.
//
// Timers. Each timer has a small delay pipeline, as in the chip, after the
// cycle analysis in Wolfgang Lorenz's C64 test suite (Test_Suite_2_15.txt,
// programs CIA1TB123, CIA1TAB, FLIPOS, LOADTH, CNTO2):
//   - START, with PHI2 as the input, reaches the counter two cycles later
//     (COUNT2, then COUNT3); the counter decrements in a cycle in which
//     COUNT3 is set. A CNT edge or a timer A underflow sets COUNT3 directly.
//   - A force load (CR bit 4) loads the latch into the counter at the end of
//     the cycle after the write (FLOAD, then LOAD1). A write to the latch high
//     byte of a stopped timer loads at the end of the same cycle.
//   - Timer B counts an underflow of timer A one cycle after it (CIA1TAB).
//   - At an underflow the counter is reloaded, and the cycle after a load
//     does not count, so a timer with latch N underflows every N + 1 cycles.
//     The reload lasts into that next cycle: a latch written then is still
//     taken (CIA1TA, CIA2TA).
//   - One-shot mode stops the timer at an underflow if the one-shot bit is
//     set in this or the previous cycle.

#include "cia6526.h"

#include <string.h>

// CIA_FAST_PATHS 0 builds the model without its fast paths (quiet cycles
// and the usual timer cases), as the reference for tools/cia/test/quiet.c.
#ifndef CIA_FAST_PATHS
#define CIA_FAST_PATHS 1
#endif

// On the RP2350 the model runs in the bus loop, once per cycle, so it has to
// run from SRAM; on the host this does nothing.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)
#include "pico.h"
#pragma GCC optimize("O3")
#define CIA_FN(name) __not_in_flash_func(name)
#else
#define CIA_FN(name) name
#endif

// Control register bits.
#define CR_START 0x01
#define CR_PBON 0x02
#define CR_OUTMODE 0x04
#define CR_ONESHOT 0x08
#define CR_LOAD 0x10
#define CRA_INMODE 0x20
#define CRA_SPMODE 0x40
#define CRA_TODIN 0x80
#define CRB_INMODE 0x60
#define CRB_ALARM 0x80

// Timer pipeline bits (cia6526.h).
#define P_COUNT2 CIA_P_COUNT2
#define P_COUNT3 CIA_P_COUNT3
#define P_FLOAD CIA_P_FLOAD
#define P_LOAD1 CIA_P_LOAD1
#define P_ONESHOT0 CIA_P_ONESHOT0
#define P_RELOAD CIA_P_RELOAD

// Four TOD bytes, word aligned: one compare. __builtin_memcpy of a
// constant 4 bytes is a single load (no call into memcpy, which lives in
// flash).
static inline bool tod_equal(const uint8_t *a, const uint8_t *b) {
    uint32_t x, y;
    __builtin_memcpy(&x, a, 4);
    __builtin_memcpy(&y, b, 4);
    return x == y;
}

static void CIA_FN(timer_reset)(cia_timer_t *t) {
    t->counter = 0xFFFF;
    t->latch = 0xFFFF;
    t->cr = 0;
    t->pipe = 0;
    t->underflow = false;
    t->toggle = false;
}

void cia_init(cia_t *cia, cia_model_t model) {
    memset(cia, 0, sizeof(*cia));
    cia->model = model;
    cia_reset(cia);
}

void CIA_FN(cia_reset)(cia_t *cia) {
    const cia_model_t model = cia->model;
    memset(cia, 0, sizeof(*cia));  // padding too: tools/cia/test/quiet.c compares whole states
    cia->model = model;
    timer_reset(&cia->ta);
    timer_reset(&cia->tb);
    cia->pa_pins = 0xFF;
    cia->pb_pins = 0xFF;
    cia->tod[3] = 0x01;  // 1:00:00.0 AM
    cia->cnt_in = true;  // CNT and ~FLAG are pulled up
    cia->cnt_prev = true;
    cia->sp_in = true;
    cia->flag_in = true;
    cia->flag_prev = true;
    cia->cnt_out = true;
    cia->sp_out = true;
}

uint8_t CIA_FN(cia_pb_dir)(const cia_t *cia) {
    uint8_t d = cia->ddrb;
    if (cia->ta.cr & CR_PBON) {
        d |= 0x40;
    }
    if (cia->tb.cr & CR_PBON) {
        d |= 0x80;
    }
    return d;
}

uint8_t CIA_FN(cia_peek)(const cia_t *cia, unsigned reg) {
    switch (reg & 0xF) {
    case CIA_PRA:
        return cia->pa_pins;
    case CIA_PRB:
        return cia->pb_pins;
    case CIA_DDRA:
        return cia->ddra;
    case CIA_DDRB:
        return cia->ddrb;
    case CIA_TALO:
        return (uint8_t)cia->ta.counter;
    case CIA_TAHI:
        return (uint8_t)(cia->ta.counter >> 8);
    case CIA_TBLO:
        return (uint8_t)cia->tb.counter;
    case CIA_TBHI:
        return (uint8_t)(cia->tb.counter >> 8);
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR: {
        const unsigned i = (reg & 0xF) - CIA_TOD10;
        return cia->tod_latched ? cia->tod_latch[i] : cia->tod[i];
    }
    case CIA_SDR:
        return cia->sdr;
    case CIA_ICR:
        return (uint8_t)(cia->icr | (cia->irq_out ? 0x80 : 0));
    case CIA_CRA:
        return cia->ta.cr;
    default:
        return cia->tb.cr;
    }
}


static void CIA_FN(write_cr)(cia_timer_t *t, uint8_t value) {
    if (!(t->cr & CR_START) && (value & CR_START)) {
        t->toggle = true;  // a rising edge of START sets the PB toggle
    }
    if (value & CR_LOAD) {
        t->pipe |= P_FLOAD;
    }
    t->cr = (uint8_t)(value & ~CR_LOAD);
}

// An alarm match sets ICR bit 2. If that starts the interrupt, it does so in
// this cycle's clock, as an ICR write does (irq_pipe 2): the cycle may stay
// a quiet one.
static inline __attribute__((always_inline)) void alarm_match(cia_t *cia) {
    cia->icr |= CIA_INT_ALARM;
#if CIA_FAST_PATHS
    if (!cia->irq_out && !cia->irq_pipe && (cia->imr & CIA_INT_ALARM)) {
        cia->irq_pipe = 2;
    }
#else
    cia->quiet = 0;
#endif
}

static void CIA_FN(write_tod)(cia_t *cia, unsigned i, uint8_t value) {
    // Tenths 4 bits, seconds and minutes 7, hours 5 and PM. (No table: a
    // const table would be read from flash on the RP2350.)
    value &= i == 0 ? 0x0F : i == 3 ? 0x9F : 0x7F;
    if (cia->tb.cr & CRB_ALARM) {
        cia->alarm[i] = value;
    } else {
        if (i == 3) {
            // The 6526 inverts AM/PM when 12 is written to the hours.
            if ((value & 0x1F) == 0x12) {
                value ^= 0x80;
            }
            cia->tod_stopped = true;
        } else if (i == 0) {
            cia->tod_stopped = false;
            cia->tod_div = 0;
        }
        cia->tod[i] = value;
    }
    const bool match = tod_equal(cia->tod, cia->alarm);
    if (match && !cia->tod_match) {
        alarm_match(cia);
    }
    cia->tod_match = match;
}

// A write to the latch high byte of a stopped timer: the load at the end of
// this cycle. With nothing in the timer's pipeline, it is all the full
// cycle would do (counter from the latch, the pipeline at rest), so it is
// done now and the cycle may stay quiet.
static inline __attribute__((always_inline)) void load_stopped(cia_t *cia, cia_timer_t *t) {
#if CIA_FAST_PATHS
    if (!(t->pipe & (P_COUNT2 | P_COUNT3 | P_FLOAD | P_LOAD1 | P_RELOAD))) {
        t->counter = t->latch;
        t->pipe = (t->cr & CR_ONESHOT) ? P_ONESHOT0 : 0;
        return;
    }
#endif
    t->pipe |= P_LOAD1;
    cia->quiet = 0;
}

// Control register bits that change what the timer, or the serial port,
// does in the next cycles; the others (PBON, OUTMODE, TODIN, ALARM) only
// change outputs and TOD, which quiet cycles handle. LOAD is a strobe.
#define CR_BUSY_BITS (CR_START | CR_ONESHOT | 0x60)

static inline __attribute__((always_inline)) bool cr_keeps_quiet(uint8_t cr, uint8_t value) {
#if CIA_FAST_PATHS
    return !(value & CR_LOAD) && !((cr ^ value) & CR_BUSY_BITS);
#else
    (void)cr;
    (void)value;
    return false;
#endif
}

void CIA_FN(cia_write)(cia_t *cia, unsigned reg, uint8_t value) {
    switch (reg & 0xF) {
    case CIA_PRA:
        cia->pra = value;
        break;
    case CIA_PRB:
        cia->prb = value;
        cia->pc_next = true;
        break;
    case CIA_DDRA:
        cia->ddra = value;
        break;
    case CIA_DDRB:
        cia->ddrb = value;
        break;
    case CIA_TALO:
        cia->ta.latch = (uint16_t)((cia->ta.latch & 0xFF00) | value);
        if (cia->quiet_loop & 1u) {
            cia->quiet = 0;  // the next reload takes it
        }
        break;
    case CIA_TAHI:
        cia->ta.latch = (uint16_t)((cia->ta.latch & 0x00FF) | (value << 8));
        if (cia->quiet_loop & 1u) {
            cia->quiet = 0;
        }
        if (!(cia->ta.cr & CR_START)) {
            load_stopped(cia, &cia->ta);
        }
        break;
    case CIA_TBLO:
        cia->tb.latch = (uint16_t)((cia->tb.latch & 0xFF00) | value);
        if (cia->quiet_loop & 2u) {
            cia->quiet = 0;
        }
        break;
    case CIA_TBHI:
        cia->tb.latch = (uint16_t)((cia->tb.latch & 0x00FF) | (value << 8));
        if (cia->quiet_loop & 2u) {
            cia->quiet = 0;
        }
        if (!(cia->tb.cr & CR_START)) {
            load_stopped(cia, &cia->tb);
        }
        break;
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR:
        write_tod(cia, (reg & 0xF) - CIA_TOD10, value);
        break;
    case CIA_SDR:
        cia->sdr = value;
        if (cia->ta.cr & CRA_SPMODE) {
            cia->sdr_full = true;
            // Loaded into an empty shift register in the next full cycle;
            // a byte being shifted out takes it at its end.
            if (!CIA_FAST_PATHS || !cia->sr_count) {
                cia->quiet = 0;
            }
        }
        break;
    case CIA_ICR:
        if (value & 0x80) {
            cia->imr |= value & 0x1F;
        } else {
            cia->imr &= (uint8_t)~value;
        }
        // Only an enabled source that is pending, with bit 7 still clear,
        // starts the interrupt output: in this cycle's clock, which may stay
        // a quiet one (irq_pipe 2). One already started (irq_pipe 1) sets
        // bit 7 in it anyway.
#if CIA_FAST_PATHS
        if (!cia->irq_out && !cia->irq_pipe && (cia->icr & cia->imr)) {
            cia->irq_pipe = 2;
        }
#else
        cia->quiet = 0;
#endif
        break;
    case CIA_CRA:
        if (cia->quiet_loop) {
            cia->quiet = 0;  // a timer's loop, or what it does, may change
        } else if (!cr_keeps_quiet(cia->ta.cr, value)) {
            // Its pipeline moves in quiet cycles (cia_quiet_pipes), as long
            // as no underflow can come of it.
#if CIA_FAST_PATHS
            cia->quiet_pipes |= 1u;
            cia->quiet_dec_a = 0;  // timer_clock() counts it now
#else
            cia->quiet = 0;
#endif
        }
        if ((value ^ cia->ta.cr) & CRA_SPMODE) {
            // Switching the serial port direction ends a transfer.
            cia->sr_count = 0;
            cia->sdr_full = false;
            cia->cnt_out = true;
        }
        write_cr(&cia->ta, value);
        break;
    default:
        if (cia->quiet_loop) {
            cia->quiet = 0;
        } else if (!cr_keeps_quiet(cia->tb.cr, value)) {
#if CIA_FAST_PATHS
            cia->quiet_pipes |= 2u;
            cia->quiet_dec_b = 0;
#else
            cia->quiet = 0;
#endif
        }
        write_cr(&cia->tb, value);
        break;
    }
}

static uint8_t CIA_FN(bcd_inc)(uint8_t v) {
    v++;
    if ((v & 0x0F) == 0x0A) {
        v = (uint8_t)((v & 0xF0) + 0x10);
    }
    return v;
}

unsigned CIA_FN(cia_tod_tick)(cia_t *cia) {
    if (cia->tod_stopped) {
        return 0;
    }
    if (++cia->tod_div < ((cia->ta.cr & CRA_TODIN) ? 5 : 6)) {
        return 0;
    }
    cia->tod_div = 0;
    uint8_t *t = cia->tod;
    t[0] = (uint8_t)((t[0] + 1) & 0x0F);
    if (t[0] == 10) {
        t[0] = 0;
        t[1] = (uint8_t)(t[1] == 0x59 ? 0 : bcd_inc(t[1]));
        if (t[1] == 0) {
            t[2] = (uint8_t)(t[2] == 0x59 ? 0 : bcd_inc(t[2]));
            if (t[2] == 0) {
                const uint8_t h = t[3] & 0x1F;
                const uint8_t pm = t[3] & 0x80;
                if (h == 0x11) {
                    t[3] = (uint8_t)(0x12 | (pm ^ 0x80));
                } else if (h == 0x12) {
                    t[3] = (uint8_t)(0x01 | pm);
                } else {
                    t[3] = (uint8_t)(bcd_inc(h) | pm);
                }
            }
        }
    }
    const bool match = tod_equal(cia->tod, cia->alarm);
    unsigned changed = CIA_TOD_REGS;
    if (match && !cia->tod_match) {
        alarm_match(cia);
        changed |= CIA_TOD_ICR;
    }
    cia->tod_match = match;
    return changed;
}

// Timer steps for quiet cycles (see below): what timer_clock() found.
enum { T_BUSY = CIA_T_BUSY, T_STEADY = CIA_T_STEADY, T_COUNTING = CIA_T_COUNTING };

// One cycle of a timer. phi2: counts PHI2; step: a CNT edge or timer A
// underflow to count in this cycle. The three usual cases come first and
// give the same result as the general path: counting PHI2 at least 2 away
// from an underflow, stopped with nothing in the pipeline, and started but
// counting events with none in this cycle. Returns T_COUNTING if the timer
// is counting PHI2 and still at least 2 away from an underflow, T_STEADY if
// nothing changes in the next cycle without an event, else T_BUSY.
static inline __attribute__((always_inline)) unsigned timer_clock(cia_timer_t *t, bool phi2, bool step) {
    const uint8_t cr = t->cr;
    const uint8_t pipe = t->pipe;
    const uint8_t one = (cr & CR_ONESHOT) ? P_ONESHOT0 : 0;
#if CIA_FAST_PATHS
    if (cr & CR_START) {
        if (phi2 && pipe == (P_COUNT2 | P_COUNT3 | one) && t->counter >= 2) {
            t->underflow = false;
            return --t->counter >= 2 ? T_COUNTING : T_BUSY;
        }
        if (!phi2 && !step && pipe == one) {
            t->underflow = false;
            return T_STEADY;
        }
    } else if (!(pipe & (P_COUNT2 | P_COUNT3 | P_FLOAD | P_LOAD1 | P_RELOAD))) {
        t->pipe = one;
        t->underflow = false;
        return T_STEADY;
    }
#endif
    if ((pipe & P_COUNT3) && t->counter) {
        t->counter--;
    }
    const bool start = cr & CR_START;
    uint8_t next = one;
    if (start && phi2) {
        next |= P_COUNT2;
    }
    if ((pipe & P_COUNT2) || (start && step)) {
        next |= P_COUNT3;
    }
    if (pipe & P_FLOAD) {
        next |= P_LOAD1;
    }
    bool load = pipe & P_LOAD1;
    if (pipe & P_RELOAD) {
        // Second cycle of an underflow reload: takes a latch written in it.
        t->counter = t->latch;
    }
    t->underflow = false;
    if (t->counter == 0 && (next & P_COUNT3)) {
        t->underflow = true;
        t->toggle = !t->toggle;
        load = true;
        next |= P_RELOAD;
        if ((cr & CR_ONESHOT) || (pipe & P_ONESHOT0)) {
            t->cr = (uint8_t)(cr & ~CR_START);
            next &= (uint8_t)~P_COUNT2;
        }
    }
    if (load) {
        t->counter = t->latch;
        next &= (uint8_t)~P_COUNT3;
    }
    t->pipe = next;
    return T_BUSY;
}

#if CIA_FAST_PATHS
// What the next cycle does to a timer, judged from its state at the end of
// this one, for a timer whose step in this cycle was busy (a start, a load,
// a reload): T_COUNTING if it counts PHI2 and the next cycle takes the fast
// path of timer_clock(), T_STEADY if nothing changes without an event, else
// T_BUSY. step_next: it may count an event in the next cycle (timer B
// counting timer A's underflows).
static inline __attribute__((always_inline)) unsigned timer_next(const cia_timer_t *t, bool phi2, bool step_next) {
    const uint8_t one = (t->cr & CR_ONESHOT) ? P_ONESHOT0 : 0;
    if (t->underflow) {
        return T_BUSY;  // the next full cycle clears it
    }
    if (t->cr & CR_START) {
        if (phi2) {
            return (t->pipe == (P_COUNT2 | P_COUNT3 | one) && t->counter >= 2) ? T_COUNTING : T_BUSY;
        }
        return (!step_next && t->pipe == one) ? T_STEADY : T_BUSY;
    }
    return t->pipe == one ? T_STEADY : T_BUSY;
}
#endif

#if CIA_FAST_PATHS
// A timer that underflows in every cycle from a latch of 0, the same way
// each time (counting PHI2, continuous): the pipeline reloads 0 and counts
// again. With its output on PB6 or PB7 in toggle mode, the pin would change
// in every cycle, so not that.
static inline __attribute__((always_inline)) bool timer_loops(const cia_timer_t *t) {
    return t->underflow && (t->cr & (CR_START | CR_ONESHOT)) == CR_START && t->pipe == (P_COUNT2 | P_RELOAD) &&
           !t->counter && !t->latch && (t->cr & (CR_PBON | CR_OUTMODE)) != (CR_PBON | CR_OUTMODE);
}
#endif

// Quiet cycles. After a full cycle, the next ones are quiet while nothing
// can change but the counters of timers that count PHI2 and are at least 2
// away from an underflow: no reload, load or underflow in a pipeline, no
// in output mode no byte waiting to be loaded into an empty shift register
// (a byte being shifted out only moves at timer A underflows, which are full
// cycles). What could end that early zeroes cia->quiet: TAHI or TBHI of a
// stopped timer with a busy pipeline, SDR in output mode with an empty shift
// register, and while a timer loops on a latch of 0 (quiet_loop) writes to
// CRA, CRB and its latch. CNT edges end it in
// cia_clock_quiet(); while it lasts, an enabled source that is pending has
// started its interrupt already (irq_out or irq_pipe set), and the quiet
// path moves that pipeline on. Reads, and writes of the ports, the latches,
// TOD and ICR, keep it, and so does an alarm match: the fast path does what
// the full one does with them (~PC, ~IRQ after an ICR read, an interrupt an
// ICR write enables or the alarm starts). So do
// CRA and CRB writes: one that changes how a timer counts sets its pipeline
// moving in the quiet cycles (quiet_pipes, below).
#if CIA_FAST_PATHS
// The pipelines that move in a quiet cycle (cia_clock_quiet), after a
// control register write: each such timer is at least 2 away from an
// underflow, and a quiet cycle has no CNT edge or timer A underflow to
// count, so its cycle is timer_clock() without an event. Once its pipeline
// is steady, or counting PHI2 at least 2 away from an underflow, it moves on
// as in other quiet cycles.
//
// The step itself is cia_quiet_pipes_w() (cia6526.h), which the bus loop
// also uses with its own copy of the counters.
void CIA_FN(cia_quiet_pipes)(cia_t *cia) {
    uint32_t w1 = (uint32_t)cia->ta.counter | ((uint32_t)cia->tb.counter << 16);
    uint32_t q = cia->quiet;
    cia_quiet_pipes_w(cia, &w1, &q);
    cia->ta.counter = (uint16_t)w1;
    cia->tb.counter = (uint16_t)(w1 >> 16);
    cia->quiet = (uint16_t)q;
}
#else
void CIA_FN(cia_quiet_pipes)(cia_t *cia) {
    (void)cia;
}
#endif

void CIA_FN(cia_clock_full)(cia_t *cia) {
    cia->quiet_pipes = 0;
    cia->quiet_loop = 0;
    const bool cnt_in = cia->cnt_in;
    const bool cnt_rise = cnt_in && !cia->cnt_prev;
    cia->cnt_prev = cnt_in;

    // Timer A: PHI2 or CNT.
    const bool ta_cnt = cia->ta.cr & CRA_INMODE;
    const unsigned qa0 = timer_clock(&cia->ta, !ta_cnt, ta_cnt && cnt_rise);

    // Timer B: PHI2, CNT, timer A underflows, or those while CNT is high.
    bool tb_phi2 = false, tb_step = false;
    switch (cia->tb.cr & CRB_INMODE) {
    case 0x00:
        tb_phi2 = true;
        break;
    case 0x20:
        tb_step = cnt_rise;
        break;
    case 0x40:
        tb_step = cia->ta_underflow_prev;
        break;
    default:
        tb_step = cia->ta_underflow_prev && cnt_in;
        break;
    }
    const unsigned qb0 = timer_clock(&cia->tb, tb_phi2, tb_step);
    cia->ta_underflow_prev = cia->ta.underflow;

    if (cia->ta.underflow) {
        cia->icr |= CIA_INT_TA;
    }
    if (cia->tb.underflow) {
        cia->icr |= CIA_INT_TB;
    }

    // Serial port.
    if (cia->ta.cr & CRA_SPMODE) {
        if (cia->sr_count == 0 && cia->sdr_full) {
            cia->sr = cia->sdr;
            cia->sdr_full = false;
            cia->sr_count = 16;
        }
        if (cia->sr_count && cia->ta.underflow) {
            cia->cnt_out = !cia->cnt_out;
            if (!cia->cnt_out) {
                cia->sp_out = cia->sr & 0x80;
                cia->sr = (uint8_t)(cia->sr << 1);
            }
            if (--cia->sr_count == 0) {
                cia->icr |= CIA_INT_SP;
            }
        }
    } else if (cnt_rise) {
        cia->sr = (uint8_t)((cia->sr << 1) | (cia->sp_in ? 1 : 0));
        if (++cia->sr_count == 8) {
            cia->sdr = cia->sr;
            cia->sr_count = 0;
            cia->icr |= CIA_INT_SP;
        }
    }

    // ~FLAG: falling edge.
    if (!cia->flag_in && cia->flag_prev) {
        cia->icr |= CIA_INT_FLAG;
    }
    cia->flag_prev = cia->flag_in;

    // Interrupt output: the 6526 sets ICR bit 7 one cycle after the source,
    // the 8521 in the same cycle. The pin follows bit 7 one cycle later, as
    // it was at the end of that cycle: a read of ICR does not take back an
    // interrupt that bit 7 has already shown (ICR01, IMR, CIA2TA).
    cia->irq_pin = cia->irq_prev;
    if (cia->irq_pipe == 1) {
        cia->irq_out = true;
    }
    cia->irq_pipe = 0;  // a start (2) is taken from ICR and the mask below
    if (!cia->irq_out && (cia->icr & cia->imr)) {
        if (cia->model == CIA_MODEL_8521) {
            cia->irq_out = true;
        } else {
            cia->irq_pipe = 1;
        }
    }
    cia->irq_prev = cia->irq_out;

    cia->pc = cia->pc_next;
    cia->pc_next = false;

    cia->quiet = 0;
#if !CIA_FAST_PATHS
    (void)qa0;
    (void)qb0;
#else
    // An enabled source that is pending has set irq_pipe (6526) or irq_out
    // (8521) above; cia_clock_quiet() takes the pipeline on from there. A
    // timer that was busy in this cycle may still be steady or counting from
    // the next one on (after a start or a reload).
    unsigned qa = qa0, qb = qb0;
    uint8_t loop = 0;
    const uint8_t mb = cia->tb.cr & CRB_INMODE;
    if (qa == T_BUSY) {
        qa = timer_next(&cia->ta, !ta_cnt, false);
        // A loop if nothing counts its underflows: timer B (started, on
        // timer A) or the serial port (output, shifting or loading).
        if (qa == T_BUSY && !ta_cnt && timer_loops(&cia->ta) &&
            !(mb >= 0x40 && (cia->tb.cr & CR_START)) &&
            !((cia->ta.cr & CRA_SPMODE) && (cia->sr_count || cia->sdr_full))) {
            qa = T_STEADY;
            loop = 1u;
        }
    }
    if (qb == T_BUSY && qa != T_BUSY) {
        qb = timer_next(&cia->tb, mb == 0x00, mb >= 0x40 && cia->ta.underflow);
        if (qb == T_BUSY && mb == 0x00 && timer_loops(&cia->tb)) {
            qb = T_STEADY;
            loop |= 2u;
        }
    }
    if (qa != T_BUSY && qb != T_BUSY && (!(cia->ta.cr & CRA_SPMODE) || cia->sr_count || !cia->sdr_full)) {
        unsigned quiet = 0xFFFF;
        cia->quiet_dec_a = qa == T_COUNTING;
        cia->quiet_dec_b = qb == T_COUNTING;
        if (qa == T_COUNTING) {
            quiet = cia->ta.counter - 1u;
        }
        if (qb == T_COUNTING && cia->tb.counter - 1u < quiet) {
            quiet = cia->tb.counter - 1u;
        }
        cia->quiet = (uint16_t)quiet;
        cia->quiet_loop = loop;
    }
#endif
}
