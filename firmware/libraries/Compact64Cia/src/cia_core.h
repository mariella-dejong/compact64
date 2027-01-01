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
// Per cycle, in this order: one access at most (cia_core_read_effects() or
// cia_core_write()), the CNT and ~FLAG edges (cia_core_cnt(),
// cia_core_flag()), cia_core_clock(), a TOD edge (cia_core_tod()). ~IRQ in
// the next cycle is bit 7 of ICR before all of that (cia_core_irq()). The
// result is the same as that of cia6526.c, where TOD comes before the clock.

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
    uint32_t b_counts;  // timer B's COUNT2 if it counts timer A's underflows
    uint32_t toggles;   // PB6, PB7 toggle flip-flops, in the place of RELOAD
    uint32_t ports;     // cia_pa_out(), and cia_pb_out() << 8, without the timers
    uint32_t on_pb;     // RELOAD of the timers shown on PB6, PB7 (PBON)
    uint32_t sr_in;     // the bits shifted in so far, below a 1
    uint32_t sr_out;    // output mode: CIA_CORE_CNT, CIA_CORE_SP, CIA_CORE_TX_*
} cia_core_t;

// More bits in pipes: what the next clock has to do besides the timers.
#define CIA_CORE_P_IRQ 0x200u     // ICR bit 7 is set
#define CIA_CORE_P_CHECK 0x400u   // a source or the mask changed: may start the interrupt
#define CIA_CORE_P_ICR_READ 0x04000000u  // ICR is read in this cycle (only with CIA_TIMER_B_BUG)
// Serial output (cia_core_serial_out()), T_* in cia6526.c. T_COUNTED is DONE
// for the eighth bit and FELL, for which the clock has nothing to do, before.
#define CIA_CORE_P_TX_WRITTEN 0x100u  // SDR was written
#define CIA_CORE_P_TX_TOGGLE 0x800u
#define CIA_CORE_P_TX_HELD 0x1000u
#define CIA_CORE_P_TX_CNT 0x2000u
#define CIA_CORE_P_TX_DONE 0x4000u
#define CIA_CORE_P_TX_NEXT 0x8000u
#define CIA_CORE_P_TX_LOAD 0x01000000u  // SDR was written in the cycle before
#define CIA_CORE_P_TX_FELL 0x02000000u
#define CIA_CORE_P_TX 0x0100F900u       // any but FELL

#define CIA_CORE_B(x) ((uint32_t)(x) << 16)  // timer B's half
#define CIA_CORE_BOTH(x) ((uint32_t)(x) * 0x00010001u)
#define CIA_CORE_ICR(x) ((uint32_t)(x) << 8)  // in ctrl
#define CIA_CORE_IRQ CIA_CORE_ICR(0x80)
#define CIA_CORE_CRA(x) ((uint32_t)(x) << 16)
#define CIA_CORE_CRB(x) ((uint32_t)(x) << 24)

// sr_out: the levels on CNT and SP where the pins are (c64cia_pins.h), the
// state of the transfer as in cia_t, and from bit 24 up the bits to go.
#define CIA_CORE_CNT 0x1000u
#define CIA_CORE_SP 0x2000u
#define CIA_CORE_TX_CLK 0x10000u     // tx_clk
#define CIA_CORE_TX_ACTIVE 0x20000u  // tx_active
#define CIA_CORE_TX_FULL 0x40000u    // sdr_full
#define CIA_CORE_TX_ONE 0x100000u    // sr_count, bits 20 to 22
#define CIA_CORE_TX_COUNT 0x700000u
#define CIA_CORE_TX_KEEP (CIA_CORE_TX_CLK | CIA_CORE_TX_ACTIVE | CIA_CORE_TX_FULL | CIA_CORE_TX_COUNT)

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
void cia_core_tod_prepare(cia_t *cia);
// The serial port in output mode, in a clock with something to do for it: p
// is pipes. Returns what goes into pipes (CIA_CORE_P_TX), with bit 0 set if
// CNT or SP may have changed and bit 1 for the interrupt.
uint32_t cia_core_serial_out(cia_core_t *k, uint32_t p);
// CRA bit 6 changes: the end of any transfer. Returns 1 if that sets the
// interrupt.
uint32_t cia_core_serial_dir(cia_core_t *k);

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
        k->pipes = (k->pipes & ~CIA_CORE_P_IRQ) | (CIA_TIMER_B_BUG ? CIA_CORE_P_ICR_READ : 0);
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

