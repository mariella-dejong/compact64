// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The 6526 model as the controllers' bus loop (cia_bus.c) runs it, once per
// PHI2 cycle: cia6526.c packed into a few words, so that every cycle costs
// about the same, whatever the timers do. cia6526.c is the reference, and
// the place to read how the chip works; tools/cia/test/core.c checks after
// each cycle that both show the same registers and outputs.
//
// Both timers are stepped at once. A word holds timer A in its lower half
// and timer B in its upper half, for the counters, the latches and the
// delay pipelines (CIA_P_*):
//
//   - START and ONESHOT put the same bits into the pipeline in every cycle
//     (feed). COUNT2 moves on to COUNT3, and FLOAD to LOAD1: both are one
//     shift left.
//   - COUNT3 takes one off the counter.
//   - RELOAD is in the pipeline in the cycle after an underflow, so it also
//     is the timer's underflow output, for PB6, PB7 and timer B.
//
// The counters, and SDR, ICR, CRA and CRB, are kept as the words the read
// driver shows. What a cycle seldom needs (ports, TOD, the serial port)
// stays in the cia_t, whose timers and interrupt fields are not used, but
// for the copies that cia_tod_tick() and the TOD writes look at.
//
// Per cycle, in this order (but see cia_core_clock_first()): one access at most (cia_core_read_effects(), or
// a write that cia_core_write_first() names: cia_core_write()), the CNT and
// ~FLAG edges (cia_core_cnt(), cia_core_flag()), cia_core_clock(), any other
// write (cia_core_write_late(), with cia_core_before() from before the
// edges), a TOD edge (cia_core_tod()). ~IRQ in the next cycle is bit 7 of ICR
// before all of that (cia_core_irq()). The result is the same as that of
// cia6526.c, where the write comes first and TOD before the clock.

#ifndef CIA_CORE_H
#define CIA_CORE_H

#include <string.h>

#include "cia6526.h"

#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
#include <arm_acle.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    uint32_t counters;  // registers 4 to 7
    uint32_t latches;
    uint32_t pipes;
    uint32_t feed;      // what each pipeline gets in every cycle
    uint32_t ctrl;      // registers 12 to 15: SDR, ICR with bit 7, CRA, CRB
    uint32_t mask;      // ICR mask, in the place of ICR in ctrl
    uint32_t irq_now;   // CIA_CORE_IRQ on the 8521, which does not wait for it
    uint32_t b_counts;  // CIA_P_RELOAD if timer B counts timer A's underflows
    uint32_t toggles;   // PB6, PB7 toggle flip-flops, in the place of RELOAD
    uint32_t ports;     // cia_pa_out(), and cia_pb_out() << 8, without the timers
    uint32_t on_pb;     // RELOAD of the timers shown on PB6, PB7 (PBON)
    uint32_t sr_in;     // the bits shifted in so far, below a 1
    uint32_t sr_out;    // output mode: CIA_CORE_CNT, CIA_CORE_SP, CIA_CORE_SR_*
    uint32_t fresh;     // the ICR flags the last cia_core_clock() set (cia_core_read_icr_late())
} cia_core_t;

// More bits in pipes: what the next clock has to do besides the timers.
#define CIA_CORE_P_SERIAL 0x100u  // SDR goes into the shift register
#define CIA_CORE_P_IRQ 0x200u     // ICR bit 7 is set
#define CIA_CORE_P_CHECK 0x400u   // a source or the mask changed: may start the interrupt

#define CIA_CORE_B(x) ((uint32_t)(x) << 16)  // timer B's half
#define CIA_CORE_BOTH(x) ((uint32_t)(x) * 0x00010001u)
#define CIA_CORE_ICR(x) ((uint32_t)(x) << 8)  // in ctrl
#define CIA_CORE_IRQ CIA_CORE_ICR(0x80)
#define CIA_CORE_CRA(x) ((uint32_t)(x) << 16)
#define CIA_CORE_CRB(x) ((uint32_t)(x) << 24)

// sr_out: the levels on CNT and SP where the pins are (c64cia_pins.h), how
// many half periods of CNT are left, and from bit 24 up the bits to go.
#define CIA_CORE_CNT 0x1000u
#define CIA_CORE_SP 0x2000u
#define CIA_CORE_SR_ONE 0x10000u
#define CIA_CORE_SR_LEFT 0x1F0000u

