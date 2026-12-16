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

uint32_t CIA_FN(cia_core_tod_edge)(cia_t *cia) {
    // Nine times out of ten only the tenths move: no carry.
    uint32_t tod, alarm;
    memcpy(&tod, cia->tod, sizeof(tod));
    if ((tod & 0xFu) < 9u) {
        tod++;  // register 8, the tenths, in bits 0 to 7
        memcpy(cia->tod, &tod, sizeof(tod));
        memcpy(&alarm, cia->alarm, sizeof(alarm));
        cia->tod_div = 0;
        const bool before = cia->tod_match;
        cia->tod_match = tod == alarm;
        return cia->tod_match && !before ? CIA_INT_ALARM : 0;
    }
    cia->icr = 0;
    cia_tod_tick(cia);
    return cia->icr;
}
