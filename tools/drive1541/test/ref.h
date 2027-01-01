// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The reference for the 1541 model: a drive that does step every cycle. Its
// 6502 is m6502.h of the chips project (tools/cia/third_party); the 6522 here
// counts its timers down one by one, and shares no code with drive1541.c.
// Slow and simple on purpose.

#ifndef REF_H
#define REF_H

#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <string.h>

#define CHIPS_IMPL
#include "m6502.h"

#include "drive1541.h"

// ---- A made-up disk ---------------------------------------------------------

// Bytes in the rhythm of the four densities, with a sync mark now and then. It
// stands in for the GCR side. One step is one cycle.
typedef struct {
    uint32_t seed;
    uint32_t left;      // cycles to the next byte
    uint32_t sync_left;
    uint32_t shift, next;
    uint32_t written;   // a hash of what was written, and where
    uint32_t cycles;
} fake_disk_t;

static inline uint32_t fake_random(uint32_t *seed) {
    *seed ^= *seed << 13;
    *seed ^= *seed >> 17;
    *seed ^= *seed << 5;
    return *seed;
}

static inline void fake_disk_init(fake_disk_t *f, uint32_t seed) {
    memset(f, 0, sizeof(*f));
    f->seed = seed | 1u;
    f->left = 10;
}

static inline void fake_disk_cycle(fake_disk_t *f, d1541_disk_t *io) {
    f->cycles++;
    f->written = f->written * 31u + io->phase + io->density * 4u + io->motor * 16u;
    io->byte_ready = 0;
    if (!io->motor) {
        return;
    }
    if (f->sync_left) {
        f->sync_left--;
        io->sync = f->sync_left != 0;
        return;
    }
    if (--f->left % 3u == 0u) {
        f->shift = f->shift << 1 | (f->next >> 7 & 1u);
        f->next <<= 1;
    }
    if (f->left == 0u) {
        io->byte_ready = 1;
        if (io->writing) {
            f->written = f->written * 31u + io->out + 256u;
        }
        const uint32_t r = fake_random(&f->seed);
        f->next = r & 0xFFu;
        f->left = 32u - 2u * io->density;
        if ((r >> 8) % 16u == 0u) {
            f->sync_left = 40;
            io->sync = 1;
        }
    }
    io->data = (uint8_t)f->shift;
    io->protect = f->cycles >> 12 & 1u;
}

// The cycles without a byte for certain.
static inline uint32_t fake_disk_quiet(const fake_disk_t *f, const d1541_disk_t *io) {
    return !io->motor ? 1000u : f->sync_left + f->left - 1u;
}

// ---- 6522 -------------------------------------------------------------------

typedef struct {
    uint8_t orb, ora, ddrb, ddra, acr, pcr, ifr, ier, sr, latch;
    uint16_t t1, t1_latch, t2;
    uint8_t t2_latch;
    bool t1_load, t2_load;    // the counter was written: it does not count in the next cycle
    bool t1_under;            // at $FFFF after running out
    bool t1_shot, t2_shot, pb7;
    bool ca1_edge;
    bool ca2_wait, cb2_wait;
    uint8_t pb6;
} ref_via_t;

static inline bool ref_ca2(const ref_via_t *v) {
    return (v->pcr & 0x0Eu) == 0x0Cu ? false : (v->pcr & 0x0Eu) == 0x08u ? !v->ca2_wait : true;
}

static inline bool ref_cb2(const ref_via_t *v) {
    return (v->pcr & 0xE0u) == 0xC0u ? false : (v->pcr & 0xE0u) == 0x80u ? !v->cb2_wait : true;
}

static inline uint8_t ref_pb(const ref_via_t *v) {
    return (uint8_t)(v->orb | ~v->ddrb);
}

// The first half of a cycle: counters move, flags of earlier events show.
static inline void ref_via_begin(ref_via_t *v) {
    if (v->t1_load) {
        v->t1_load = false;
        v->t1 = v->t1_latch;
        v->t1_under = false;
    } else if (v->t1_under) {
        v->t1_under = false;
        v->t1 = v->t1_latch;
    } else if (v->t1-- == 0) {
        v->t1_under = true;
        if (v->acr & 0x40u) {
            v->ifr |= 0x40u;
            v->pb7 = !v->pb7;
        } else if (v->t1_shot) {
            v->ifr |= 0x40u;
            v->t1_shot = false;
            v->pb7 = true;
        }
    }
    if (v->t2_load) {
        v->t2_load = false;
    } else if (!(v->acr & 0x20u) && v->t2-- == 0 && v->t2_shot) {
        v->ifr |= 0x20u;
        v->t2_shot = false;
    }
    if (v->ca1_edge) {
        v->ca1_edge = false;
        v->ifr |= 2u;
    }
}

static inline bool ref_via_irq(const ref_via_t *v) {
    return v->ifr & v->ier;
}

// An active edge of CA1 in this cycle, with port A. It counts from the next cycle
// on.
static inline void ref_via_edge(ref_via_t *v, uint8_t pa) {
    if (!(v->ifr & 2u)) {
        v->latch = pa;
    }
    v->ca1_edge = true;
}