// Image words (registers 4n to 4n + 3) an access changed, besides the
// counters and ctrl, which the caller shows in every cycle; and whether the
// port output levels, or what CNT and SP show, may have changed.
#define CIA_CORE_PORTS 0x1u
#define CIA_CORE_TOD 0x4u
#define CIA_CORE_LEVELS 0x10u
#define CIA_CORE_SERIAL 0x80u
#define CIA_CORE_SERIAL_DIR 0x100u  // and the direction has changed
// PRA or DDRA was written: CIA 2's VIC-II bank (cia_board_t.port_a). 0 in a
// build for CIA 1 (CIA_UNIT 1, as build.sh gives it), so that its bus loop
// does not test for it: even that makes it slower (#184). Without CIA_UNIT,
// as for the sketch (firmware/cia/board.h), CIA 2.
#if defined(CIA_UNIT) && CIA_UNIT == 1
#define CIA_CORE_PORT_A 0u
#else
#define CIA_CORE_PORT_A 0x200u
#endif

// cia_core.c
void cia_core_init(cia_core_t *k, const cia_t *cia);  // after cia_reset()
uint32_t cia_core_tod_write(cia_t *cia, unsigned reg, uint8_t value);
uint32_t cia_core_tod_edge(cia_t *cia);

// An underflow of timer A while a byte is shifted out: CNT toggles, and when
// it falls, SP takes the next bit. sr: cia_core_t.sr_out.
CIA_INLINE uint32_t cia_core_shift_out(uint32_t sr) {
    sr = (sr ^ CIA_CORE_CNT) - CIA_CORE_SR_ONE;
    if (!(sr & CIA_CORE_CNT)) {
        sr = (sr & CIA_CORE_SR_LEFT) | ((sr >> 31) ? CIA_CORE_SP : 0) | ((sr & 0x7F000000u) << 1);
    }
    return sr;
}

CIA_INLINE void cia_core_ports(cia_core_t *k, const cia_t *cia) {
    k->ports = (cia->pra | (~(uint32_t)cia->ddra & 0xFFu)) | ((cia->prb | (~(uint32_t)cia->ddrb & 0xFFu)) << 8);
}

CIA_INLINE bool cia_core_irq(const cia_core_t *k) { return k->ctrl & CIA_CORE_IRQ; }

// Both counters less 1 where n has bit 0 of the half set; never below 0.
CIA_INLINE uint32_t cia_core_count(uint32_t counters, uint32_t n) {
#if defined(__ARM_FEATURE_DSP) && __ARM_FEATURE_DSP
    return __uqsub16(counters, n);
#else
    const uint32_t a = counters & 0xFFFFu, b = counters >> 16;
    return (a - (a && (n & 1u))) | ((b - (b && (n >> 16))) << 16);
#endif
}
CIA_INLINE uint32_t cia_core_load_a(uint32_t counters, uint32_t latches) {
    return (counters & 0xFFFF0000u) | (latches & 0xFFFFu);
}
CIA_INLINE uint32_t cia_core_load_b(uint32_t counters, uint32_t latches) {
    return (counters & 0xFFFFu) | (latches & 0xFFFF0000u);
}

// Returns the image words it changed.
CIA_INLINE unsigned cia_core_read_effects(cia_core_t *k, cia_t *cia, unsigned reg) {
    if (reg == CIA_ICR) {
        k->ctrl &= ~CIA_CORE_ICR(0xFF);
        k->pipes &= ~CIA_CORE_P_IRQ;
    } else if (reg == CIA_TOD10 || reg == CIA_TODHR) {
        cia_read_effects(cia, reg);
        return CIA_CORE_TOD;
    }
    return 0;
}

// The interrupt, when a source or the mask changed after the clock.
CIA_INLINE void cia_core_check(cia_core_t *k) {
    if ((k->ctrl & k->mask) && !(k->ctrl & CIA_CORE_IRQ)) {
        if (k->irq_now) {
            k->ctrl |= CIA_CORE_IRQ;
        } else {
            k->pipes |= CIA_CORE_P_IRQ;
        }
    }
}

// Whether a timer's counter is 0 when the clock looks for an underflow.
// p: its half of the pipes, shift: where its half is.
CIA_INLINE bool cia_core_at_0_of(uint32_t counters, uint32_t latches, uint32_t p, unsigned shift) {
    if (p & CIA_P_RELOAD) {
        return !((latches >> shift) & 0xFFFFu);
    }
    return ((counters >> shift) & 0xFFFFu) <= ((p & CIA_P_COUNT3) ? 1u : 0u);
}

CIA_INLINE bool cia_core_at_0(const cia_core_t *k, uint32_t p, unsigned shift) {
    return cia_core_at_0_of(k->counters, k->latches, p, shift);
}

