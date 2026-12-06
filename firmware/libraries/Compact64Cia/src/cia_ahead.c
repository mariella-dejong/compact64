// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Cycles ahead, see cia_ahead.h.

#include "cia_ahead.h"

#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)
#include "pico.h"
#pragma GCC optimize("O3")
#define CIA_FN(name) __not_in_flash_func(name)
#else
#define CIA_FN(name) name
#endif

_Static_assert(sizeof(cia_t) % 4 == 0 && _Alignof(cia_t) >= 4, "cia_t copies as words");

typedef uint32_t __attribute__((may_alias)) word_t;

void CIA_FN(cia_ahead_copy)(cia_t *dst, const cia_t *src) {
    const word_t *s = (const word_t *)src;
    word_t *d = (word_t *)dst;
    for (unsigned w = 0; w < sizeof(cia_t) / 4; w++) {
        d[w] = s[w];
    }
}

bool CIA_FN(cia_ahead_extend)(cia_ahead_t *a, const cia_t *cur) {
    if (a->n >= CIA_AHEAD_DEPTH) {
        return false;
    }
    const cia_t *last = a->n ? &a->st[cia_ahead_slot(a, a->n - 1u)] : cur;
    const unsigned i = cia_ahead_slot(a, a->n);
    cia_t *next = &a->st[i];
    cia_ahead_copy(next, last);
    // The inputs stay as they are (cia_ahead_expected): no CNT or ~FLAG
    // edge. First the quiet cycles, as cia_clock_quiet() would do them.
    const unsigned k = next->quiet;
    if (k) {
        next->quiet = 0;
        next->ta.counter = (uint16_t)(next->ta.counter - k * next->quiet_dec_a);
        next->tb.counter = (uint16_t)(next->tb.counter - k * next->quiet_dec_b);
        // A started interrupt (irq_pipe) reaches bit 7 in the first one.
        const bool out = next->irq_out || next->irq_pipe;
        next->irq_pin = k == 1 ? next->irq_prev : out;
        next->irq_out = out;
        next->irq_pipe = 0;
        next->irq_prev = out;
        next->pc = k == 1 && next->pc_next;
        next->pc_next = false;
    }
    cia_clock_full(next);
    for (unsigned w = 0; w < 4; w++) {
        a->img[i][w] = cia_ahead_image_word(next, w);
    }
    a->n++;
    return true;
}
