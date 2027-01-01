// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The electronics of a 1541, see drive1541.h.
//
// How the cycles are counted. An instruction that starts at cycle S and is
// followed by the next at cycle T has its accesses in S to T-1. What an access
// in cycle c does to a 6522 (a write, a flag cleared by a read) holds from
// cycle c+1 on.
//   - IRQ: the 6502 looks at it in cycle T-2, with the I flag as it is then
//     (so CLI, SEI and PLP act one instruction late), and in T-3 after a taken
//     branch without a page crossing.
//   - Timer N written in cycle W: reads N in W+1, 0 in W+N+1 and $FFFF in
//     W+N+2. The flag and IRQ are set in that cycle; the data sheet's N + 1.5
//     cycles end in its middle.
//   - CA1, SO: an edge in cycle e sets the flag in e+1. A branch on V looks at
//     the end of its second cycle.
//
// What the data sheets leave open, and what this model does:
//   - Timer 1 in one-shot mode: the text says that the counter goes on counting
//     down, the timing diagram shows that it starts again from the latches.
//     Here it starts again, without a flag.
//   - A flag set in the same cycle in which a read or write clears it is lost
//     for the timers and kept for CA1.
//   - A latch written in the cycle in which timer 1 reloads counts already.
//   - V written by an instruction that ends as SO sets it: SO wins.
// VICE has the first, the second for the timers and the third in the same way, and
// says that test programs on real drives agree. For CA1 and for V no source was found.
// Not modelled: shifting of the shift register (a plain register here), the
// pulse output modes of CA2 and CB2 (they stay high), CA2 and CB2 as
// interrupt inputs (nothing is connected), and the length of the byte ready
// pulse (both edges of CA1 count as the same moment). A BVC, BVS or PHP that itself
// lies in a 6522's registers may see SO a cycle early. Reading where no chip
// answers gives the high byte of the address, which is what an absolute
// address leaves on the bus.

#include "drive1541.h"

#include <string.h>

// On the RP2350 all of this has to run from SRAM.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040) || defined(D1541_TARGET)
// The switches must not become tables in flash.
#pragma GCC optimize("O2", "no-tree-switch-conversion")
#define FAST(name) __attribute__((noinline, section(".time_critical." #name))) name
#define TABLE __attribute__((section(".data.d1541_ops")))
#else
#define FAST(name) name
#define TABLE
#endif

// The host test records every bus cycle with this, also those that nobody
// could see; the firmware leaves them out.
#ifndef D1541_TRACE
#define D1541_TRACE(d, cycle, addr, write, value) ((void)0)
#define D1541_TRACING 0
#else
#define D1541_TRACING 1
#endif

// For speed.py: the cycle of every opcode.
#ifndef D1541_FETCH
#define D1541_FETCH(cycle) ((void)0)
#else
void D1541_FETCH(uint32_t cycle);
#endif

#define INLINE static inline __attribute__((always_inline))
#define LIKELY(x) __builtin_expect(!!(x), 1)
#define UNLIKELY(x) __builtin_expect(!!(x), 0)
// Cycle a is b or later.
#define REACHED(a, b) ((int32_t)((a) - (b)) >= 0)

#define D1541_AHEAD 16u           // default of d1541_t.ahead
#define QUIET_MAX 0x100000u       // cycle numbers must stay comparable

// Flags in IFR and IER.
#define IFR_CA1 0x02u
#define IFR_CA2 0x01u
#define IFR_SR 0x04u
#define IFR_CB 0x18u
#define IFR_T2 0x20u
#define IFR_T1 0x40u

#define ACR_PA_LATCH 0x01u
#define ACR_T2_PULSES 0x20u
#define ACR_T1_FREE 0x40u
#define ACR_T1_PB7 0x80u

#define FLAG_I 0x04u
#define FLAG_D 0x08u

// ---- 6522 -------------------------------------------------------------------

// Brings the timers' flags up to cycle c, that cycle included.
static void FAST(via_timers)(d1541_via_t *v, uint32_t c) {
    if (REACHED(c, v->t1_end)) {
        const uint32_t period = v->t1_latch + 2u;
        uint32_t more = c - v->t1_end;
        more = more < period ? 0u : more / period;
        if (v->acr & ACR_T1_FREE) {
            v->ifr |= IFR_T1;
            v->pb7 ^= !(more & 1u);
        } else if (v->t1_armed) {
            v->ifr |= IFR_T1;
            v->t1_armed = false;
            v->pb7 = true;
        }
        v->t1_last = v->t1_end + more * period;
        v->t1_end = v->t1_last + period;
    }
    if (v->t2_armed && !(v->acr & ACR_T2_PULSES) && REACHED(c, v->t2_end)) {
        v->ifr |= IFR_T2;
        v->t2_armed = false;
    }
}

// Sets irq_on and irq_at after a change that holds from cycle c on: when IRQ
// goes low next, if nothing else happens.
static void FAST(via_irq)(d1541_via_t *v, uint32_t c) {
    if (v->ifr & v->ier) {
        if (!v->irq_on || !REACHED(c, v->irq_at)) {
            v->irq_at = c;
        }
        v->irq_on = true;
        return;
    }
    v->irq_on = false;
    if ((v->ier & IFR_T1) && (v->t1_armed || (v->acr & ACR_T1_FREE))) {
        v->irq_at = v->t1_end;
        v->irq_on = true;
    }
    if ((v->ier & IFR_T2) && v->t2_armed && !(v->acr & ACR_T2_PULSES) &&
        (!v->irq_on || !REACHED(v->t2_end, v->irq_at))) {
        v->irq_at = v->t2_end;
        v->irq_on = true;
    }
}

INLINE bool via_irq_in(const d1541_via_t *v, uint32_t c) {
    return v->irq_on && REACHED(c, v->irq_at);
}

// IRQ of either 6522 in cycle c.
INLINE bool irq_in(const d1541_t *d, uint32_t c) {
    return via_irq_in(&d->via[0], c) || via_irq_in(&d->via[1], c);
}

// The active edge of CA1 in cycle c. The timers may be behind: via_irq() finds
// them in the past then.
INLINE void via_ca1(d1541_via_t *v, uint32_t c, uint8_t pa) {
    if (!(v->ifr & IFR_CA1)) {
        v->pa_latch = pa;  // stays until the flag is cleared
    }
    v->ca2_low = false;
    v->ifr |= IFR_CA1;
    if (v->ier & IFR_CA1) {
        via_irq(v, c + 1u);
    }
}

// CA2 or CB2 as an output, from its three bits of PCR.
INLINE bool c2_low(uint32_t mode, bool handshake) {
    return mode == 6u || (mode == 4u && handshake);
}