// A write. Its data comes at the end of the cycle, so nearly always the
// edges and the clock go first (cia_core_write_late()), and only little is
// left to do then. That does not work if the data decides whether a timer
// underflows in this cycle. Then the write goes first (cia_core_write()):
// - to the latch of a timer that reloads, which counts in this cycle too and
//   underflows again if the new value is 0: not if the latch's other byte is
//   not 0;
// - to the control register of a timer at 0 that may count a CNT edge, or an
//   underflow of timer A.
// rise: a rising CNT edge in this cycle.
// cia_core_write_first() for a core with these pipes and counters.
CIA_INLINE bool cia_core_write_first_of(uint32_t p, uint32_t counters, uint32_t latches, unsigned reg, bool rise) {
    switch (reg) {
    case CIA_TALO:
        return (p & CIA_P_RELOAD) && !(latches & 0xFF00u);
    case CIA_TAHI:
        return (p & CIA_P_RELOAD) && !(latches & 0xFFu);
    case CIA_TBLO:
        return (p & CIA_CORE_B(CIA_P_RELOAD)) && !(latches & 0xFF000000u);
    case CIA_TBHI:
        return (p & CIA_CORE_B(CIA_P_RELOAD)) && !(latches & 0xFF0000u);
    case CIA_CRA:
        // COUNT2: counts anyway.
        return rise && !(p & CIA_P_COUNT2) && cia_core_at_0_of(counters, latches, p, 0);
    case CIA_CRB:
        return (rise || (p & CIA_P_RELOAD)) && !(p & CIA_CORE_B(CIA_P_COUNT2)) &&
               cia_core_at_0_of(counters, latches, p >> 16, 16);
    default:
        return false;
    }
}

CIA_INLINE bool cia_core_write_first(const cia_core_t *k, unsigned reg, bool rise) {
    return cia_core_write_first_of(k->pipes, k->counters, k->latches, reg, rise);
}

// The write before the edges and the clock, for the registers that
// cia_core_write_first() names. cnt: the CNT pin in this cycle. Returns
// CIA_CORE_LEVELS and CIA_CORE_SERIAL.
CIA_INLINE unsigned cia_core_write(cia_core_t *k, cia_t *cia, unsigned reg, uint32_t d, bool cnt) {
    switch (reg) {
    case CIA_TALO:
        k->latches = (k->latches & ~0xFFu) | d;
        return 0;
    case CIA_TAHI:
        k->latches = (k->latches & ~0xFF00u) | (d << 8);
        if (!(k->ctrl & CIA_CORE_CRA(0x01))) {
            k->pipes |= CIA_P_LOAD1;
        }
        return 0;
    case CIA_TBLO:
        k->latches = (k->latches & ~0xFF0000u) | (d << 16);
        return 0;
    case CIA_TBHI:
        k->latches = (k->latches & ~0xFF000000u) | (d << 24);
        if (!(k->ctrl & CIA_CORE_CRB(0x01))) {
            k->pipes |= CIA_CORE_B(CIA_P_LOAD1);
        }
        return 0;
    case CIA_CRA: {
        const uint32_t old = k->ctrl;
        if (d & ~(old >> 16) & 0x01u) {
            k->toggles |= CIA_P_RELOAD;  // a rising edge of START
        }
        k->pipes |= (d & 0x10u) >> 2;  // LOAD: FLOAD
        d &= ~0x10u;
        k->feed = (k->feed & 0xFFFF0000u) | ((d & 0x21u) == 0x01u ? CIA_P_COUNT2 : 0) | ((d & 0x08u) << 1);
        k->ctrl = (old & ~CIA_CORE_CRA(0xFF)) | CIA_CORE_CRA(d);
        const uint32_t on_pb = k->on_pb;
        k->on_pb = (on_pb & ~(uint32_t)CIA_P_RELOAD) | ((d & 0x02u) << 4);
        cia->ta.cr = (uint8_t)d;  // TODIN
        unsigned chg = (on_pb | k->on_pb) ? CIA_CORE_LEVELS : 0;
        if ((old ^ k->ctrl) & CIA_CORE_CRA(0x40)) {
            k->pipes &= ~CIA_CORE_P_SERIAL;
            // The end of any transfer.
            cia->sdr_full = false;
            k->sr_in = 1;
            k->sr_out = (k->sr_out & CIA_CORE_SP) | CIA_CORE_CNT;
            chg |= CIA_CORE_SERIAL | CIA_CORE_SERIAL_DIR;
        }
        return chg;
    }
    case CIA_CRB: {
        const uint32_t old = k->ctrl;
        if (d & ~(old >> 24) & 0x01u) {
            k->toggles |= CIA_CORE_B(CIA_P_RELOAD);
        }
        k->pipes |= (d & 0x10u) << 14;
        d &= ~0x10u;
        k->feed = (k->feed & 0xFFFFu) | ((d & 0x61u) == 0x01u ? CIA_CORE_B(CIA_P_COUNT2) : 0) | ((d & 0x08u) << 17);
        k->b_counts = ((d & 0x41u) == 0x41u && (cnt || !(d & 0x20u))) ? CIA_P_RELOAD : 0;
        k->ctrl = (old & ~CIA_CORE_CRB(0xFF)) | CIA_CORE_CRB(d);
        const uint32_t on_pb = k->on_pb;
        k->on_pb = (on_pb & 0xFFFFu) | ((d & 0x02u) << 20);
        cia->tb.cr = (uint8_t)d;  // ALARM
        return (on_pb | k->on_pb) ? CIA_CORE_LEVELS : 0;
    }
    default:
        return 0;
    }
}