// A write to a port register (0 to 3). The clock does nothing with them, so
// this may also come after it. Returns what changed (CIA_CORE_*).
CIA_INLINE unsigned cia_core_write_port(cia_core_t *k, cia_t *cia, unsigned reg, uint32_t d) {
    switch (reg) {
    case CIA_PRA:
        cia->pra = (uint8_t)d;
        break;
    case CIA_PRB:
        cia->prb = (uint8_t)d;
        break;
    case CIA_DDRA:
        cia->ddra = (uint8_t)d;
        break;
    default:
        cia->ddrb = (uint8_t)d;
        break;
    }
    cia_core_ports(k, cia);
    return CIA_CORE_PORTS | CIA_CORE_LEVELS | ((reg & 1u) ? 0 : CIA_CORE_PORT_A);
}
_Static_assert(!(CIA_PRA & 1u) && !(CIA_DDRA & 1u) && (CIA_PRB & 1u) && (CIA_DDRB & 1u), "port A: even");

// Any other write, before the edges and the clock. cnt: the CNT pin in this
// cycle. Returns what changed (CIA_CORE_*).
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
    case CIA_SDR:
        k->ctrl = (k->ctrl & ~0xFFu) | d;
        if (k->ctrl & CIA_CORE_CRA(0x40)) {
            k->pipes |= CIA_CORE_P_TX_WRITTEN;
        }
        return 0;
    case CIA_ICR:
        if (d & 0x80u) {
            k->mask |= CIA_CORE_ICR(d & 0x1Fu);
        } else {
            k->mask &= ~CIA_CORE_ICR(d);
        }
        k->pipes |= CIA_CORE_P_CHECK;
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
            if (cia_core_serial_dir(k)) {
                k->ctrl |= CIA_CORE_ICR(CIA_INT_SP);
                k->pipes |= CIA_CORE_P_CHECK;
            }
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
        k->b_counts = ((d & 0x41u) == 0x41u && (cnt || !(d & 0x20u))) ? CIA_CORE_B(CIA_P_COUNT2) : 0;
        k->ctrl = (old & ~CIA_CORE_CRB(0xFF)) | CIA_CORE_CRB(d);
        const uint32_t on_pb = k->on_pb;
        k->on_pb = (on_pb & 0xFFFFu) | ((d & 0x02u) << 20);
        cia->tb.cr = (uint8_t)d;  // ALARM
        return (on_pb | k->on_pb) ? CIA_CORE_LEVELS : 0;
    }
    default:  // TOD
        k->ctrl |= CIA_CORE_ICR(cia_core_tod_write(cia, reg, (uint8_t)d));
        k->pipes |= CIA_CORE_P_CHECK;
        return CIA_CORE_TOD;
    }
}

// A write whose data may still change: cia_core_t is what cia_core_write()
// (not of TOD), cia_core_cnt(), cia_core_flag() and cia_core_clock() change,
// so a copy of it lets them be done again with other data. Not cia_t's copies
// of CRA and CRB: the write itself sets them, again.
CIA_INLINE bool cia_core_can_redo(unsigned reg) { return (reg & 0xCu) != CIA_TOD10; }
_Static_assert(CIA_TOD10 == 8 && CIA_TODHR == 11, "the TOD registers");