static uint8_t FAST(via_read)(d1541_via_t *v, uint32_t reg, uint32_t c) {
    uint32_t t1 = c == v->t1_last ? 0xFFFFu : v->t1_end - 1u - c;
    uint32_t t2 = v->acr & ACR_T2_PULSES ? v->t2_held : v->t2_end - 1u - c;
    switch (reg) {
    case 2: return v->ddrb;
    case 3: return v->ddra;
    case 4:
        v->ifr &= (uint8_t)~IFR_T1;
        return (uint8_t)t1;
    case 5: return (uint8_t)(t1 >> 8);
    case 6: return (uint8_t)v->t1_latch;
    case 7: return (uint8_t)(v->t1_latch >> 8);
    case 8:
        v->ifr &= (uint8_t)~IFR_T2;
        return (uint8_t)t2;
    case 9: return (uint8_t)(t2 >> 8);
    case 10:
        v->ifr &= (uint8_t)~IFR_SR;
        return v->sr;
    case 11: return v->acr;
    case 12: return v->pcr;
    case 13: return (uint8_t)(v->ifr | (v->ifr & v->ier ? 0x80u : 0u));
    default: return (uint8_t)(v->ier | 0x80u);  // 14
    }
}

static void FAST(via_write)(d1541_via_t *v, uint32_t reg, uint32_t c, uint8_t value) {
    switch (reg) {
    case 0:
        v->orb = value;
        v->cb2_low = true;
        break;
    case 1:
        v->ca2_low = true;
        v->ora = value;
        break;
    case 15: v->ora = value; break;
    case 2: v->ddrb = value; break;
    case 3: v->ddra = value; break;
    case 5:
        v->t1_latch = (uint16_t)((v->t1_latch & 0xFFu) | (uint32_t)value << 8);
        v->ifr &= (uint8_t)~IFR_T1;
        v->t1_armed = true;
        v->pb7 = false;
        v->t1_last = c;
        v->t1_end = c + v->t1_latch + 2u;
        break;
    case 4:
    case 6:
    case 7:
        if (reg == 7u) {
            v->t1_latch = (uint16_t)((v->t1_latch & 0xFFu) | (uint32_t)value << 8);
            v->ifr &= (uint8_t)~IFR_T1;
        } else {
            v->t1_latch = (uint16_t)((v->t1_latch & 0xFF00u) | value);
        }
        if (c == v->t1_last) {  // it reloads in this cycle
            v->t1_end = c + v->t1_latch + 2u;
        }
        break;
    case 8: v->t2_latch = value; break;
    case 9:
        v->ifr &= (uint8_t)~IFR_T2;
        v->t2_armed = true;
        v->t2_held = (uint16_t)(v->t2_latch | (uint32_t)value << 8);
        v->t2_end = c + v->t2_held + 2u;
        break;
    case 10:
        v->sr = value;
        v->ifr &= (uint8_t)~IFR_SR;
        break;
    case 11:
        if ((v->acr ^ value) & ACR_T2_PULSES) {
            if (value & ACR_T2_PULSES) {
                v->t2_held = (uint16_t)(v->t2_end - 2u - c);  // as in cycle c+1
            } else {
                v->t2_end = c + 2u + v->t2_held;
            }
        }
        v->acr = value;
        break;
    case 12: v->pcr = value; break;
    case 13: v->ifr &= (uint8_t)~value; break;
    case 14:
        if (value & 0x80u) {
            v->ier |= value & 0x7Fu;
        } else {
            v->ier &= (uint8_t)~value;
        }
        break;
    default: break;
    }
}

// Port B as the 6502 reads it: outputs come from the register.
INLINE uint8_t via_port_b(const d1541_via_t *v, uint32_t pins) {
    uint32_t value = (v->orb & v->ddrb) | (pins & ~(uint32_t)v->ddrb);
    if ((v->acr & ACR_T1_PB7) && (v->ddrb & 0x80u)) {
        value = (value & 0x7Fu) | (v->pb7 ? 0x80u : 0u);
    }
    return (uint8_t)value;
}

// ---- The disk side ----------------------------------------------------------

// The BYTE READY signal passes only while CA2 of VIA 2 (SOE) is high. It goes to
// CA1 of VIA 2 and to SO of the 6502.
INLINE bool soe(const d1541_via_t *v) {
    return !c2_low(v->pcr >> 1 & 7u, v->ca2_low);
}

// Port A of VIA 2: the shift register, or the 6522 where it drives the pins.
INLINE uint8_t head_pins(const d1541_t *d) {
    const d1541_via_t *v = &d->via[1];
    return (uint8_t)((v->ora & v->ddra) | (d->disk.data & ~v->ddra));
}

// Moves the disk on to cycle c, that cycle included.
static void FAST(disk_to)(d1541_t *d, uint32_t c) {
    while (!REACHED(d->disk_at, c)) {
        uint32_t n = c - d->disk_at;
        if (n > d->disk.quiet + 1u) {
            n = d->disk.quiet + 1u;
        }
        d->disk.cycles = n;
        d->disk_at += n;
        d->hooks.disk(d->hooks.ctx, &d->disk);
        if (d->disk.quiet > QUIET_MAX) {
            d->disk.quiet = QUIET_MAX;
        }
        if (d->disk.byte_ready && soe(&d->via[1])) {
            d->v = 1;
            d->so_at = d->disk_at;
            via_ca1(&d->via[1], d->disk_at, head_pins(d));
        }
        d->disk_next = d->disk_at + d->disk.quiet + 1u;
    }
}

// The signals of VIA 2 after a write to it. The disk is at the cycle of the write.
static void FAST(disk_inputs)(d1541_t *d) {
    const d1541_via_t *v = &d->via[1];
    const uint32_t pb = v->orb | (uint8_t)~v->ddrb;  // an open input counts as high
    const uint8_t phase = (uint8_t)(pb & 3u), motor = (uint8_t)(pb >> 2 & 1u);
    const uint8_t density = (uint8_t)(pb >> 5 & 3u), out = (uint8_t)(v->ora | ~v->ddra);
    const uint8_t writing = c2_low(v->pcr >> 5 & 7u, v->cb2_low);
    d->led = pb >> 3 & 1u;
    if (phase != d->disk.phase || motor != d->disk.motor || density != d->disk.density ||
        out != d->disk.out || writing != d->disk.writing) {
        d->disk.phase = phase;
        d->disk.motor = motor;
        d->disk.density = density;
        d->disk.out = out;
        d->disk.writing = writing;
        d->disk.quiet = 0;
        d->disk_next = d->disk_at + 1u;
    }
}

// ---- The serial bus ---------------------------------------------------------

INLINE uint32_t recorded(const d1541_t *d, uint32_t c) {
    return d->ring[(c + d->ring_at) % D1541_RING] ^ d->flip;
}

// The lines in cycle c.
INLINE uint32_t lines_in(d1541_t *d, uint32_t c) {
    if (d->ring && REACHED(d->seen, c)) {
        return recorded(d, c);
    }
    return d->hooks.sync(d->hooks.ctx, c);
}