// What cia_core_write_late() has to know from before the edges and the clock.
typedef struct {
    uint32_t pipes, ctrl, sr_out;
} cia_core_before_t;

// The interrupt again, when the clock may have started it for a source or a
// mask that the write takes away.
CIA_INLINE void cia_core_recheck(cia_core_t *k, const cia_core_before_t *b) {
    if (k->irq_now) {
        k->ctrl = (k->ctrl & ~CIA_CORE_IRQ) | (b->ctrl & CIA_CORE_IRQ);
    }
    k->pipes &= ~CIA_CORE_P_IRQ;
    cia_core_check(k);
}

CIA_INLINE cia_core_before_t cia_core_before(const cia_core_t *k) {
    const cia_core_before_t b = {k->pipes, k->ctrl, k->sr_out};
    return b;
}

// The write after the edges and the clock: leaves everything as if it had
// come first. cnt, rise, sp: the pins in this cycle. Returns as
// cia_core_write(), and the image words it changed.
CIA_INLINE unsigned cia_core_write_late(cia_core_t *k, cia_t *cia, const cia_core_before_t *b, unsigned reg,
                                        uint32_t d, bool cnt, bool rise, bool sp) {
    switch (reg) {
    case CIA_PRA:
        cia->pra = (uint8_t)d;
        cia_core_ports(k, cia);
        return CIA_CORE_PORTS | CIA_CORE_LEVELS | CIA_CORE_PORT_A;
    case CIA_PRB:
        cia->prb = (uint8_t)d;
        cia_core_ports(k, cia);
        return CIA_CORE_PORTS | CIA_CORE_LEVELS;
    case CIA_DDRA:
        cia->ddra = (uint8_t)d;
        cia_core_ports(k, cia);
        return CIA_CORE_PORTS | CIA_CORE_LEVELS | CIA_CORE_PORT_A;
    case CIA_DDRB:
        cia->ddrb = (uint8_t)d;
        cia_core_ports(k, cia);
        return CIA_CORE_PORTS | CIA_CORE_LEVELS;
    // The latches: a timer that was loaded in this cycle has the new value.
    case CIA_TALO:
        k->latches = (k->latches & ~0xFFu) | d;
        if ((k->pipes & CIA_P_RELOAD) || (b->pipes & (CIA_P_RELOAD | CIA_P_LOAD1))) {
            k->counters = cia_core_load_a(k->counters, k->latches);
        }
        return 0;
    case CIA_TAHI:
        k->latches = (k->latches & ~0xFF00u) | (d << 8);
        if (!(b->ctrl & CIA_CORE_CRA(0x01))) {
            k->counters = cia_core_load_a(k->counters, k->latches);
            k->pipes &= ~(uint32_t)CIA_P_COUNT3;
        } else if ((k->pipes & CIA_P_RELOAD) || (b->pipes & (CIA_P_RELOAD | CIA_P_LOAD1))) {
            k->counters = cia_core_load_a(k->counters, k->latches);
        }
        return 0;
    case CIA_TBLO:
        k->latches = (k->latches & ~0xFF0000u) | (d << 16);
        if ((k->pipes & CIA_CORE_B(CIA_P_RELOAD)) || (b->pipes & CIA_CORE_B(CIA_P_RELOAD | CIA_P_LOAD1))) {
            k->counters = cia_core_load_b(k->counters, k->latches);
        }
        return 0;
    case CIA_TBHI:
        k->latches = (k->latches & ~0xFF000000u) | (d << 24);
        if (!(b->ctrl & CIA_CORE_CRB(0x01))) {
            k->counters = cia_core_load_b(k->counters, k->latches);
            k->pipes &= ~CIA_CORE_B(CIA_P_COUNT3);
        } else if ((k->pipes & CIA_CORE_B(CIA_P_RELOAD)) || (b->pipes & CIA_CORE_B(CIA_P_RELOAD | CIA_P_LOAD1))) {
            k->counters = cia_core_load_b(k->counters, k->latches);
        }
        return 0;
    case CIA_SDR:
        if (!(b->ctrl & CIA_CORE_CRA(0x40))) {
            if (rise && k->sr_in == 1u) {
                return 0;  // a byte came in, after the write
            }
            k->ctrl = (k->ctrl & ~0xFFu) | d;
            cia->sdr = (uint8_t)d;
            return 0;
        }
        k->ctrl = (k->ctrl & ~0xFFu) | d;
        cia->sdr = (uint8_t)d;
        if (!(b->sr_out & CIA_CORE_SR_LEFT) || (b->pipes & CIA_CORE_P_SERIAL)) {
            // Into the shift register at once.
            cia->sdr_full = false;
            k->sr_out = (b->sr_out & (CIA_CORE_CNT | CIA_CORE_SP)) | (16u * CIA_CORE_SR_ONE) | (d << 24);
            if (k->pipes & CIA_P_RELOAD) {
                k->sr_out = cia_core_shift_out(k->sr_out);
            }
            return CIA_CORE_SERIAL;
        }
        cia->sdr_full = true;
        if (!(k->sr_out & CIA_CORE_SR_LEFT)) {
            k->pipes |= CIA_CORE_P_SERIAL;  // the byte before it ended in this cycle
        }
        return 0;
    case CIA_ICR:
        if (d & 0x80u) {
            k->mask |= CIA_CORE_ICR(d & 0x1Fu);
        } else {
            k->mask &= ~CIA_CORE_ICR(d);
        }
        cia_core_recheck(k, b);
        return 0;
    case CIA_CRA: {
        const bool underflow = k->pipes & CIA_P_RELOAD;
        uint32_t n = k->pipes & ~(uint32_t)(CIA_P_COUNT2 | CIA_P_ONESHOT0);
        if (rise && !(b->pipes & (CIA_P_COUNT2 | CIA_P_LOAD1))) {
            // Counts this edge or not (no underflow: the timer is not at 0).
            n = (n & ~(uint32_t)CIA_P_COUNT3) | ((d & 0x21u) == 0x21u ? CIA_P_COUNT3 : 0);
        }
        n |= (d & 0x10u) >> 1;  // LOAD: LOAD1
        d &= ~0x10u;
        if (d & ~(b->ctrl >> 16) & 0x01u) {
            k->toggles = (k->toggles & ~(uint32_t)CIA_P_RELOAD) | (underflow ? 0 : CIA_P_RELOAD);
        }
        uint32_t feed = ((d & 0x21u) == 0x01u ? CIA_P_COUNT2 : 0) | ((d & 0x08u) << 1);
        n |= feed;
        if (underflow && ((feed | b->pipes) & CIA_P_ONESHOT0)) {
            d &= ~0x01u;
            feed &= ~(uint32_t)CIA_P_COUNT2;
            n &= ~(uint32_t)CIA_P_COUNT2;
        }
        k->feed = (k->feed & 0xFFFF0000u) | feed;
        k->pipes = n;
        k->ctrl = (k->ctrl & ~CIA_CORE_CRA(0xFF)) | CIA_CORE_CRA(d);
        const uint32_t on_pb = k->on_pb;
        k->on_pb = (on_pb & ~(uint32_t)CIA_P_RELOAD) | ((d & 0x02u) << 4);
        cia->ta.cr = (uint8_t)d;  // TODIN
        unsigned chg = (on_pb | k->on_pb) ? CIA_CORE_LEVELS : 0;
        if (__builtin_expect((b->ctrl ^ k->ctrl) & CIA_CORE_CRA(0x40), 0)) {
            // The end of any transfer, and nothing of it in this cycle.
            const uint32_t serial = 0xFFu | CIA_CORE_ICR(CIA_INT_SP);
            k->ctrl = (k->ctrl & ~serial) | (b->ctrl & serial);
            cia->sdr = (uint8_t)b->ctrl;
            cia->sdr_full = false;
            k->pipes &= ~CIA_CORE_P_SERIAL;
            k->sr_in = rise && !(d & 0x40u) ? 2u | sp : 1u;
            k->sr_out = (b->sr_out & CIA_CORE_SP) | CIA_CORE_CNT;
            cia_core_recheck(k, b);
            chg |= CIA_CORE_SERIAL | CIA_CORE_SERIAL_DIR;
        }
        return chg;
    }
    case CIA_CRB: {
        const bool underflow = k->pipes & CIA_CORE_B(CIA_P_RELOAD);
        uint32_t n = k->pipes & ~CIA_CORE_B(CIA_P_COUNT2 | CIA_P_ONESHOT0);
        k->b_counts = ((d & 0x41u) == 0x41u && (cnt || !(d & 0x20u))) ? CIA_P_RELOAD : 0;
        if ((rise || (b->pipes & CIA_P_RELOAD)) && !(b->pipes & CIA_CORE_B(CIA_P_COUNT2 | CIA_P_LOAD1))) {
            // Counts this edge, or this underflow of timer A, or not (no
            // underflow: the timer is not at 0).
            n = (n & ~CIA_CORE_B(CIA_P_COUNT3)) |
                (rise && (d & 0x61u) == 0x21u ? CIA_CORE_B(CIA_P_COUNT3) : 0) |
                ((b->pipes & CIA_P_RELOAD) ? k->b_counts << 12 : 0);
        }
        n |= (d & 0x10u) << 15;
        d &= ~0x10u;
        if (d & ~(b->ctrl >> 24) & 0x01u) {
            k->toggles = (k->toggles & 0xFFFFu) | (underflow ? 0 : CIA_CORE_B(CIA_P_RELOAD));
        }
        uint32_t feed = ((d & 0x61u) == 0x01u ? CIA_CORE_B(CIA_P_COUNT2) : 0) | ((d & 0x08u) << 17);
        n |= feed;
        if (underflow && ((feed | b->pipes) & CIA_CORE_B(CIA_P_ONESHOT0))) {
            d &= ~0x01u;
            feed &= ~CIA_CORE_B(CIA_P_COUNT2);
            n &= ~CIA_CORE_B(CIA_P_COUNT2);
            k->b_counts = 0;
        }
        k->feed = (k->feed & 0xFFFFu) | feed;
        k->pipes = n;
        k->ctrl = (k->ctrl & ~CIA_CORE_CRB(0xFF)) | CIA_CORE_CRB(d);
        const uint32_t on_pb = k->on_pb;
        k->on_pb = (on_pb & 0xFFFFu) | ((d & 0x02u) << 20);
        cia->tb.cr = (uint8_t)d;  // ALARM
        return (on_pb | k->on_pb) ? CIA_CORE_LEVELS : 0;
    }
    default:  // TOD
        k->ctrl |= CIA_CORE_ICR(cia_core_tod_write(cia, reg, (uint8_t)d));
        cia_core_check(k);
        return CIA_CORE_TOD;
    }
}

