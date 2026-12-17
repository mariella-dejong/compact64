// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The seldom used parts of the bus loop's 6526 model, see cia_core.h.

#include "cia_core.h"

#include <stddef.h>
#include <string.h>

// On the RP2350 all of this runs in the bus loop, so from SRAM.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040)
#include "pico.h"
#pragma GCC optimize("O3")
#define CIA_FN(name) __not_in_flash_func(name)
#else
#define CIA_FN(name) name
#endif

_Static_assert(offsetof(cia_t, ddra) % 2 == 0 && offsetof(cia_t, ddrb) == offsetof(cia_t, ddra) + 1,
               "DDRA, DDRB in register order");
_Static_assert(offsetof(cia_t, tod) % 4 == 0 && offsetof(cia_t, tod_latch) % 4 == 0, "TOD words");

void CIA_FN(cia_core_init)(cia_core_t *k, const cia_t *cia) {
    k->counters = 0xFFFFFFFFu;
    k->latches = 0xFFFFFFFFu;
    k->pipes = 0;
    k->feed = 0;
    k->ctrl = 0;
    k->mask = 0;
    k->irq_now = cia->model == CIA_MODEL_8521 ? CIA_CORE_IRQ : 0;
    k->b_counts = 0;
    k->toggles = 0;
    k->on_pb = 0;
    k->sr_in = 1;
    k->sr_out = CIA_CORE_CNT | CIA_CORE_SP;
    cia_core_ports(k, cia);
}

// An underflow of timer A while a byte is shifted out: CNT toggles, and when
// it falls, SP takes the next bit. sr: cia_core_t.sr_out.
uint32_t CIA_FN(cia_core_shift_out)(uint32_t sr) {
    sr = (sr ^ CIA_CORE_CNT) - CIA_CORE_SR_ONE;
    if (!(sr & CIA_CORE_CNT)) {
        sr = (sr & CIA_CORE_SR_LEFT) | ((sr >> 31) ? CIA_CORE_SP : 0) | ((sr & 0x7F000000u) << 1);
    }
    return sr;
}

// TOD as in cia6526.c, which sets the alarm's bit in cia->icr. Both return
// the ICR bit set.
uint32_t CIA_FN(cia_core_tod_write)(cia_t *cia, unsigned reg, uint8_t value) {
    cia->icr = 0;
    cia_write(cia, reg, value);
    return cia->icr;
}

// The next BCD value.
static inline __attribute__((always_inline)) uint32_t bcd_next(uint32_t v) {
    return (v & 0xFu) == 9u ? v + 7u : v + 1u;
}

// The tenths move: as cia_tod_tick(), but on one word, as the bus loop has
// little time even for the carries.
uint32_t CIA_FN(cia_core_tod_edge)(cia_t *cia) {
    uint32_t tod, alarm;  // tenths in bits 0 to 7, hours in bits 24 to 31
    memcpy(&tod, cia->tod, sizeof(tod));
    memcpy(&alarm, cia->alarm, sizeof(alarm));
    const uint32_t tenths = tod & 0xFu;
    tod = (tod & ~0xFu) | ((tenths + 1u) & 0xFu);
    if (tenths == 9u) {
        uint32_t v = (tod >> 8) & 0xFFu;
        v = v == 0x59u ? 0 : bcd_next(v) & 0xFFu;
        tod = (tod & 0xFFFF0000u) | (v << 8);
        if (v == 0) {
            v = (tod >> 16) & 0xFFu;
            v = v == 0x59u ? 0 : bcd_next(v) & 0xFFu;
            tod = (tod & 0xFF000000u) | (v << 16);
            if (v == 0) {
                const uint32_t pm = tod & 0x80000000u;
                v = (tod >> 24) & 0x1Fu;
                tod = v == 0x11u ? (0x12000000u | pm) ^ 0x80000000u : ((v == 0x12u ? 1u : bcd_next(v)) << 24) | pm;
            }
        }
    }
    memcpy(cia->tod, &tod, sizeof(tod));
    cia->tod_div = 0;
    const bool before = cia->tod_match;
    cia->tod_match = tod == alarm;
    return cia->tod_match && !before ? CIA_INT_ALARM : 0;
}