// Whether ATN stayed as it is up to cycle c. With a record, in each of the cycles,
// four at a time; without one, in cycle c.
INLINE bool atn_quiet(d1541_t *d, uint32_t c) {
    if (!d->ring) {
        return (d->hooks.sync(d->hooks.ctx, c) & D1541_ATN) == d->atn;
    }
    if (!REACHED(d->seen, c)) {
        (void)d->hooks.sync(d->hooks.ctx, c);
    }
    const uint32_t same = ((d->atn ^ d->flip) & D1541_ATN) * 0x01010101u;
    uint32_t at = d->atn_at + 1u;
    for (int32_t n = (int32_t)(c - d->atn_at); n > 0;) {
        const uint32_t i = (at + d->ring_at) % D1541_RING;
        uint32_t four, mask = 0x01010101u * D1541_ATN;
        int32_t step = 4;
        if (LIKELY(i <= D1541_RING - 4u)) {
            __builtin_memcpy(&four, d->ring + i, 4);  // the first is the lowest byte
            if (n < 4) {
                mask >>= 8 * (4 - n);
            }
        } else {
            four = d->ring[i];
            mask = D1541_ATN;
            step = 1;
        }
        if ((four ^ same) & mask) {
            return false;
        }
        at += (uint32_t)step;
        n -= step;
    }
    return true;
}

static void FAST(atn_edge)(d1541_t *d, uint32_t c) {
    d->atn = !d->atn;
    if (d->atn == (d->via[0].pcr & 1u)) {
        via_ca1(&d->via[0], c, 0xFFu);
    }
}

// Looks at ATN up to cycle c, unless it has been looked at later already. It goes
// inverted to CA1 of VIA 1.
static void FAST(atn_to)(d1541_t *d, uint32_t c) {
    if (REACHED(d->atn_at, c)) {
        return;
    }
    if (!atn_quiet(d, c)) {
        if (d->ring) {
            for (uint32_t at = d->atn_at + 1u; at != c + 1u; at++) {
                if ((recorded(d, at) & D1541_ATN) != d->atn) {
                    atn_edge(d, at);
                }
            }
        } else {
            atn_edge(d, c);
        }
    }
    d->atn_at = c;
    d->sync_next = c + d->ahead;
}

static void FAST(bus_outputs)(d1541_t *d, uint32_t c) {
    const d1541_via_t *v = &d->via[0];
    const uint32_t pb = v->orb | (uint8_t)~v->ddrb;
    const uint8_t out = (uint8_t)((pb >> 2 & D1541_OUT_CLK) | (pb << 1 & D1541_OUT_DATA) |
                                  (pb >> 1 & D1541_OUT_ATNA));
    if (out != d->out) {
        d->out = out;
        d->hooks.pull(d->hooks.ctx, c, out);
    }
}

// Port B of VIA 1 in cycle c. The drive sees its own pulls.
INLINE uint8_t bus_pins(d1541_t *d, uint32_t c) {
    uint32_t lines = lines_in(d, c);
    lines |= d1541_pulls(d->out, (uint8_t)lines);
    return (uint8_t)((lines & D1541_ATN) << 7 | (uint32_t)d->jumpers << 5 | 0x1Au |
                     (lines & D1541_CLK) << 1 | (lines & D1541_DATA) >> 2);
}

// ---- The 6522s on the 6502's bus --------------------------------------------

// Before an access in cycle c: remembers IRQ for the 6502, and brings everything
// up to date as it is before the end of that cycle. After it, the 6502's loop
// has to look at the events again.
static d1541_via_t *FAST(io_begin)(d1541_t *d, uint32_t n, uint32_t c) {
    d1541_via_t *v = &d->via[n];
    if (REACHED(c - 1u, d->disk_next)) {  // for VIA 1 too: the disk may interrupt
        disk_to(d, c - 1u);
    }
    const bool again = d->acc && d->acc_at == c - 1u;
    d->acc = !(d->id & FLAG_I);
    if (d->acc) {
        // ATN's edge is as exact as the looks at it: for IRQ in both cycles, look
        // at both cycles before.
        const bool atn_irq = d->via[0].ier & ~d->via[0].ifr & IFR_CA1;
        if (atn_irq) {
            atn_to(d, c - 2u);
        }
        // Two cycles back matters only to a branch that runs from a 6522's
        // registers, and then each of its cycles is an access.
        const uint32_t before = again ? d->acc_irq & 3u : irq_in(d, c - 1u);
        if (atn_irq) {
            atn_to(d, c - 1u);
        }
        d->acc_irq = (uint8_t)(before << 1 | irq_in(d, c));
        d->acc_at = c;
    }
    if (n == 0u) {
        atn_to(d, c - 1u);
    }
    d->next = d->due = d->firm = c + 1u;
    via_timers(v, c);
    return v;
}

// A read in cycle c between $0800 and $7FFF, where the address lines A13 and
// A14 are not decoded.
static uint8_t FAST(io_read)(d1541_t *d, uint32_t addr, uint32_t c) {
    if ((addr & 0x1800u) != 0x1800u) {
        return (uint8_t)(addr >> 8);
    }
    const uint32_t n = addr >> 10 & 1u;
    const uint32_t reg = addr & 15u;
    d1541_via_t *v = &d->via[n];
    // The short way to port B of VIA 1, as every wait for the bus is a loop of
    // these reads: they change nothing in the 6522. Timers and interrupts can stay
    // as they are, if the disk has nothing to say and ATN did not change.
    if ((addr & 0x40Fu) == 0u && d->ring && !REACHED(c - 1u, d->disk_next) && !(v->acr & ACR_T1_PB7)) {
        const uint8_t value = via_port_b(v, bus_pins(d, c));  // the record reaches to c now
        if (atn_quiet(d, c - 1u)) {
            d->atn_at = c - 1u;
            d->sync_next = c - 1u + d->ahead;
            // This look moves the next one on, as in plan_inline().
            d->due = REACHED(c + 2u + d->ahead, d->firm) ? d->firm : c + 2u + d->ahead;
            if (!d->watch) {
                d->next = d->due;
            }
            return value;
        }
    }
    v = io_begin(d, n, c);
    uint8_t value;
    if (reg == 0u) {
        v->ifr &= (uint8_t)~IFR_CB;
        uint32_t pins;
        if (n == 0u) {
            pins = bus_pins(d, c);
        } else {
            disk_to(d, c);
            pins = (d->disk.sync ? 0u : 0x80u) | (d->disk.protect ? 0u : 0x10u) | 0x6Fu;
        }
        value = via_port_b(v, pins);
    } else if (reg == 1u || reg == 15u) {
        const bool latched = (v->acr & ACR_PA_LATCH) && (v->ifr & IFR_CA1);
        value = v->pa_latch;
        if (reg == 1u) {
            v->ifr &= (uint8_t)~(IFR_CA1 | IFR_CA2);
        }
        uint8_t pins = (uint8_t)(v->ora | ~v->ddra);  // nothing on port A of VIA 1
        if (n != 0u) {
            disk_to(d, c);
            pins = head_pins(d);
        }
        if (!latched) {
            value = pins;
        }
        if (reg == 1u) {
            v->ca2_low = true;
        }
    } else {
        value = via_read(v, reg, c);
    }
    via_irq(v, c + 1u);
    return value;
}