// A TOD pin edge. After the clock, and after any write. Returns the image
// words it changed.
CIA_INLINE unsigned cia_core_tod(cia_core_t *k, cia_t *cia) {
    // As cia_tod_tick(): most edges only move its divider.
    if (cia->tod_stopped) {
        return 0;
    }
    if (cia->tod_div + 1u < ((k->ctrl & CIA_CORE_CRA(0x80)) ? 5u : 6u)) {
        cia->tod_div++;
        return 0;
    }
    k->ctrl |= CIA_CORE_ICR(cia_core_tod_edge(cia));
    cia_core_check(k);
    return CIA_CORE_TOD;
}

// A falling ~FLAG edge.
CIA_INLINE void cia_core_flag(cia_core_t *k) {
    k->ctrl |= CIA_CORE_ICR(CIA_INT_FLAG);
    k->pipes |= CIA_CORE_P_CHECK;
}

// A CNT edge, after the access: what a rising one puts into the timers'
// pipelines, for cia_core_clock(). sp: the SP pin.
CIA_INLINE uint32_t cia_core_cnt(cia_core_t *k, cia_t *cia, bool cnt, bool sp) {
    const uint32_t ctrl = k->ctrl;
    if ((ctrl & CIA_CORE_CRB(0x61)) == CIA_CORE_CRB(0x61)) {
        k->b_counts = cnt ? CIA_P_RELOAD : 0;
    }
    uint32_t step = 0;
    if (cnt) {
        if ((ctrl & CIA_CORE_CRA(0x21)) == CIA_CORE_CRA(0x21)) {
            step = CIA_P_COUNT3;
        }
        if ((ctrl & CIA_CORE_CRB(0x61)) == CIA_CORE_CRB(0x21)) {
            step |= CIA_CORE_B(CIA_P_COUNT3);
        }
        if (!(ctrl & CIA_CORE_CRA(0x40))) {
            uint32_t sr = (k->sr_in << 1) | sp;
            if (sr & 0x100u) {  // the eighth bit
                k->ctrl = (ctrl & ~0xFFu) | (sr & 0xFFu) | CIA_CORE_ICR(CIA_INT_SP);
                k->pipes |= CIA_CORE_P_CHECK;
                cia->sdr = (uint8_t)sr;
                sr = 1;
            }
            k->sr_in = sr;
        }
    }
    return step;
}

