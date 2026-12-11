// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Cycle-exact model of the MOS 6526 CIA, shared by the CIA 1 (U1501) and
// CIA 2 (U1601) controllers (#182). Portable C without Pico SDK headers, so
// that the same code runs in the firmware, in the bench exerciser and in the
// host tests (tools/cia/test).
//
// One PHI2 cycle at a time. In every cycle the caller:
//   1. sets the inputs that changed (cia_set_pa_pins, cia_set_pb_pins,
//      cia->cnt_in, cia->sp_in, cia->flag_in, cia_tod_tick);
//   2. performs the 6510's access of this cycle, if the chip is selected:
//      cia_read() (or cia_peek() and later cia_read_effects()) or
//      cia_write();
//   3. calls cia_clock(), which ends the cycle;
//   4. reads the outputs: cia_irq(), cia_pa_out(), cia_pb_out(), cia->pc,
//      cia->cnt_out, cia->sp_out.
// A read returns the state at the start of the cycle; a write takes effect
// through the same pipelines as in the chip, so its first visible effect is
// in a later cycle.

#ifndef CIA6526_H
#define CIA6526_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Helpers for the CIA controllers' bus loop (#182), which steps the model
// once per bus cycle: always inlined, so that no copy of them ends up in
// flash on the RP2350 (a caller built with -Os might not inline them).
#define CIA_INLINE static inline __attribute__((always_inline))

enum {
    CIA_PRA = 0x0,
    CIA_PRB = 0x1,
    CIA_DDRA = 0x2,
    CIA_DDRB = 0x3,
    CIA_TALO = 0x4,
    CIA_TAHI = 0x5,
    CIA_TBLO = 0x6,
    CIA_TBHI = 0x7,
    CIA_TOD10 = 0x8,
    CIA_TODSEC = 0x9,
    CIA_TODMIN = 0xA,
    CIA_TODHR = 0xB,
    CIA_SDR = 0xC,
    CIA_ICR = 0xD,
    CIA_CRA = 0xE,
    CIA_CRB = 0xF,
};

// Interrupt sources (ICR bits 0 to 4).
enum {
    CIA_INT_TA = 0x01,
    CIA_INT_TB = 0x02,
    CIA_INT_ALARM = 0x04,
    CIA_INT_SP = 0x08,
    CIA_INT_FLAG = 0x10,
};

typedef enum {
    CIA_MODEL_6526 = 0,  // "old" CIA, as on the 250407 board (default)
    CIA_MODEL_8521 = 1,  // "new" CIA (6526A), as on later C64C boards
} cia_model_t;

typedef struct {
    uint16_t counter;
    uint16_t latch;
    uint8_t cr;     // control register as written, START kept current
    uint8_t pipe;   // delay pipeline, see cia6526.c
    bool underflow; // underflowed in the last cycle
    bool toggle;    // PB6/PB7 toggle flip-flop
} cia_timer_t;

typedef struct {
    cia_model_t model;

    // Ports. pa_pins/pb_pins are the levels on the pins, set by the caller;
    // a read of PRA/PRB returns them. The first four are in the order of
    // registers 0 to 3, word aligned, for the bus interface's register image.
    _Alignas(4) uint8_t pa_pins;
    uint8_t pb_pins, ddra, ddrb;
    uint8_t pra, prb;

    cia_timer_t ta, tb;
    bool ta_underflow_prev;  // timer B sees A's underflows one cycle later

    // Interrupts.
    uint8_t icr;       // pending sources, bits 0 to 4
    uint8_t imr;       // mask
    uint8_t irq_pipe;  // 1: bit 7 is set in the next cycle; 2: an ICR write starts the delay
    bool irq_out;      // ICR bit 7: an enabled interrupt is pending
    bool irq_prev;     // bit 7 at the end of the previous cycle
    bool irq_pin;      // interrupt output, one cycle after bit 7

    // Time of day, BCD: tenths, seconds, minutes, hours (bit 7 PM). Word
    // aligned, as above.
    _Alignas(4) uint8_t tod[4];
    _Alignas(4) uint8_t alarm[4];
    uint8_t tod_latch[4];
    bool tod_latched;
    bool tod_stopped;
    uint8_t tod_div;
    bool tod_match;

    // Serial port.
    uint8_t sdr;          // data register
    uint8_t sr;           // shift register
    uint8_t sr_count;     // bits (output: CNT half periods) left
    bool sdr_full;        // output mode: a byte waits in SDR
    bool cnt_out, sp_out; // levels driven in output mode

    // Inputs, set by the caller before cia_clock().
    bool cnt_in;  // CNT pin level (pulled up when nothing drives it)
    bool sp_in;   // SP pin level
    bool flag_in; // ~FLAG pin level

    // Edge detection on the inputs.
    bool cnt_prev, flag_prev;

    // ~PC is low for the cycle after a port B access.
    bool pc;
    bool pc_next;

    // Quiet cycles (cia6526.c): how many of the next cycles cia_clock() may
    // take the fast path, and what it subtracts from each counter in them.
    uint16_t quiet;
    uint8_t quiet_dec_a, quiet_dec_b;
    // Timers (bit 0 A, bit 1 B) whose pipeline still moves after a control
    // register write, in quiet cycles (cia_quiet_pipes).
    uint8_t quiet_pipes;
    // Timers (bit 0 A, bit 1 B, as their ICR bits) running from a latch of 0:
    // they underflow in every cycle, the same way each time, which a quiet
    // cycle does too (cia_quiet_loop).
    uint8_t quiet_loop;
} cia_t;