// A write in cycle c below $8000, but not to the RAM.
static void FAST(io_write)(d1541_t *d, uint32_t addr, uint32_t c, uint8_t value) {
    if ((addr & 0x1800u) != 0x1800u) {
        return;
    }
    const uint32_t n = addr >> 10 & 1u;
    const uint32_t reg = addr & 15u;
    d1541_via_t *v = io_begin(d, n, c);
    if (reg == 0u) {
        v->ifr &= (uint8_t)~IFR_CB;
    } else if (reg == 1u) {
        v->ifr &= (uint8_t)~(IFR_CA1 | IFR_CA2);
    }
    const bool port = reg < 4u || reg >= 15u || reg == 12u;
    if (n != 0u && (port || reg == 11u)) {
        disk_to(d, c);  // with the old signals
    } else if (n == 0u && reg == 12u) {
        atn_to(d, c);  // with the old active edge
    }
    const uint32_t pb6 = (v->orb | (uint8_t)~v->ddrb) & 0x40u;
    via_write(v, reg, c, value);
    // Timer 2 counts falling edges on PB6, which only the 6522 itself can make
    // here: on VIA 2 it is the density signal, on VIA 1 a jumper.
    if ((v->acr & ACR_T2_PULSES) && pb6 && !((v->orb | (uint8_t)~v->ddrb) & 0x40u)) {
        v->t2_held--;
        if (v->t2_held == 0u && v->t2_armed) {
            v->ifr |= IFR_T2;
            v->t2_armed = false;
        }
    }
    if (port) {
        if (n == 0u) {
            bus_outputs(d, c + 1u);
        } else {
            disk_inputs(d);
        }
    }
    via_irq(v, c + 1u);
}

// ---- Events -----------------------------------------------------------------

// Sets d->due and d->next for the instructions from cycle t on.
INLINE void plan_inline(d1541_t *d, uint32_t t, bool masked) {
    uint32_t next = d->until;
    if (!REACHED(d->disk_next + 1u, next)) {
        next = d->disk_next + 1u;
    }
    if (!masked) {
        for (int n = 0; n < 2; n++) {
            if (d->via[n].irq_on && !REACHED(d->via[n].irq_at + 2u, next)) {
                next = d->via[n].irq_at + 2u;
            }
        }
    }
    d->firm = next;
    if (!REACHED(d->sync_next + 3u, next)) {
        next = d->sync_next + 3u;
    }
    d->due = next;
    d->watch = !masked && (d->via[0].ier & ~d->via[0].ifr & IFR_CA1);
    d->next = d->watch && !REACHED(t, next) ? t : next;
}

static void FAST(plan)(d1541_t *d, uint32_t t, bool masked) {
    plan_inline(d, t, masked);
}

// Between two instructions, in cycle t: brings the events up to date and tells
// whether the 6502 takes an interrupt here. `masked` is the I flag. It may be
// called twice for the same cycle.
static bool FAST(boundary)(d1541_t *d, uint32_t t, bool masked, bool late) {
    if (REACHED(t - 1u, d->disk_next)) {
        disk_to(d, t - 1u);
    }
    if (REACHED(t, d->sync_next + 3u) || (!masked && (d->via[0].ier & ~d->via[0].ifr & IFR_CA1))) {
        atn_to(d, t - 3u - late);
        if (UNLIKELY(t - d->kept >= 0x10000000u)) {
            // Long before old cycle numbers look like future ones.
            d->kept = t;
            for (int n = 0; n < 2; n++) {
                d1541_via_t *v = &d->via[n];
                via_timers(v, t);
                if (via_irq_in(v, t - 8u)) {
                    v->irq_at = t - 8u;
                }
            }
        }
    }
    bool irq = false;
    if (!masked) {
        const uint32_t look = t - 2u - late;
        if (d->acc && REACHED(d->acc_at, look)) {
            irq = d->acc_irq >> (d->acc_at - look) & 1u;  // as it was before the access
        } else {
            irq = irq_in(d, look);
        }
        if (d->decided) {
            if (d->decided_at == t) {
                irq = false;  // CLI or PLP ended here: the old I flag counted
            } else {
                d->decided = false;
            }
        }
    }
    d->acc = false;
    plan_inline(d, t, masked);
    return irq;
}

// ---- 6502 -------------------------------------------------------------------

// Address modes, and instructions that have a sequence of their own.
enum {
    M_IMM, M_ZP, M_ZPX, M_ZPY, M_ABS, M_ABX, M_ABY, M_IZX, M_IZY,
    M_IMP, M_BRA, M_BRK, M_JSR, M_RTI, M_RTS, M_JMP, M_JMI,
    M_PHP, M_PLP, M_PHA, M_PLA, M_JAM
};

// Operations on a value that is read, then those that write it back, then stores.
enum {
    O_LDA, O_LDX, O_LDY, O_LAX, O_ORA, O_AND, O_EOR, O_ADC, O_SBC, O_CMP, O_CPX, O_CPY, O_BIT,
    O_NOP, O_ANC, O_ALR, O_ARR, O_ANE, O_LXA, O_SBX, O_LAS,
    O_ASL, O_LSR, O_ROL, O_ROR, O_INC, O_DEC, O_SLO, O_RLA, O_SRE, O_RRA, O_DCP, O_ISB,
    O_STA, O_STX, O_STY, O_SAX, O_SHA, O_SHX, O_SHY, O_TAS
};

// Implied instructions.
enum {
    I_NOP, I_CLC, I_SEC, I_CLI, I_SEI, I_CLV, I_CLD, I_SED, I_TAX, I_TXA, I_TAY, I_TYA, I_TSX, I_TXS,
    I_INX, I_DEX, I_INY, I_DEY, I_ASL, I_LSR, I_ROL, I_ROR
};

enum { B_PL, B_MI, B_VC, B_VS, B_CC, B_CS, B_NE, B_EQ };

#define OP(mode, what) (uint16_t)(M_##mode | O_##what << 8)
#define IM(what) (uint16_t)(M_IMP | I_##what << 8)
#define BR(what) (uint16_t)(M_BRA | B_##what << 8)
#define SP(mode) (uint16_t)(M_##mode)