// The end of the cycle. step: from cia_core_cnt(). Returns CIA_CORE_LEVELS
// if PB6 or PB7 may have changed, and CIA_CORE_SERIAL if CNT or SP may have.
_Static_assert(CIA_CORE_CRA(0x04) >> 13 == CIA_P_RELOAD && CIA_CORE_CRB(0x04) >> 5 == CIA_CORE_B(CIA_P_RELOAD),
               "OUTMODE to RELOAD");

CIA_INLINE unsigned cia_core_clock(cia_core_t *k, cia_t *cia, uint32_t step) {
    const uint32_t p = k->pipes;
    uint32_t n = k->feed | ((p & CIA_CORE_BOTH(CIA_P_COUNT2 | CIA_P_FLOAD)) << 1) | step;
    uint32_t c = cia_core_count(k->counters, (p >> 1) & CIA_CORE_BOTH(1u));
    unsigned chg = 0;
    uint32_t fresh = 0;
    bool check = false;
    if (p & (CIA_CORE_BOTH(CIA_P_RELOAD) | CIA_CORE_P_SERIAL | CIA_CORE_P_IRQ | CIA_CORE_P_CHECK)) {
        // The reload lasts into the cycle after the underflow. Timer B may
        // count timer A's: RELOAD to COUNT3.
        if (p & CIA_P_RELOAD) {
            c = cia_core_load_a(c, k->latches);
            n |= k->b_counts << 12;
        }
        if (p & CIA_CORE_B(CIA_P_RELOAD)) {
            c = cia_core_load_b(c, k->latches);
        }
        if (p & CIA_CORE_P_SERIAL) {
            cia->sdr_full = false;
            k->sr_out = (k->sr_out & (CIA_CORE_CNT | CIA_CORE_SP)) | (16u * CIA_CORE_SR_ONE) | ((uint32_t)cia->sdr << 24);
        }
        if (p & CIA_CORE_P_IRQ) {
            k->ctrl |= CIA_CORE_IRQ;
        }
        check = p & CIA_CORE_P_CHECK;
    }
    if ((n & CIA_P_COUNT3) && !(c & 0xFFFFu)) {
        // Timer A underflows.
        c = cia_core_load_a(c, k->latches);
        n = (n & ~(uint32_t)CIA_P_COUNT3) | CIA_P_RELOAD;
        k->toggles ^= CIA_P_RELOAD;
        fresh = CIA_CORE_ICR(CIA_INT_TA);
        if ((k->feed | p) & CIA_P_ONESHOT0) {
            k->ctrl &= ~CIA_CORE_CRA(0x01);
            k->feed &= ~(uint32_t)CIA_P_COUNT2;
            n &= ~(uint32_t)CIA_P_COUNT2;
        }
        // The serial port, in output mode, shifts.
        if (__builtin_expect((k->ctrl & CIA_CORE_CRA(0x40)) && (k->sr_out & CIA_CORE_SR_LEFT), 0)) {
            k->sr_out = cia_core_shift_out(k->sr_out);
            chg = CIA_CORE_SERIAL;
            if (!(k->sr_out & CIA_CORE_SR_LEFT)) {
                fresh |= CIA_CORE_ICR(CIA_INT_SP);
                if (cia->sdr_full) {
                    n |= CIA_CORE_P_SERIAL;
                }
            }
        }
        check = true;
    }
    if ((n & CIA_CORE_B(CIA_P_COUNT3)) && !(c >> 16)) {
        c = cia_core_load_b(c, k->latches);
        n = (n & ~CIA_CORE_B(CIA_P_COUNT3)) | CIA_CORE_B(CIA_P_RELOAD);
        k->toggles ^= CIA_CORE_B(CIA_P_RELOAD);
        fresh |= CIA_CORE_ICR(CIA_INT_TB);
        if ((k->feed | p) & CIA_CORE_B(CIA_P_ONESHOT0)) {
            k->ctrl &= ~CIA_CORE_CRB(0x01);
            k->feed &= ~CIA_CORE_B(CIA_P_COUNT2);
            n &= ~CIA_CORE_B(CIA_P_COUNT2);
            k->b_counts = 0;
        }
        check = true;
    }
    if (p & CIA_CORE_BOTH(CIA_P_LOAD1)) {
        if (p & CIA_P_LOAD1) {
            c = cia_core_load_a(c, k->latches);
            n &= ~(uint32_t)CIA_P_COUNT3;
        }
        if (p & CIA_CORE_B(CIA_P_LOAD1)) {
            c = cia_core_load_b(c, k->latches);
            n &= ~CIA_CORE_B(CIA_P_COUNT3);
        }
    }
    k->ctrl |= fresh;
    k->fresh = fresh;
    // ICR bit 7: one cycle after the source (6526), or with it (8521).
    if (check && (k->ctrl & k->mask) && !(k->ctrl & CIA_CORE_IRQ)) {
        if (k->irq_now) {
            k->ctrl |= CIA_CORE_IRQ;
        } else {
            n |= CIA_CORE_P_IRQ;
        }
    }
    k->counters = c;
    k->pipes = n;
    // PB6, PB7: a pulse while RELOAD is set, or a toggle at each underflow.
    const uint32_t ctrl = k->ctrl;
    const uint32_t toggling = ((ctrl >> 13) & CIA_P_RELOAD) | ((ctrl >> 5) & CIA_CORE_B(CIA_P_RELOAD));
    if (((n ^ p) | (n & toggling)) & k->on_pb) {
        chg |= CIA_CORE_LEVELS;
    }
    return chg;
}