void cia_init(cia_t *cia, cia_model_t model);
void cia_reset(cia_t *cia);

// Access of the 6510 in this cycle (reg 0 to 15).
uint8_t cia_peek(const cia_t *cia, unsigned reg);
void cia_write(cia_t *cia, unsigned reg, uint8_t value);

// The side effects of a read (inline: the bus loop does it on most reads).
CIA_INLINE void cia_read_effects(cia_t *cia, unsigned reg) {
    switch (reg & 0xF) {
    case CIA_PRB:
        cia->pc_next = true;
        break;
    case CIA_TOD10:
        cia->tod_latched = false;
        break;
    case CIA_TODHR:
        if (!cia->tod_latched) {
            for (unsigned i = 0; i < 4; i++) {
                cia->tod_latch[i] = cia->tod[i];
            }
            cia->tod_latched = true;
        }
        break;
    case CIA_ICR:
        cia->icr = 0;
        cia->irq_out = false;
        cia->irq_pipe = 0;
        break;
    default:
        break;
    }
}

static inline uint8_t cia_read(cia_t *cia, unsigned reg) {
    const uint8_t v = cia_peek(cia, reg);
    cia_read_effects(cia, reg);
    return v;
}

// One TOD pin edge (50 or 60 Hz). Returns what changed: CIA_TOD_REGS when
// the tenths advanced, plus CIA_TOD_ICR when the alarm set ICR bit 2 (which
// also ends the quiet cycles).
#define CIA_TOD_REGS 1u
#define CIA_TOD_ICR 2u
unsigned cia_tod_tick(cia_t *cia);

// End of the cycle: cia_clock_quiet() if it applies, else cia_clock_full().
// The fast path does nothing the full one would not do; tools/cia/test
// (quiet.c) checks that cycle by cycle.
void cia_clock_full(cia_t *cia);

void cia_quiet_pipes(cia_t *cia);

// Timer pipeline bits (see cia6526.c).
#define CIA_P_COUNT2 0x01
#define CIA_P_COUNT3 0x02
#define CIA_P_FLOAD 0x04
#define CIA_P_LOAD1 0x08
#define CIA_P_ONESHOT0 0x10
#define CIA_P_RELOAD 0x20

// What a timer does in the next cycle without an event.
#define CIA_T_BUSY 0      // its pipeline moves
#define CIA_T_STEADY 1    // nothing changes
#define CIA_T_COUNTING 2  // counts PHI2, at least 2 away from an underflow

// One quiet cycle of a timer whose pipeline moves after a control register
// write (quiet_pipes): timer_clock() and timer_next() for that case,
// shortened. It is at least 2 away from an underflow, and with no reload in
// the pipeline (the cycle after an underflow is a full one too, which ends
// quiet_pipes), no underflow can come of the step. *c is its counter.
CIA_INLINE unsigned cia_pipe_step(cia_timer_t *t, uint16_t *c, bool phi2) {
    const uint8_t cr = t->cr;
    const uint8_t pipe = t->pipe;
    const uint8_t one = (cr & 0x08) ? CIA_P_ONESHOT0 : 0;  // ONESHOT
    const bool count = (cr & 0x01) && phi2;                // START
    uint16_t v = *c;
    if (pipe & CIA_P_COUNT3) {
        v--;
    }
    uint8_t next = one;
    if (count) {
        next |= CIA_P_COUNT2;
    }
    if (pipe & CIA_P_COUNT2) {
        next |= CIA_P_COUNT3;
    }
    if (pipe & CIA_P_FLOAD) {
        next |= CIA_P_LOAD1;
    }
    if (pipe & CIA_P_LOAD1) {
        v = t->latch;
        next &= (uint8_t)~CIA_P_COUNT3;
    }
    *c = v;
    t->pipe = next;
    t->underflow = false;
    if (count) {
        return (next == (CIA_P_COUNT2 | CIA_P_COUNT3 | one) && v >= 2) ? CIA_T_COUNTING : CIA_T_BUSY;
    }
    return next == one ? CIA_T_STEADY : CIA_T_BUSY;
}