// clang-format off
static const uint16_t ops[256] TABLE = {
    /* 00 */ SP(BRK), OP(IZX, ORA), SP(JAM), OP(IZX, SLO), OP(ZP, NOP), OP(ZP, ORA), OP(ZP, ASL), OP(ZP, SLO),
    /* 08 */ SP(PHP), OP(IMM, ORA), IM(ASL), OP(IMM, ANC), OP(ABS, NOP), OP(ABS, ORA), OP(ABS, ASL), OP(ABS, SLO),
    /* 10 */ BR(PL), OP(IZY, ORA), SP(JAM), OP(IZY, SLO), OP(ZPX, NOP), OP(ZPX, ORA), OP(ZPX, ASL), OP(ZPX, SLO),
    /* 18 */ IM(CLC), OP(ABY, ORA), IM(NOP), OP(ABY, SLO), OP(ABX, NOP), OP(ABX, ORA), OP(ABX, ASL), OP(ABX, SLO),
    /* 20 */ SP(JSR), OP(IZX, AND), SP(JAM), OP(IZX, RLA), OP(ZP, BIT), OP(ZP, AND), OP(ZP, ROL), OP(ZP, RLA),
    /* 28 */ SP(PLP), OP(IMM, AND), IM(ROL), OP(IMM, ANC), OP(ABS, BIT), OP(ABS, AND), OP(ABS, ROL), OP(ABS, RLA),
    /* 30 */ BR(MI), OP(IZY, AND), SP(JAM), OP(IZY, RLA), OP(ZPX, NOP), OP(ZPX, AND), OP(ZPX, ROL), OP(ZPX, RLA),
    /* 38 */ IM(SEC), OP(ABY, AND), IM(NOP), OP(ABY, RLA), OP(ABX, NOP), OP(ABX, AND), OP(ABX, ROL), OP(ABX, RLA),
    /* 40 */ SP(RTI), OP(IZX, EOR), SP(JAM), OP(IZX, SRE), OP(ZP, NOP), OP(ZP, EOR), OP(ZP, LSR), OP(ZP, SRE),
    /* 48 */ SP(PHA), OP(IMM, EOR), IM(LSR), OP(IMM, ALR), SP(JMP), OP(ABS, EOR), OP(ABS, LSR), OP(ABS, SRE),
    /* 50 */ BR(VC), OP(IZY, EOR), SP(JAM), OP(IZY, SRE), OP(ZPX, NOP), OP(ZPX, EOR), OP(ZPX, LSR), OP(ZPX, SRE),
    /* 58 */ IM(CLI), OP(ABY, EOR), IM(NOP), OP(ABY, SRE), OP(ABX, NOP), OP(ABX, EOR), OP(ABX, LSR), OP(ABX, SRE),
    /* 60 */ SP(RTS), OP(IZX, ADC), SP(JAM), OP(IZX, RRA), OP(ZP, NOP), OP(ZP, ADC), OP(ZP, ROR), OP(ZP, RRA),
    /* 68 */ SP(PLA), OP(IMM, ADC), IM(ROR), OP(IMM, ARR), SP(JMI), OP(ABS, ADC), OP(ABS, ROR), OP(ABS, RRA),
    /* 70 */ BR(VS), OP(IZY, ADC), SP(JAM), OP(IZY, RRA), OP(ZPX, NOP), OP(ZPX, ADC), OP(ZPX, ROR), OP(ZPX, RRA),
    /* 78 */ IM(SEI), OP(ABY, ADC), IM(NOP), OP(ABY, RRA), OP(ABX, NOP), OP(ABX, ADC), OP(ABX, ROR), OP(ABX, RRA),
    /* 80 */ OP(IMM, NOP), OP(IZX, STA), OP(IMM, NOP), OP(IZX, SAX), OP(ZP, STY), OP(ZP, STA), OP(ZP, STX), OP(ZP, SAX),
    /* 88 */ IM(DEY), OP(IMM, NOP), IM(TXA), OP(IMM, ANE), OP(ABS, STY), OP(ABS, STA), OP(ABS, STX), OP(ABS, SAX),
    /* 90 */ BR(CC), OP(IZY, STA), SP(JAM), OP(IZY, SHA), OP(ZPX, STY), OP(ZPX, STA), OP(ZPY, STX), OP(ZPY, SAX),
    /* 98 */ IM(TYA), OP(ABY, STA), IM(TXS), OP(ABY, TAS), OP(ABX, SHY), OP(ABX, STA), OP(ABY, SHX), OP(ABY, SHA),
    /* A0 */ OP(IMM, LDY), OP(IZX, LDA), OP(IMM, LDX), OP(IZX, LAX), OP(ZP, LDY), OP(ZP, LDA), OP(ZP, LDX), OP(ZP, LAX),
    /* A8 */ IM(TAY), OP(IMM, LDA), IM(TAX), OP(IMM, LXA), OP(ABS, LDY), OP(ABS, LDA), OP(ABS, LDX), OP(ABS, LAX),
    /* B0 */ BR(CS), OP(IZY, LDA), SP(JAM), OP(IZY, LAX), OP(ZPX, LDY), OP(ZPX, LDA), OP(ZPY, LDX), OP(ZPY, LAX),
    /* B8 */ IM(CLV), OP(ABY, LDA), IM(TSX), OP(ABY, LAS), OP(ABX, LDY), OP(ABX, LDA), OP(ABY, LDX), OP(ABY, LAX),
    /* C0 */ OP(IMM, CPY), OP(IZX, CMP), OP(IMM, NOP), OP(IZX, DCP), OP(ZP, CPY), OP(ZP, CMP), OP(ZP, DEC), OP(ZP, DCP),
    /* C8 */ IM(INY), OP(IMM, CMP), IM(DEX), OP(IMM, SBX), OP(ABS, CPY), OP(ABS, CMP), OP(ABS, DEC), OP(ABS, DCP),
    /* D0 */ BR(NE), OP(IZY, CMP), SP(JAM), OP(IZY, DCP), OP(ZPX, NOP), OP(ZPX, CMP), OP(ZPX, DEC), OP(ZPX, DCP),
    /* D8 */ IM(CLD), OP(ABY, CMP), IM(NOP), OP(ABY, DCP), OP(ABX, NOP), OP(ABX, CMP), OP(ABX, DEC), OP(ABX, DCP),
    /* E0 */ OP(IMM, CPX), OP(IZX, SBC), OP(IMM, NOP), OP(IZX, ISB), OP(ZP, CPX), OP(ZP, SBC), OP(ZP, INC), OP(ZP, ISB),
    /* E8 */ IM(INX), OP(IMM, SBC), IM(NOP), OP(IMM, SBC), OP(ABS, CPX), OP(ABS, SBC), OP(ABS, INC), OP(ABS, ISB),
    /* F0 */ BR(EQ), OP(IZY, SBC), SP(JAM), OP(IZY, ISB), OP(ZPX, NOP), OP(ZPX, SBC), OP(ZPX, INC), OP(ZPX, ISB),
    /* F8 */ IM(SED), OP(ABY, SBC), IM(NOP), OP(ABY, ISB), OP(ABX, NOP), OP(ABX, SBC), OP(ABX, INC), OP(ABX, ISB),
};
// clang-format on

INLINE uint32_t bus_read(d1541_t *d, const uint8_t *rom, uint32_t addr, uint32_t c) {
    uint32_t value;
    if (addr & 0x8000u) {
        value = rom[addr & 0x3FFFu];
    } else if (LIKELY(!(addr & 0x1800u))) {
        value = d->ram[addr & 0x7FFu];
    } else {
        value = io_read(d, addr, c);
    }
    D1541_TRACE(d, c, addr, 0, value);
    return value;
}

// A read whose value the 6502 does not use.
INLINE void bus_dummy(d1541_t *d, const uint8_t *rom, uint32_t addr, uint32_t c) {
    if (D1541_TRACING || UNLIKELY(!(addr & 0x8000u) && (addr & 0x1800u))) {
        (void)bus_read(d, rom, addr, c);
    }
}

INLINE void bus_write(d1541_t *d, uint32_t addr, uint32_t c, uint32_t value) {
    D1541_TRACE(d, c, addr, 1, value);
    if (addr & 0x8000u) {
        return;
    }
    if (LIKELY(!(addr & 0x1800u))) {
        d->ram[addr & 0x7FFu] = (uint8_t)value;
    } else {
        io_write(d, addr, c, (uint8_t)value);
    }
}

#define FLAG_N(nz) (((nz) & 0x8080u) != 0u)
#define FLAG_Z(nz) (((nz) & 0xFFu) == 0u)