// The clock before the access (#247): the bus loop starts on a cycle at the
// PHI2 rise, but learns its access only later. In most cycles the access
// can follow cia_core_clock(): if the cycle has
// no CNT or ~FLAG edge and no timer reloads in it (cia_core_clock_first()),
// - a write goes late anyway (cia_core_write_late(), with cia_core_before()
//   from before the clock): cia_core_write_first() names a write only in a
//   cycle with a reload or a rising CNT edge;
// - the effects of a read of TOD have nothing to do with the clock;
// - a read of ICR takes cia_core_read_icr_late().
CIA_INLINE bool cia_core_clock_first(const cia_core_t *k) {
    return !(k->pipes & CIA_CORE_BOTH(CIA_P_RELOAD));
}

// A read of ICR after cia_core_clock(), with the result of the read before
// it (cia_core_read_effects() and then the clock): the flags that the clock
// set stay, and they alone may start the interrupt.
CIA_INLINE void cia_core_read_icr_late(cia_core_t *k) {
    const uint32_t fresh = k->fresh;
    k->ctrl = (k->ctrl & ~CIA_CORE_ICR(0xFF)) | fresh;
    k->pipes &= ~CIA_CORE_P_IRQ;
    if (fresh & k->mask) {  // a flag is set only with an underflow, which checks
        if (k->irq_now) {
            k->ctrl |= CIA_CORE_IRQ;
        } else {
            k->pipes |= CIA_CORE_P_IRQ;
        }
    }
}