// A TOD pin edge. After the clock, and after any write. Returns the image
// words it changed.
CIA_INLINE unsigned cia_core_tod(cia_core_t *k, cia_t *cia) {
    // As cia_tod_tick(): most edges only move its divider.
    if (cia->tod_stopped) {
        return 0;
    }
    const uint32_t div = cia->tod_div;
    if (div != ((k->ctrl & CIA_CORE_CRA(0x80)) ? 4u : 5u)) {
        cia->tod_div = div == 5u ? 0 : (uint8_t)(div + 1u);
        return 0;
    }
    if (__builtin_expect(cia->tod_next_ok, 1)) {
        // Worked out before (cia_core_tod_prepare()): with the carries this
        // took too long for one cycle at 110 % PAL.
        memcpy(cia->tod, &cia->tod_next, sizeof(cia->tod));
        cia->tod_div = 0;
        cia->tod_next_ok = false;
        const bool match = cia->tod_next_match, before = cia->tod_match;
        cia->tod_match = match;
        if (!match || before) {
            return CIA_CORE_TOD;
        }
        k->ctrl |= CIA_CORE_ICR(CIA_INT_ALARM);
    } else {
        k->ctrl |= CIA_CORE_ICR(cia_core_tod_edge(cia));
    }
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
CIA_INLINE uint32_t cia_core_cnt(cia_core_t *k, bool cnt, bool sp) {
    const uint32_t ctrl = k->ctrl;
    if ((ctrl & CIA_CORE_CRB(0x61)) == CIA_CORE_CRB(0x61)) {
        k->b_counts = cnt ? CIA_CORE_B(CIA_P_COUNT2) : 0;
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

CIA_INLINE unsigned cia_core_clock(cia_core_t *k, uint32_t step) {
    const uint32_t p = k->pipes;
    uint32_t ctrl = k->ctrl;  // stored once, at the end
    uint32_t n = k->feed | ((p & CIA_CORE_BOTH(CIA_P_COUNT2 | CIA_P_FLOAD)) << 1) | step;
    uint32_t c = cia_core_count(k->counters, (p >> 1) & CIA_CORE_BOTH(1u));
    unsigned chg = 0;
    // Not in the branch below, which a write that only sets this would take.
    uint32_t check = p & CIA_CORE_P_CHECK;
    if (p & (CIA_CORE_BOTH(CIA_P_RELOAD) | CIA_CORE_P_TX | CIA_CORE_P_IRQ)) {
        uint32_t tx = p & CIA_CORE_P_TX;
        // The reload lasts into the cycle after the underflow.
        if (p & CIA_P_RELOAD) {
            c = cia_core_load_a(c, k->latches);
            tx |= k->sr_out & (CIA_CORE_TX_ACTIVE | CIA_CORE_TX_CLK);
        }
        if (p & CIA_CORE_B(CIA_P_RELOAD)) {
            c = cia_core_load_b(c, k->latches);
        }
        if (__builtin_expect(tx != 0, 0)) {
            // Serial output.
            const uint32_t r = cia_core_serial_out(k, p);
            n |= r & ~3u;
            if (r & 1u) {
                chg = CIA_CORE_SERIAL;
            }
            if (r & 2u) {
                ctrl |= CIA_CORE_ICR(CIA_INT_SP);
                check = 1u;
            }
        }
        if (p & CIA_CORE_P_IRQ) {
            ctrl |= CIA_CORE_IRQ;
        }
    }
    if ((n & CIA_P_COUNT3) && !(c & 0xFFFFu)) {
        // Timer A underflows.
        c = cia_core_load_a(c, k->latches);
        // Timer B may count this, in the next clock: COUNT2 to COUNT3.
        n = (n & ~(uint32_t)CIA_P_COUNT3) | CIA_P_RELOAD | k->b_counts;
        k->toggles ^= CIA_P_RELOAD;
        ctrl |= CIA_CORE_ICR(CIA_INT_TA);
        if ((k->feed | p) & CIA_P_ONESHOT0) {
            ctrl &= ~CIA_CORE_CRA(0x01);
            k->feed &= ~(uint32_t)CIA_P_COUNT2;
            n &= ~(uint32_t)CIA_P_COUNT2;
        }
        check = 1u;
    }
    if ((n & CIA_CORE_B(CIA_P_COUNT3)) && !(c >> 16)) {
        c = cia_core_load_b(c, k->latches);
        n = (n & ~CIA_CORE_B(CIA_P_COUNT3)) | CIA_CORE_B(CIA_P_RELOAD);
        k->toggles ^= CIA_CORE_B(CIA_P_RELOAD);
        if (CIA_TIMER_B_BUG && __builtin_expect((p & CIA_CORE_P_ICR_READ) && !k->irq_now, 0)) {
            // The "timer B bug" of the 6526: the interrupt, without the flag.
            if (k->mask & CIA_CORE_ICR(CIA_INT_TB)) {
                n |= CIA_CORE_P_IRQ;
            }
        } else {
            ctrl |= CIA_CORE_ICR(CIA_INT_TB);
        }
        if ((k->feed | p) & CIA_CORE_B(CIA_P_ONESHOT0)) {
            ctrl &= ~CIA_CORE_CRB(0x01);
            k->feed &= ~CIA_CORE_B(CIA_P_COUNT2);
            n &= ~CIA_CORE_B(CIA_P_COUNT2);
            k->b_counts = 0;
        }
        check = 1u;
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
    // ICR bit 7: one cycle after the source (6526), or with it (8521).
    if (check && (ctrl & k->mask) && !(ctrl & CIA_CORE_IRQ)) {
        if (k->irq_now) {
            ctrl |= CIA_CORE_IRQ;
        } else {
            n |= CIA_CORE_P_IRQ;
        }
    }
    k->counters = c;
    k->pipes = n;
    k->ctrl = ctrl;
    // PB6, PB7: a pulse while RELOAD is set, or a toggle at each underflow.
    const uint32_t toggling = ((ctrl >> 13) & CIA_P_RELOAD) | ((ctrl >> 5) & CIA_CORE_B(CIA_P_RELOAD));
    if (((n ^ p) | (n & toggling)) & k->on_pb) {
        chg |= CIA_CORE_LEVELS;
    }
    return chg;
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