static inline uint8_t ref_via_read(ref_via_t *v, unsigned reg, uint8_t pa, uint8_t pb) {
    uint8_t r;
    switch (reg) {
    case 0:
        v->ifr &= 0xE7u;
        r = (uint8_t)((v->orb & v->ddrb) | (pb & ~v->ddrb));
        if ((v->acr & 0x80u) && (v->ddrb & 0x80u)) {
            r = (uint8_t)((r & 0x7Fu) | v->pb7 << 7);
        }
        return r;
    case 1:
    case 15:
        r = (v->acr & 1u) && (v->ifr & 2u) ? v->latch : pa;
        if (reg == 1) {
            v->ifr &= 0xFCu;
            v->ca2_wait = true;
        }
        return r;
    case 2: return v->ddrb;
    case 3: return v->ddra;
    case 4: v->ifr &= 0xBFu; return (uint8_t)v->t1;
    case 5: return (uint8_t)(v->t1 >> 8);
    case 6: return (uint8_t)v->t1_latch;
    case 7: return (uint8_t)(v->t1_latch >> 8);
    case 8: v->ifr &= 0xDFu; return (uint8_t)v->t2;
    case 9: return (uint8_t)(v->t2 >> 8);
    case 10: v->ifr &= 0xFBu; return v->sr;
    case 11: return v->acr;
    case 12: return v->pcr;
    case 13: return (uint8_t)(v->ifr | ((v->ifr & v->ier) != 0) << 7);
    default: return (uint8_t)(v->ier | 0x80u);
    }
}

static inline void ref_via_write(ref_via_t *v, unsigned reg, uint8_t value) {
    switch (reg) {
    case 0: v->ifr &= 0xE7u; v->orb = value; v->cb2_wait = true; break;
    case 1: v->ifr &= 0xFCu; v->ca2_wait = true; v->ora = value; break;
    case 15: v->ora = value; break;
    case 2: v->ddrb = value; break;
    case 3: v->ddra = value; break;
    case 4:
    case 6: v->t1_latch = (uint16_t)((v->t1_latch & 0xFF00u) | value); break;
    case 5:
    case 7:
        v->t1_latch = (uint16_t)((v->t1_latch & 0xFFu) | value << 8);
        v->ifr &= 0xBFu;
        if (reg == 5) {
            v->t1_load = true;
            v->t1_shot = true;
            v->pb7 = false;
        }
        break;
    case 8: v->t2_latch = value; break;
    case 9:
        v->t2 = (uint16_t)(value << 8 | v->t2_latch);
        v->t2_load = true;
        v->t2_shot = true;
        v->ifr &= 0xDFu;
        break;
    case 10: v->sr = value; v->ifr &= 0xFBu; break;
    case 11:
        // Counting in the next cycle follows the old mode's last cycle.
        if (((v->acr ^ value) & 0x20u) && (value & 0x20u)) {
            v->t2--;  // without a flag
        } else if ((v->acr ^ value) & 0x20u) {
            v->t2_load = true;  // the held value stands for a cycle
        }
        v->acr = value;
        break;
    case 12: v->pcr = value; break;
    case 13: v->ifr &= (uint8_t)~(value & 0x7Fu); break;
    case 14:
        v->ier = value & 0x80u ? v->ier | (value & 0x7Fu) : v->ier & (uint8_t)~value;
        break;
    default: break;
    }
    // Falling edges on PB6 (only VIA 2's density signal has them).
    const uint8_t pb6 = ref_pb(v) & 0x40u;
    if ((reg == 0 || reg == 2) && (v->acr & 0x20u) && v->pb6 && !pb6) {
        if (--v->t2 == 0 && v->t2_shot) {
            v->ifr |= 0x20u;
            v->t2_shot = false;
        }
    }
    v->pb6 = pb6;
}

// ---- The drive --------------------------------------------------------------

typedef struct {
    m6502_t cpu;
    uint64_t pins;
    ref_via_t via[2];
    uint8_t ram[2048];
    const uint8_t *rom;
    const uint8_t *lines;  // the bus in each cycle, from -1 on
    uint8_t jumpers;
    uint32_t cycle;        // the next one
    d1541_disk_t io;
    fake_disk_t disk;
    bool so;               // byte ready in the last cycle
    bool atn;
    uint8_t out;
    // The last cycle on the 6502's bus.
    uint16_t addr;
    uint8_t data;
    bool write, sync;
} ref_t;

static inline uint8_t ref_out(const ref_t *r) {
    const uint8_t pb = ref_pb(&r->via[0]);
    return (uint8_t)((pb & 8u ? D1541_OUT_CLK : 0u) | (pb & 2u ? D1541_OUT_DATA : 0u) |
                     (pb & 16u ? D1541_OUT_ATNA : 0u));
}

static inline uint8_t ref_lines(const ref_t *r, uint32_t cycle) {
    uint8_t l = r->lines[(int32_t)cycle];
    const bool atn = l & D1541_ATN;
    if ((r->out & D1541_OUT_DATA) || atn != ((r->out & D1541_OUT_ATNA) != 0)) {
        l |= D1541_DATA;
    }
    return r->out & D1541_OUT_CLK ? l | D1541_CLK : l;
}