// Output mode: the CIA drives CNT and SP, as CIA_CORE_CNT and CIA_CORE_SP in
// sr_out say. In input mode it leaves them alone.
CIA_INLINE bool cia_core_serial_drives(const cia_core_t *k) { return k->ctrl & CIA_CORE_CRA(0x40); }

// The port output levels: cia_pa_out(), and cia_pb_out() << 8.
CIA_INLINE uint32_t cia_core_levels(const cia_core_t *k) {
    uint32_t v = k->ports;
    if (k->on_pb) {
        const uint32_t ctrl = k->ctrl;
        if (ctrl & CIA_CORE_CRA(0x02)) {  // PB6: bit 14
            const uint32_t t = (ctrl & CIA_CORE_CRA(0x04)) ? k->toggles : k->pipes;
            v = (v & ~0x4000u) | ((t & CIA_P_RELOAD) << 9);
        }
        if (ctrl & CIA_CORE_CRB(0x02)) {  // PB7: bit 15
            const uint32_t t = (ctrl & CIA_CORE_CRB(0x04)) ? k->toggles : k->pipes;
            v = (v & ~0x8000u) | ((t & CIA_CORE_B(CIA_P_RELOAD)) >> 6);
        }
    }
    return v;
}

// Image words 0 and 2; 1 is counters, 3 is ctrl. Little endian, register 4n
// in bits 0 to 7.
// ports: what PRA and PRB read.
CIA_INLINE uint32_t cia_core_ports_word(const cia_t *cia, uint32_t ports) {
    uint16_t ddr;
    memcpy(&ddr, &cia->ddra, sizeof(ddr));  // one load
    return ports | ((uint32_t)ddr << 16);
}
CIA_INLINE uint32_t cia_core_tod_word(const cia_t *cia) {
    uint32_t w;
    memcpy(&w, cia->tod_latched ? cia->tod_latch : cia->tod, sizeof(w));
    return w;
}

#ifdef __cplusplus
}
#endif

#endif
