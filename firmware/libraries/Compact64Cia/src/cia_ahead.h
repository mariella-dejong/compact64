// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Cycles ahead (#182): the model's state after the next few full cycles,
// worked out before they come, for the bus loop (cia_bus.c). Portable C, so
// that tools/cia/test (ahead.c) checks it against the reference model.
//
// A full model cycle (cia_clock_full) takes longer than the bus loop has
// between a PHI2 fall and the data of a read in the next cycle. But a full
// cycle often comes at a known time, when a timer underflows: the model's
// quiet field says how many quiet cycles come first. So when the loop has
// time to spare, it works out the state after each of the next full cycles
// (the cycles ahead), each from the one before (cia_ahead_extend), assuming
// that from now on:
//   - the 6510 does not access the chip, or reads a register whose read has
//     no side effects (all but PRB, TOD 10ths, TOD hours and ICR);
//   - there is no TOD edge;
//   - CNT and ~FLAG stay as they are.
// The loop checks that in every cycle (cia_ahead_expected) and drops the
// cycles ahead (cia_ahead_drop) when it does not hold. While it holds, the
// quiet cycles step the model as usual, and when the current state has no
// quiet cycles left, the next cycle is the first cycle ahead
// (cia_ahead_holds): its state is already there (cia_ahead_take), and the
// loop only shows its register image, then copies it to the current state
// (cia_ahead_copy).
//
// SP does not matter in these cycles (the serial port only takes it at a
// rising edge of CNT), but the state keeps its level: cia_ahead_take sets it.
// The port pins PRA and PRB read are set by the board after each cycle,
// so the loop copies them into the cycles ahead (cia_ahead_set_pins).

#ifndef CIA_AHEAD_H
#define CIA_AHEAD_H

#include <stdbool.h>
#include <stdint.h>

#include "cia6526.h"

#ifdef __cplusplus
extern "C" {
#endif

// Cycles ahead at most: an underflow takes three full cycles in a row (the
// underflow, the reload, the first count), and timer B or the interrupt
// output may add one.
#define CIA_AHEAD_DEPTH 4

typedef struct {
    cia_t st[CIA_AHEAD_DEPTH];         // ring of the cycles ahead, in order: each follows
                                       // the quiet cycles of the one before
    uint32_t img[CIA_AHEAD_DEPTH][4];  // register image of each (cia_ahead_image_word)
    uint8_t head;                      // the next cycle ahead: st[head]
    uint8_t n;                         // cycles ahead
} cia_ahead_t;

// The read driver's register image (cia_bus.pio): word i holds registers 4i
// to 4i + 3, register 4i in bits 0 to 7.
static inline __attribute__((always_inline)) uint32_t cia_ahead_image_word(const cia_t *cia, unsigned i) {
    switch (i) {
    case 0:
        return (uint32_t)cia->pa_pins | ((uint32_t)cia->pb_pins << 8) | ((uint32_t)cia->ddra << 16) |
               ((uint32_t)cia->ddrb << 24);
    case 1:
        return (uint32_t)cia->ta.counter | ((uint32_t)cia->tb.counter << 16);
    case 2: {
        const uint8_t *t = cia->tod_latched ? cia->tod_latch : cia->tod;
        return (uint32_t)t[0] | ((uint32_t)t[1] << 8) | ((uint32_t)t[2] << 16) | ((uint32_t)t[3] << 24);
    }
    default:
        return (uint32_t)cia->sdr | ((uint32_t)(cia->icr | (cia->irq_out ? 0x80 : 0)) << 8) |
               ((uint32_t)cia->ta.cr << 16) | ((uint32_t)cia->tb.cr << 24);
    }
}

static inline unsigned cia_ahead_slot(const cia_ahead_t *a, unsigned k) {
    const unsigned i = a->head + k;
    return i >= CIA_AHEAD_DEPTH ? i - CIA_AHEAD_DEPTH : i;
}

static inline void cia_ahead_init(cia_ahead_t *a) {
    a->head = 0;
    a->n = 0;
}

static inline void cia_ahead_drop(cia_ahead_t *a) { a->n = 0; }

// Reads whose side effects change the state.
#define CIA_AHEAD_READ_EFFECTS ((1u << CIA_PRB) | (1u << CIA_TOD10) | (1u << CIA_TODHR) | (1u << CIA_ICR))

// Whether this cycle is as the cycles ahead expect, with cur the current
// state: selected and read with register reg, or not selected; tod: a TOD
// edge in this cycle; cnt, flag: the CNT and ~FLAG levels in it.
static inline bool cia_ahead_expected(const cia_t *cur, bool selected, bool read, unsigned reg, bool tod, bool cnt,
                                      bool flag) {
    return !tod && cnt == cur->cnt_prev && flag == cur->flag_prev &&
           (!selected || (read && !((CIA_AHEAD_READ_EFFECTS >> (reg & 0xFu)) & 1u)));
}

// Whether this cycle is the next cycle ahead: there is one, the current
// state has no quiet cycles left, and the cycle is as expected.
static inline bool cia_ahead_holds(const cia_ahead_t *a, const cia_t *cur, bool selected, bool read, unsigned reg,
                                   bool tod, bool cnt, bool flag) {
    return a->n && !cur->quiet && cia_ahead_expected(cur, selected, read, reg, tod, cnt, flag);
}

// Takes the next cycle ahead: returns its state, and its register image in
// *img; sp: the SP level in the cycle. Call only when cia_ahead_holds() says
// so. The state stays valid until the next cia_ahead_extend().
static inline cia_t *cia_ahead_take(cia_ahead_t *a, bool sp, const uint32_t **img) {
    const unsigned i = a->head;
    a->head = (uint8_t)cia_ahead_slot(a, 1);
    a->n--;
    cia_t *c = &a->st[i];
    c->sp_in = sp;
    *img = a->img[i];
    return c;
}

// After the board has changed PRA or PRB in the current state cur: the same
// pins in the cycles ahead.
static inline void cia_ahead_set_pins(cia_ahead_t *a, const cia_t *cur) {
    for (unsigned k = 0; k < a->n; k++) {
        const unsigned i = cia_ahead_slot(a, k);
        a->st[i].pa_pins = cur->pa_pins;
        a->st[i].pb_pins = cur->pb_pins;
        a->img[i][0] = cia_ahead_image_word(&a->st[i], 0);
    }
}

// Quiet cycles before the next full cycle not yet worked out.
static inline unsigned cia_ahead_gap(const cia_ahead_t *a, const cia_t *cur) {
    return a->n ? a->st[cia_ahead_slot(a, a->n - 1u)].quiet : cur->quiet;
}

// Copies a state (a plain word copy: memcpy lives in flash on the RP2350).
void cia_ahead_copy(cia_t *dst, const cia_t *src);

// Works out one more cycle ahead, if there is room: the full cycle after the
// quiet cycles of the last state known (cur if there is none ahead).
// Returns true if it did.
bool cia_ahead_extend(cia_ahead_t *a, const cia_t *cur);

#ifdef __cplusplus
}
#endif

#endif