INLINE uint32_t pack(uint32_t nz, uint32_t id, uint32_t carry, uint32_t v) {
    return (FLAG_N(nz) ? 0x80u : 0u) | v << 6 | 0x30u | id | (FLAG_Z(nz) ? 2u : 0u) | carry;
}

INLINE uint32_t unpack_nz(uint32_t p) {
    return (p & 2u ? 0u : 1u) | (p & 0x80u) << 8;
}

// ADC in decimal mode: Z as in binary, N and V from before the high digit is
// corrected. Returns A; v and carry as 0 or 1.
static uint32_t FAST(adc_decimal)(uint32_t a, uint32_t m, uint32_t *carry, uint32_t *v, uint32_t *nz) {
    uint32_t lo = (a & 15u) + (m & 15u) + *carry;
    if (lo > 9u) {
        lo = ((lo + 6u) & 15u) + 16u;
    }
    uint32_t sum = (a & 0xF0u) + (m & 0xF0u) + lo;
    *nz = (((a + m + *carry) & 0xFFu) != 0u) | (sum & 0x80u) << 8;
    *v = (~(a ^ m) & (a ^ sum)) >> 7 & 1u;
    if (sum > 0x9Fu) {
        sum += 0x60u;
    }
    *carry = sum > 0xFFu;
    return sum & 0xFFu;
}

// SBC in decimal mode: the flags are those of binary mode.
static uint32_t FAST(sbc_decimal)(uint32_t a, uint32_t m, uint32_t carry) {
    int32_t lo = (int32_t)(a & 15u) - (int32_t)(m & 15u) - (int32_t)(carry ^ 1u);
    if (lo < 0) {
        lo = ((lo - 6) & 15) - 16;
    }
    int32_t diff = (int32_t)(a & 0xF0u) - (int32_t)(m & 0xF0u) + lo;
    if (diff < 0) {
        diff -= 0x60;
    }
    return (uint32_t)diff & 0xFFu;
}

// ARR in decimal mode; t is A and the operand.
static uint32_t FAST(arr_decimal)(uint32_t t, uint32_t *carry, uint32_t *v, uint32_t *nz) {
    uint32_t a = t >> 1 | *carry << 7;
    *nz = a;
    *v = (a ^ t) >> 6 & 1u;
    if ((t & 15u) >= 5u) {
        a = (a & 0xF0u) | ((a + 6u) & 15u);
    }
    *carry = t >= 0x50u;
    if (*carry) {
        a += 0x60u;
    }
    return a & 0xFFu;
}