// The quiet cycle's step of the pipelines in quiet_pipes, on the counters
// as one word (timer A low, timer B high) and the quiet count, as the bus
// loop keeps them: once a timer's pipeline is steady, or counting PHI2 at
// least 2 away from an underflow, it leaves quiet_pipes and moves on as in
// other quiet cycles (quiet_dec, quiet as after a full cycle).
CIA_INLINE void cia_quiet_pipes_w(cia_t *cia, uint32_t *w1, uint32_t *q) {
    uint8_t qp = cia->quiet_pipes;
    if (qp & 1u) {
        uint16_t c = (uint16_t)*w1;
        const unsigned r = cia_pipe_step(&cia->ta, &c, !(cia->ta.cr & 0x20));  // CRA INMODE
        *w1 = (*w1 & 0xFFFF0000u) | c;
        if (r != CIA_T_BUSY) {
            qp &= (uint8_t)~1u;
            cia->quiet_dec_a = r == CIA_T_COUNTING;
            if (r == CIA_T_COUNTING && c - 1u < *q) {
                *q = c - 1u;
            }
        }
    }
    if (qp & 2u) {
        uint16_t c = (uint16_t)(*w1 >> 16);
        const unsigned r = cia_pipe_step(&cia->tb, &c, !(cia->tb.cr & 0x60));  // CRB INMODE
        *w1 = (*w1 & 0xFFFFu) | ((uint32_t)c << 16);
        if (r != CIA_T_BUSY) {
            qp &= (uint8_t)~2u;
            cia->quiet_dec_b = r == CIA_T_COUNTING;
            if (r == CIA_T_COUNTING && c - 1u < *q) {
                *q = c - 1u;
            }
        }
    }
    cia->quiet_pipes = qp;
}

// A write that changes nothing: the value the register holds already, for
// the registers where storing it again has no side effect (as the dummy
// write of a 6510 read-modify-write often is). cia_write() may be left out
// for it.
CIA_INLINE bool cia_write_noop(const cia_t *cia, unsigned reg, uint8_t value) {
    switch (reg) {
    case CIA_PRA:
        return value == cia->pra;
    case CIA_DDRA:
        return value == cia->ddra;
    case CIA_DDRB:
        return value == cia->ddrb;
    case CIA_TALO:
        return value == (uint8_t)cia->ta.latch && !cia->quiet_loop;
    case CIA_TBLO:
        return value == (uint8_t)cia->tb.latch && !cia->quiet_loop;
    case CIA_CRA:
        return value == cia->ta.cr && !cia->quiet_loop;  // LOAD is never set in cr
    case CIA_CRB:
        return value == cia->tb.cr && !cia->quiet_loop;
    default:
        return false;
    }
}

// A ~FLAG edge (flag_in differs from flag_prev) in a quiet cycle: a falling
// one sets ICR bit 4. Returns true if that starts the interrupt.
CIA_INLINE bool cia_flag_edge(cia_t *cia) {
    bool start = false;
    if (!cia->flag_in) {
        cia->icr |= CIA_INT_FLAG;
        start = (cia->imr & CIA_INT_FLAG) && !cia->irq_out;
    }
    cia->flag_prev = cia->flag_in;
    return start;
}

// The timers in quiet_loop, in a quiet cycle: their toggle flips, their ICR
// bit is set again (after an ICR read). Returns true if that starts the
// interrupt.
CIA_INLINE bool cia_quiet_loop(cia_t *cia) {
    const uint8_t loop = cia->quiet_loop;
    if (loop & 1u) {
        cia->ta.toggle = !cia->ta.toggle;
    }
    if (loop & 2u) {
        cia->tb.toggle = !cia->tb.toggle;
    }
    if (loop & ~cia->icr) {
        cia->icr |= loop;
        return (loop & cia->imr) && !cia->irq_out;
    }
    return false;
}

