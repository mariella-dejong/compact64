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

// As serial_out() in cia6526.c. With timer A at its fastest every clock comes
// here, so what a byte needs only once is behind one branch, and sr_busy is
// not kept (see cia_core_serial_dir()).
uint32_t CIA_FN(cia_core_serial_out)(cia_core_t *k, uint32_t p) {
    uint32_t sr = k->sr_out, n = 0;
    if (p & CIA_CORE_P_TX_CNT) {
        n = 1u;
        if (sr & CIA_CORE_TX_CLK) {
            // CNT falls: the next bit, from bit 31, to SP, and the count.
            sr = ((sr & 0xFF000000u) << 1) | ((sr >> 31) ? CIA_CORE_SP : 0) |
                 (((sr & CIA_CORE_TX_KEEP) + CIA_CORE_TX_ONE) & CIA_CORE_TX_KEEP);
            n |= (sr & CIA_CORE_TX_COUNT) ? CIA_CORE_P_TX_FELL : CIA_CORE_P_TX_DONE;
        } else {
            sr |= CIA_CORE_CNT;
        }
    }
    if (p & CIA_CORE_P_TX_TOGGLE) {
        sr ^= CIA_CORE_TX_CLK;
        n |= CIA_CORE_P_TX_CNT;
    }
    uint32_t go = sr & (CIA_CORE_TX_ACTIVE | CIA_CORE_TX_CLK);
    if (__builtin_expect(p & (CIA_CORE_P_TX_DONE | CIA_CORE_P_TX_NEXT | CIA_CORE_P_TX_LOAD | CIA_CORE_P_TX_WRITTEN), 0)) {
        if (p & CIA_CORE_P_TX_DONE) {
            n |= CIA_CORE_P_TX_NEXT | 2u;
        }
        if ((p & CIA_CORE_P_TX_NEXT) && !(sr & CIA_CORE_TX_FULL)) {
            sr &= ~CIA_CORE_TX_ACTIVE;
            go = sr & CIA_CORE_TX_CLK;
        }
        if ((sr & CIA_CORE_TX_FULL) && (!(sr & CIA_CORE_TX_ACTIVE) || (p & CIA_CORE_P_TX_NEXT))) {
            sr = (sr & 0x00FFFFFFu & ~CIA_CORE_TX_FULL) | CIA_CORE_TX_ACTIVE | (k->ctrl << 24);
        }
        if (p & CIA_CORE_P_TX_WRITTEN) {
            sr |= CIA_CORE_TX_FULL;
            n |= CIA_CORE_P_TX_LOAD;
        }
    }
    if ((p & CIA_P_RELOAD) && go) {
        n |= (p & (CIA_CORE_P_TX_TOGGLE | CIA_CORE_P_TX_HELD)) ? CIA_CORE_P_TX_HELD : CIA_CORE_P_TX_TOGGLE;
    }
    k->sr_out = sr;
    return n;
}

// As the write to CRA in cia6526.c. In input mode, sr_in has the counter.
uint32_t CIA_FN(cia_core_serial_dir)(cia_core_t *k) {
    const uint32_t sr = k->sr_out, p = k->pipes;
    // sr_busy is the counter one clock ago: before the bit of FELL or DONE.
    uint32_t busy = (sr & CIA_CORE_TX_COUNT) / CIA_CORE_TX_ONE;
    if (p & (CIA_CORE_P_TX_FELL | CIA_CORE_P_TX_DONE)) {
        busy = (busy - 1u) & 7u;
    }
    const bool cut = busy || k->sr_in != 1u;
    uint32_t count = 0;
    if ((p & CIA_CORE_P_TX_TOGGLE) && !(sr & CIA_CORE_TX_CLK)) {
        count = ((sr & CIA_CORE_TX_COUNT) / CIA_CORE_TX_ONE + 1u) & 7u;
    }
    k->sr_in = (1u << count) | ((sr >> 24) & ((1u << count) - 1u));
    k->sr_out = (sr & CIA_CORE_SP) | CIA_CORE_CNT;
    k->pipes = p & ~(CIA_CORE_P_TX | CIA_CORE_P_TX_FELL);
    return cut;
}

// TOD as in cia6526.c, which sets the alarm's bit in cia->icr. Both return
// the ICR bit set.
uint32_t CIA_FN(cia_core_tod_write)(cia_t *cia, unsigned reg, uint8_t value) {
    cia->icr = 0;
    cia->tod_next_ok = false;
    cia_write(cia, reg, value);
    return cia->icr;
}

// tod_count() in cia6526.c for the register at bit pos of *tod.
static inline __attribute__((always_inline)) bool tod_count(uint32_t *tod, unsigned pos) {
    const uint32_t v = (*tod >> pos) & 0x7Fu;
    uint32_t to = (v & 0x70u) | ((v + 1u) & 0x0Fu);
    if ((v & 0x0Fu) == 9u) {
        to = v == 0x59u ? 0 : (v + 7u) & 0x7Fu;
    }
    *tod = (*tod & ~(0x7Fu << pos)) | (to << pos);
    return v == 0x59u;
}

// What the next tick makes of TOD: as cia_tod_tick(), but on one word. The bus
// loop has little time even for the carries, so it calls this in a pass with
// time to spare, after a reset, a tick or a write to TOD or the alarm.
void CIA_FN(cia_core_tod_prepare)(cia_t *cia) {
    uint32_t tod, alarm;  // tenths in bits 0 to 7, hours in bits 24 to 31
    memcpy(&tod, cia->tod, sizeof(tod));
    memcpy(&alarm, cia->alarm, sizeof(alarm));
    const uint32_t tenths = tod & 0xFu;
    tod = (tod & ~0xFu) | ((tenths + 1u) & 0xFu);
    if (tenths == 9u) {
        tod &= ~0xFu;
        if (tod_count(&tod, 8) && tod_count(&tod, 16)) {
            const uint32_t h = (tod >> 24) & 0x1Fu;
            const uint32_t to = h == 0x12u ? 0x01u : h == 0x09u ? 0x10u : (h & 0x10u) | ((h + 1u) & 0x0Fu);
            tod = (tod & 0x80FFFFFFu) | (to << 24);
            if (to == 0x12u) {
                tod ^= 0x80000000u;
            }
        }
    }
    cia->tod_next = tod;
    cia->tod_next_match = tod == alarm;
    cia->tod_next_ok = true;
}

// The tenths move, without that preparation.
uint32_t CIA_FN(cia_core_tod_edge)(cia_t *cia) {
    cia_core_tod_prepare(cia);
    memcpy(cia->tod, &cia->tod_next, sizeof(cia->tod));
    cia->tod_div = 0;
    cia->tod_next_ok = false;
    const bool before = cia->tod_match;
    cia->tod_match = cia->tod_next_match;
    return cia->tod_match && !before ? CIA_INT_ALARM : 0;
}