static inline void ref_signals(ref_t *r) {
    const ref_via_t *v = &r->via[1];
    const uint8_t pb = ref_pb(v);
    r->io.phase = pb & 3u;
    r->io.motor = (pb & 4u) != 0;
    r->io.density = pb >> 5 & 3u;
    r->io.writing = !ref_cb2(v);
    r->io.out = (uint8_t)(v->ora | ~v->ddra);
    r->out = ref_out(r);
}

// One cycle: the 6502's tick for this cycle, then the rest.
static inline void ref_cycle(ref_t *r) {
    const uint32_t k = r->cycle++;
    if (k != 0u) {  // m6502.h starts one cycle into its reset
        r->pins = m6502_tick(&r->cpu, r->pins);
    }
    // m6502.h lets RRA and ISB add with their last write, a cycle early; what SO
    // sets in that cycle is then to be overwritten.
    const uint32_t op = r->cpu.IR >> 3;
    const bool adds = (op & 0x63u) == 0x63u && (op & 0x1Fu) != 0x0Bu;
    if (r->so && !(adds && r->write && !(r->pins & M6502_RW))) {
        r->cpu.P |= M6502_VF;  // byte ready in the cycle before this one
    }
    r->so = false;
    ref_via_begin(&r->via[0]);
    ref_via_begin(&r->via[1]);
    r->pins &= ~M6502_IRQ;
    if (ref_via_irq(&r->via[0]) || ref_via_irq(&r->via[1])) {
        r->pins |= M6502_IRQ;
    }
    // The disk and the bus in this cycle.
    fake_disk_cycle(&r->disk, &r->io);
    const uint8_t lines = ref_lines(r, k);
    const uint8_t head =
        (uint8_t)((r->via[1].ora & r->via[1].ddra) | (r->io.data & ~r->via[1].ddra));
    const bool ready = r->io.byte_ready && ref_ca2(&r->via[1]);
    const bool atn = lines & D1541_ATN;
    const bool edge = atn != r->atn && atn == ((r->via[0].pcr & 1u) != 0);
    r->atn = atn;
    if (ready) {
        r->via[1].ca2_wait = false;
    }

    // The access.
    const uint16_t a = (uint16_t)(r->pins & 0xFFFFu);
    r->addr = a;
    r->write = !(r->pins & M6502_RW);
    r->sync = (r->pins & M6502_SYNC) != 0;
    const unsigned n = a >> 10 & 1u;
    const uint8_t pa = n ? head : (uint8_t)(r->via[0].ora | ~r->via[0].ddra);
    if (r->write) {
        r->data = (uint8_t)(r->pins >> 16);
        if (!(a & 0x8000u)) {
            if (!(a & 0x1800u)) {
                r->ram[a & 0x7FFu] = r->data;
            } else if ((a & 0x1800u) == 0x1800u) {
                ref_via_write(&r->via[n], a & 15u, r->data);
            }
        }
    } else {
        uint8_t pb = 0xFFu;
        if (n) {
            pb &= (uint8_t)~((r->io.sync ? 0x80u : 0u) | (r->io.protect ? 0x10u : 0u));
        } else {
            pb = (uint8_t)(0x1Au | r->jumpers << 5 | (lines & D1541_ATN ? 0x80u : 0u) |
                           (lines & D1541_CLK ? 4u : 0u) | (lines & D1541_DATA ? 1u : 0u));
        }
        if (a & 0x8000u) {
            r->data = r->rom[a & 0x3FFFu];
        } else if (!(a & 0x1800u)) {
            r->data = r->ram[a & 0x7FFu];
        } else if ((a & 0x1800u) == 0x1800u) {
            r->data = ref_via_read(&r->via[n], a & 15u, pa, pb);
        } else {
            r->data = (uint8_t)(a >> 8);
        }
        M6502_SET_DATA(r->pins, (uint64_t)r->data);
    }
    // Edges of this cycle show in the next one, so after what the access cleared.
    if (ready) {
        ref_via_edge(&r->via[1], head);
        r->so = true;
    }
    if (edge) {
        ref_via_edge(&r->via[0], 0xFFu);
    }
    ref_signals(r);
}

static inline void ref_init(ref_t *r, const uint8_t *rom, const uint8_t *lines, uint8_t jumpers,
                            uint32_t seed) {
    memset(r, 0, sizeof(*r));
    r->pins = m6502_init(&r->cpu, &(m6502_desc_t){0});
    r->rom = rom;
    r->lines = lines;
    r->jumpers = jumpers;
    for (int n = 0; n < 2; n++) {
        r->via[n].pb7 = true;
        r->via[n].pb6 = 0x40;
        r->via[n].t1_under = true;  // loads its latch in the first cycle
    }
    r->atn = lines[-1] & D1541_ATN;
    fake_disk_init(&r->disk, seed);
    ref_signals(r);
}

#endif