void FAST(d1541_run)(d1541_t *d, uint32_t cycle) {
    const uint8_t *const rom = d->rom;
    uint32_t now = d->now, pc = d->pc;
    uint32_t a = d->a, x = d->x, y = d->y, s = d->s;
    uint32_t nz = d->nz, carry = d->c, id = d->id;
    bool late = d->late;
    uint32_t op, b, ea, base = 0, c, m, what;

    d->until = cycle;
    d->next = d->due = now;

#define READ(addr, at) bus_read(d, rom, (addr), (at))
#define DUMMY(addr, at) bus_dummy(d, rom, (addr), (at))
#define WRITE(addr, at, value) bus_write(d, (addr), (at), (value))
#define STACK_DUMMY(at) D1541_TRACE(d, (at), 0x100u | s, 0, d->ram[0x100u | s])
#define PUSH(at, value)                                              \
    do {                                                             \
        const uint32_t pushed = (value);                             \
        D1541_TRACE(d, (at), 0x100u | s, 1, pushed);                 \
        d->ram[0x100u | s] = (uint8_t)pushed;                        \
        s = (s - 1u) & 0xFFu;                                        \
    } while (0)
#define PULL(at, into)                                               \
    do {                                                             \
        s = (s + 1u) & 0xFFu;                                        \
        into = d->ram[0x100u | s];                                   \
        D1541_TRACE(d, (at), 0x100u | s, 0, into);                   \
    } while (0)
// V with every byte ready up to cycle `at`.
#define V_TO(at)                                                     \
    do {                                                             \
        if (UNLIKELY(REACHED((at), d->disk_next))) disk_to(d, (at)); \
    } while (0)
// V from an instruction that ends before `now`.
#define SET_V(value)                                                 \
    do {                                                             \
        V_TO(now - 2u);                                              \
        d->v = (uint8_t)((value) | (d->so_at == now - 1u));          \
    } while (0)

next:
    if (REACHED(now, d->next)) {
event:
        if (d->watch && !REACHED(now, d->due)) {
            // Nothing else: the short way, as this is how the DOS waits.
            const uint32_t at = now - 3u - late;
            const bool seen = REACHED(d->atn_at, at);
            if (seen || atn_quiet(d, at)) {
                d->atn_at = seen ? d->atn_at : at;
                late = false;
                goto fetch;
            }
        }
        if (UNLIKELY(boundary(d, now, (id & FLAG_I) || d->jam, late))) {
            goto interrupt;
        }
        if (REACHED(now, d->until)) {
            goto out;
        }
        late = false;
    }
fetch:
    D1541_FETCH(now);
    op = READ(pc, now);
    b = READ((pc + 1u) & 0xFFFFu, now + 1u);
    what = ops[op];
    op = what & 0xFFu;
    what >>= 8;
    switch (op) {
    case M_IMM:
        m = b;
        pc += 2u;
        now += 2u;
        goto operate;
    case M_ZP:
        ea = b;
        pc += 2u;
        c = now + 2u;
        goto memory;
    case M_ZPX:
    case M_ZPY:
        D1541_TRACE(d, now + 2u, b, 0, d->ram[b]);
        ea = (b + (op == M_ZPX ? x : y)) & 0xFFu;
        pc += 2u;
        c = now + 3u;
        goto memory;
    case M_ABS:
        ea = b | READ((pc + 2u) & 0xFFFFu, now + 2u) << 8;
        pc += 3u;
        c = now + 3u;
        goto memory;
    case M_ABX:
    case M_ABY:
        base = b | READ((pc + 2u) & 0xFFFFu, now + 2u) << 8;
        ea = base + (op == M_ABX ? x : y);
        pc += 3u;
        c = now + 3u;
        goto indexed;
    case M_IZX:
        D1541_TRACE(d, now + 2u, b, 0, d->ram[b]);
        b = (b + x) & 0xFFu;
        ea = d->ram[b] | (uint32_t)d->ram[(b + 1u) & 0xFFu] << 8;
        D1541_TRACE(d, now + 3u, b, 0, ea & 0xFFu);
        D1541_TRACE(d, now + 4u, (b + 1u) & 0xFFu, 0, ea >> 8);
        pc += 2u;
        c = now + 5u;
        goto memory;
    case M_IZY:
        base = d->ram[b] | (uint32_t)d->ram[(b + 1u) & 0xFFu] << 8;
        D1541_TRACE(d, now + 2u, b, 0, base & 0xFFu);
        D1541_TRACE(d, now + 3u, (b + 1u) & 0xFFu, 0, base >> 8);
        ea = base + y;
        pc += 2u;
        c = now + 4u;
        goto indexed;
    case M_IMP:
        pc = (pc + 1u) & 0xFFFFu;
        now += 2u;
        goto implied;
    case M_BRA: {
        bool taken;
        if (what < B_CC) {
            if (what < B_VC) {
                taken = FLAG_N(nz);
            } else {
                V_TO(now);
                taken = d->v;
            }
        } else {
            taken = what < B_NE ? carry : FLAG_Z(nz);
        }
        pc = (pc + 2u) & 0xFFFFu;
        if (taken != (what & 1u)) {
            now += 2u;
            goto next;
        }
        DUMMY(pc, now + 2u);
        const uint32_t target = (pc + (uint32_t)(int32_t)(int8_t)b) & 0xFFFFu;
        if (LIKELY(!((target ^ pc) & 0xFF00u))) {
            pc = target;
            now += 3u;
            if (REACHED(now, d->next)) {
                late = true;
                goto event;
            }
            goto fetch;
        }
        DUMMY((pc & 0xFF00u) | (target & 0xFFu), now + 3u);
        pc = target;
        now += 4u;
        goto next;
    }
    case M_JMP:
        pc = b | READ((pc + 2u) & 0xFFFFu, now + 2u) << 8;
        now += 3u;
        goto next;
    case M_JMI:
        ea = b | READ((pc + 2u) & 0xFFFFu, now + 2u) << 8;
        pc = READ(ea, now + 3u);
        pc |= READ((ea & 0xFF00u) | ((ea + 1u) & 0xFFu), now + 4u) << 8;
        now += 5u;
        goto next;
    case M_JSR:
        pc = (pc + 2u) & 0xFFFFu;
        STACK_DUMMY(now + 2u);
        PUSH(now + 3u, pc >> 8);
        PUSH(now + 4u, pc & 0xFFu);
        pc = b | READ(pc, now + 5u) << 8;
        now += 6u;
        goto next;
    case M_RTS:
        STACK_DUMMY(now + 2u);
        PULL(now + 3u, pc);
        PULL(now + 4u, b);
        pc |= b << 8;
        DUMMY(pc, now + 5u);
        pc = (pc + 1u) & 0xFFFFu;
        now += 6u;
        goto next;
    case M_RTI:
        STACK_DUMMY(now + 2u);
        PULL(now + 3u, m);
        V_TO(now + 2u);
        d->v = (uint8_t)(m >> 6 & 1u);
        nz = unpack_nz(m);
        carry = m & 1u;
        d->id = (uint8_t)(id = m & (FLAG_I | FLAG_D));
        PULL(now + 4u, pc);
        PULL(now + 5u, b);
        pc |= b << 8;
        now += 6u;
        d->next = d->due = now;  // the I flag counts already
        goto next;
    case M_PHA:
        PUSH(now + 2u, a);
        pc = (pc + 1u) & 0xFFFFu;
        now += 3u;
        goto next;
    case M_PHP:
        V_TO(now);
        PUSH(now + 2u, pack(nz, id, carry, d->v));
        pc = (pc + 1u) & 0xFFFFu;
        now += 3u;
        goto next;
    case M_PLA:
        STACK_DUMMY(now + 2u);
        PULL(now + 3u, a);
        nz = a;
        pc = (pc + 1u) & 0xFFFFu;
        now += 4u;
        goto next;
    case M_PLP:
        STACK_DUMMY(now + 2u);
        PULL(now + 3u, m);
        pc = (pc + 1u) & 0xFFFFu;
        now += 4u;
        SET_V(m >> 6 & 1u);
        nz = unpack_nz(m);
        carry = m & 1u;
        m &= FLAG_I | FLAG_D;
        goto new_id;
    case M_BRK:
        pc = (pc + 2u) & 0xFFFFu;
        PUSH(now + 2u, pc >> 8);
        PUSH(now + 3u, pc & 0xFFu);
        V_TO(now + 2u);
        PUSH(now + 4u, pack(nz, id, carry, d->v));
        goto vector;
    default:  // M_JAM: the 6502 does nothing any more, but the bus lives on
        d->jam = true;
        now += 2u;
        if (!REACHED(now, d->next)) {
            now = d->next;
        }
        goto next;
    }

interrupt:
    // Taken before `until` is looked at, so the decision is not lost.
    late = false;
    DUMMY(pc, now);
    DUMMY(pc, now + 1u);
    PUSH(now + 2u, pc >> 8);
    PUSH(now + 3u, pc & 0xFFu);
    V_TO(now + 2u);
    PUSH(now + 4u, pack(nz, id, carry, d->v) & ~0x10u);
vector:
    d->id = (uint8_t)(id |= FLAG_I);
    pc = READ(0xFFFEu, now + 5u);
    pc |= READ(0xFFFFu, now + 6u) << 8;
    now += 7u;
    d->next = d->due = now;
    goto next;

new_id:
    // CLI, SEI and PLP: an interrupt is still decided with the old I flag.
    {
        const bool irq = REACHED(now, d->next) && boundary(d, now, id & FLAG_I, false);
        d->id = (uint8_t)(id = m);  // the 6522s' accesses look at I
        if (irq) {
            goto interrupt;
        }
        d->decided = true;
        d->decided_at = now;
        plan(d, now, id & FLAG_I);
        goto next;
    }

implied:
    switch (what) {
    case I_CLC: carry = 0; goto next;
    case I_SEC: carry = 1; goto next;
    case I_CLI: m = id & ~FLAG_I; goto new_id;
    case I_SEI: m = id | FLAG_I; goto new_id;
    case I_CLV: SET_V(0u); goto next;
    case I_CLD: id &= ~FLAG_D; goto next;
    case I_SED: id |= FLAG_D; goto next;
    case I_TAX: nz = x = a; goto next;
    case I_TXA: nz = a = x; goto next;
    case I_TAY: nz = y = a; goto next;
    case I_TYA: nz = a = y; goto next;
    case I_TSX: nz = x = s; goto next;
    case I_TXS: s = x; goto next;
    case I_INX: nz = x = (x + 1u) & 0xFFu; goto next;
    case I_DEX: nz = x = (x - 1u) & 0xFFu; goto next;
    case I_INY: nz = y = (y + 1u) & 0xFFu; goto next;
    case I_DEY: nz = y = (y - 1u) & 0xFFu; goto next;
    case I_ASL: carry = a >> 7; nz = a = a << 1 & 0xFFu; goto next;
    case I_LSR: carry = a & 1u; nz = a = a >> 1; goto next;
    case I_ROL: m = a << 1 | carry; carry = a >> 7; nz = a = m & 0xFFu; goto next;
    case I_ROR: m = a >> 1 | carry << 7; carry = a & 1u; nz = a = m; goto next;
    default: goto next;
    }

indexed:
    // The high byte is corrected a cycle later. A read that does not need the
    // correction is already done.
    ea &= 0xFFFFu;
    if (what >= O_ASL || ((ea ^ base) & 0xFF00u)) {
        DUMMY((base & 0xFF00u) | (ea & 0xFFu), c);
        c++;
    }
memory:
    pc &= 0xFFFFu;
    if (what < O_ASL) {
        m = READ(ea, c);
        now = c + 1u;
        goto operate;
    }
    if (what >= O_STA) {
        now = c + 1u;
        switch (what) {
        case O_STA: m = a; break;
        case O_STX: m = x; break;
        case O_STY: m = y; break;
        case O_SAX: m = a & x; break;
        default:
            // Unstable on real chips: the value is ANDed with the high byte
            // of the address + 1, and replaces that byte after a carry.
            if (what == O_SHX) {
                m = x;
            } else if (what == O_SHY) {
                m = y;
            } else {
                m = a & x;
                if (what == O_TAS) {
                    s = m;
                }
            }
            m &= (base >> 8) + 1u;
            if ((ea ^ base) & 0xFF00u) {
                ea = (ea & 0xFFu) | m << 8;
            }
            break;
        }
        WRITE(ea, c, m);
        goto next;
    }
    // Read, write the old value, write the new one.
    m = READ(ea, c);
    WRITE(ea, c + 1u, m);
    now = c + 3u;
    switch (what) {
    case O_ASL:
    case O_SLO:
        carry = m >> 7;
        m = m << 1 & 0xFFu;
        break;
    case O_LSR:
    case O_SRE:
        carry = m & 1u;
        m >>= 1;
        break;
    case O_ROL:
    case O_RLA:
        b = m << 1 | carry;
        carry = m >> 7;
        m = b & 0xFFu;
        break;
    case O_ROR:
    case O_RRA:
        b = m | carry << 8;
        carry = m & 1u;
        m = b >> 1;
        break;
    case O_INC:
    case O_ISB: m = (m + 1u) & 0xFFu; break;
    default: m = (m - 1u) & 0xFFu; break;
    }
    WRITE(ea, c + 2u, m);
    if (what < O_SLO) {
        nz = m;
        goto next;
    }
    switch (what) {
    case O_SLO: nz = a |= m; goto next;
    case O_RLA: nz = a &= m; goto next;
    case O_SRE: nz = a ^= m; goto next;
    case O_RRA: goto adc;
    case O_DCP: b = a; goto compare;
    default: goto sbc;
    }

operate:
    switch (what) {
    case O_LDA: nz = a = m; goto next;
    case O_LDX: nz = x = m; goto next;
    case O_LDY: nz = y = m; goto next;
    case O_LAX: nz = a = x = m; goto next;
    case O_ORA: nz = a |= m; goto next;
    case O_AND: nz = a &= m; goto next;
    case O_EOR: nz = a ^= m; goto next;
    case O_ADC: goto adc;
    case O_SBC: goto sbc;
    case O_CMP: b = a; goto compare;
    case O_CPX: b = x; goto compare;
    case O_CPY: b = y; goto compare;
    case O_BIT:
        nz = (a & m) | (m & 0x80u) << 8;
        SET_V(m >> 6 & 1u);
        goto next;
    case O_ANC:
        nz = a &= m;
        carry = a >> 7;
        goto next;
    case O_ALR:
        a &= m;
        carry = a & 1u;
        nz = a >>= 1;
        goto next;
    case O_ARR: {
        uint32_t v;
        m &= a;
        if (id & FLAG_D) {
            a = arr_decimal(m, &carry, &v, &nz);
        } else {
            nz = a = m >> 1 | carry << 7;
            carry = a >> 6 & 1u;
            v = (a >> 6 ^ a >> 5) & 1u;
        }
        SET_V(v);
        goto next;
    }
    // Unstable on real chips; $EE is a usual value of the constant.
    case O_ANE: nz = a = (a | 0xEEu) & x & m; goto next;
    case O_LXA: nz = a = x = (a | 0xEEu) & m; goto next;
    case O_SBX:
        b = a & x;
        carry = b >= m;
        nz = x = (b - m) & 0xFFu;
        goto next;
    case O_LAS: nz = a = x = s = m & s; goto next;
    default: goto next;  // O_NOP
    }

compare:
    carry = b >= m;
    nz = (b - m) & 0xFFu;
    goto next;

sbc:
    if (UNLIKELY(id & FLAG_D)) {
        const uint32_t sum = a + (m ^ 0xFFu) + carry;
        SET_V(((a ^ m) & (a ^ sum)) >> 7 & 1u);
        a = sbc_decimal(a, m, carry);
        nz = sum & 0xFFu;
        carry = sum >> 8;
        goto next;
    }
    m ^= 0xFFu;
    goto add;
adc:
    if (UNLIKELY(id & FLAG_D)) {
        uint32_t v;
        a = adc_decimal(a, m, &carry, &v, &nz);
        SET_V(v);
        goto next;
    }
add:
    {
        const uint32_t sum = a + m + carry;
        SET_V((~(a ^ m) & (a ^ sum)) >> 7 & 1u);
        carry = sum >> 8;
        nz = a = sum & 0xFFu;
        goto next;
    }

out:
    d->now = now;
    d->pc = (uint16_t)pc;
    d->a = (uint8_t)a;
    d->x = (uint8_t)x;
    d->y = (uint8_t)y;
    d->s = (uint8_t)s;
    d->nz = nz;
    d->c = (uint8_t)carry;
    d->id = (uint8_t)id;
    d->late = late;
}