// A quiet cycle: no timer reloads or underflows, no serial port activity
// and no CNT edge, so only the running counters, the pipelines of timers
// started, stopped or loaded by a control register write (quiet_pipes), the
// interrupt output's pipeline and ~PC move, and ~FLAG edges (a falling one
// sets ICR bit 4 and may start an interrupt). Returns false, and changes
// nothing, if this cycle is not one.
CIA_INLINE bool cia_clock_quiet(cia_t *cia) {
    if (!cia->quiet || cia->cnt_in != cia->cnt_prev) {
        return false;
    }
    // A timer whose pipeline moves may count in this cycle: it must be at
    // least 2 away from an underflow.
    if (cia->quiet_pipes && (((cia->quiet_pipes & 1u) && cia->ta.counter < 2) ||
                             ((cia->quiet_pipes & 2u) && cia->tb.counter < 2))) {
        return false;
    }
    // Only a ~FLAG edge can make a source pending in a quiet cycle; any
    // other source that is pending and enabled has already started the
    // interrupt (irq_out or irq_pipe set).
    bool start = false;
    if (cia->flag_in != cia->flag_prev) {
        start = cia_flag_edge(cia);
    }
    cia->quiet--;
    cia->ta.counter = (uint16_t)(cia->ta.counter - cia->quiet_dec_a);
    cia->tb.counter = (uint16_t)(cia->tb.counter - cia->quiet_dec_b);
    if (cia->quiet_pipes) {
        cia_quiet_pipes(cia);
    }
    if (cia->quiet_loop && cia_quiet_loop(cia)) {
        start = true;
    }
    // As in cia_clock_full: bit 7 one cycle after the source (6526) or in
    // the same cycle (8521), the pin one cycle after bit 7.
    cia->irq_pin = cia->irq_prev;
    if (cia->irq_pipe == 1) {
        cia->irq_out = true;
        cia->irq_pipe = 0;
    } else if (start || cia->irq_pipe) {  // irq_pipe 2: an ICR write's start
        if (cia->model == CIA_MODEL_8521) {
            cia->irq_out = true;
            cia->irq_pipe = 0;
        } else {
            cia->irq_pipe = 1;
        }
    }
    cia->irq_prev = cia->irq_out;
    cia->pc = cia->pc_next;
    cia->pc_next = false;
    return true;
}

// A ~FLAG edge (flag_in set) in a quiet cycle, taken ahead of
// cia_clock_quiet(): if it starts no interrupt (a rising edge, or a falling
// one with FLAG masked or bit 7 already set), it is done (ICR bit 4,
// flag_prev) and returns true. Otherwise returns false and changes nothing.
// For the bus loop's quiet stretch, where only the counters move.
CIA_INLINE bool cia_flag_quiet(cia_t *cia) {
    if (!cia->flag_in) {
        if ((cia->imr & CIA_INT_FLAG) && !cia->irq_out) {
            return false;
        }
        cia->icr |= CIA_INT_FLAG;
    }
    cia->flag_prev = cia->flag_in;
    return true;
}

static inline void cia_clock(cia_t *cia) {
    if (!cia_clock_quiet(cia)) {
        cia_clock_full(cia);
    }
}

// Outputs.
static inline bool cia_irq(const cia_t *cia) { return cia->irq_pin; }

// Port levels the chip drives: 1 where the bit is an input (the 6526 pulls
// it up) or an output set to 1, 0 where it is an output set to 0.
CIA_INLINE uint8_t cia_pa_out(const cia_t *cia) {
    return (uint8_t)(cia->pra | (uint8_t)~cia->ddra);
}
CIA_INLINE uint8_t cia_pb_out(const cia_t *cia) {
    uint8_t v = (uint8_t)(cia->prb | (uint8_t)~cia->ddrb);
    if ((cia->ta.cr | cia->tb.cr) & 0x02) {  // PB6 or PB7 on a timer (PBON)
        if (cia->ta.cr & 0x02) {
            const bool b = (cia->ta.cr & 0x04) ? cia->ta.toggle : cia->ta.underflow;
            v = (uint8_t)((v & ~0x40) | (b ? 0x40 : 0));
        }
        if (cia->tb.cr & 0x02) {
            const bool b = (cia->tb.cr & 0x04) ? cia->tb.toggle : cia->tb.underflow;
            v = (uint8_t)((v & ~0x80) | (b ? 0x80 : 0));
        }
    }
    return v;
}
// Port B direction, including PB6 and PB7 when they carry a timer output.
uint8_t cia_pb_dir(const cia_t *cia);

#ifdef __cplusplus
}
#endif

#endif
