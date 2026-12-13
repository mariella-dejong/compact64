// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The seldom used parts of the bus loop's 6526 model, see cia_core.h.

#include "cia_core.h"

#include <stddef.h>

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
    cia_core_ports(k, cia);
}

void CIA_FN(cia_core_serial_load)(cia_t *cia) {
    cia->sr = cia->sdr;
    cia->sdr_full = false;
    cia->sr_count = 16;
}

// An underflow of timer A in output mode. Returns the ICR bit it sets.
uint32_t CIA_FN(cia_core_serial_out)(cia_t *cia) {
    if (!cia->sr_count) {
        return 0;
    }
    cia->cnt_out = !cia->cnt_out;
    if (!cia->cnt_out) {
        cia->sp_out = cia->sr & 0x80;
        cia->sr = (uint8_t)(cia->sr << 1);
    }
    return --cia->sr_count ? 0 : CIA_INT_SP;
}

// A rising CNT edge in input mode. Returns the ICR bit it sets, with the
// byte in cia->sdr.
uint32_t CIA_FN(cia_core_serial_in)(cia_t *cia, bool sp) {
    cia->sr = (uint8_t)((cia->sr << 1) | (sp ? 1 : 0));
    if (++cia->sr_count < 8) {
        return 0;
    }
    cia->sdr = cia->sr;
    cia->sr_count = 0;
    return CIA_INT_SP;
}

// Switching the serial port's direction ends a transfer.
void CIA_FN(cia_core_serial_stop)(cia_t *cia) {
    cia->sr_count = 0;
    cia->sdr_full = false;
    cia->cnt_out = true;
}

// TOD as in cia6526.c, which sets the alarm's bit in cia->icr. Both return
// the ICR bit set.
uint32_t CIA_FN(cia_core_tod_write)(cia_t *cia, unsigned reg, uint8_t value) {
    cia->icr = 0;
    cia_write(cia, reg, value);
    return cia->icr;
}

uint32_t CIA_FN(cia_core_tod_edge)(cia_t *cia) {
    cia->icr = 0;
    cia_tod_tick(cia);
    return cia->icr;
}