// ---- Set-up, not in SRAM ----------------------------------------------------

uint8_t d1541_status(const d1541_t *d) {
    return (uint8_t)pack(d->nz, d->id, d->c, d->v);
}

void d1541_set_device(d1541_t *d, uint8_t device) {
    d->jumpers = (uint8_t)((device - 8u) & 3u);
}

void d1541_init(d1541_t *d, const uint8_t *rom, uint8_t device, const d1541_hooks_t *hooks) {
    memset(d, 0, sizeof(*d));
    d->rom = rom;
    d->hooks = *hooks;
    d->ahead = D1541_AHEAD;
    d->nz = 1;
    d1541_set_device(d, device);
}

void d1541_reset(d1541_t *d, uint32_t cycle) {
    for (int n = 0; n < 2; n++) {
        // A reset clears the registers, but not the timers and the shift register.
        d1541_via_t *v = &d->via[n];
        const uint8_t sr = v->sr;
        const uint16_t t1_latch = v->t1_latch;
        const uint8_t t2_latch = v->t2_latch;
        memset(v, 0, sizeof(*v));
        v->sr = sr;
        v->t1_latch = t1_latch;
        v->t2_latch = t2_latch;
        v->pb7 = true;
        v->t1_last = cycle - 1u;
        v->t1_end = cycle + t1_latch + 1u;
        v->t2_end = cycle;
    }
    d->id |= FLAG_I;
    d->s = (uint8_t)(d->s - 3u);
    d->jam = false;
    d->late = false;
    d->acc = false;
    d->decided = false;
    d->pc = (uint16_t)(d->rom[0x3FFC] | d->rom[0x3FFD] << 8);
    d->now = cycle + 7u;
    d->kept = cycle;
    d->atn_at = cycle - 1u;
    d->seen = cycle - 16u;
    d->atn = d->hooks.sync(d->hooks.ctx, cycle - 1u) & D1541_ATN;
    d->sync_next = cycle;
    d->so_at = cycle - 16u;
    d->disk_at = cycle - 1u;
    d->disk_next = cycle;
    d->disk.quiet = 0;
    disk_inputs(d);
    d->out = 0;
    bus_outputs(d, cycle);
}
