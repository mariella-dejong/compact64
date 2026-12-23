// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Checks the model the bus loop runs (cia_core.h) against the reference
// (cia6526.c): the same random accesses and inputs go through both, and
// after each cycle every register and every output must be the same. The
// accesses favour what makes timers, interrupts and the serial port busy:
// small latches, starts and stops in every mode, one-shot, force loads,
// interrupt masks, CNT and ~FLAG edges, TOD ticks and alarms.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cia_core.h"
#include "cia_pass.h"

static uint32_t rng;

static uint32_t rnd(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static uint8_t value_for(unsigned reg) {
    const uint32_t r = rnd();
    switch (reg) {
    case CIA_TALO:
    case CIA_TBLO:
        return (r & 3u) ? (uint8_t)((r >> 8) & 0x0Fu) : (uint8_t)(r >> 8);
    case CIA_TAHI:
    case CIA_TBHI:
        return (r & 7u) ? 0 : (uint8_t)((r >> 8) & 1u);
    case CIA_CRA:
    case CIA_CRB:
        // Mostly started; TOD bits rarely, as they change TOD writes.
        return (uint8_t)(((r >> 8) & 0x7Fu) | ((r & 0x10u) ? 0x01 : 0) | ((r & 0x3E0u) ? 0 : 0x80));
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR:
        // Mostly 0 or 1, so that TOD often matches the alarm (0 after a
        // reset).
        return (r & 3u) ? (uint8_t)((r >> 8) & 1u) : (uint8_t)(r >> 8);
    default:
        return (uint8_t)(r >> 8);
    }
}

// The bus loop's side: the core, and what the loop keeps itself.
typedef struct {
    cia_core_t k;
    cia_t cia;
    uint32_t image[4];
    uint32_t levels;
    bool cnt_pin, sp_pin;  // as the loop last set them
    bool irq, pc;
    uint32_t prev, cnt_sp;  // the last rise word, and CNT and SP as last set (cia_pass_edges())
    unsigned long first, late;  // writes before and after the clock
    unsigned long early, again; // clocks before the access, and ICR reads after them
    unsigned long asked, why_cnt, why_flag, why_reload;  // passes that could go early, and why not
} dut_t;

static void dut_init(dut_t *d, cia_model_t model) {
    memset(d, 0, sizeof(*d));
    cia_init(&d->cia, model);
    cia_core_init(&d->k, &d->cia);
    d->levels = cia_core_levels(&d->k);
    d->image[0] = cia_core_ports_word(&d->cia, 0xFFFF);
    d->image[2] = cia_core_tod_word(&d->cia);
    d->image[1] = d->k.counters;
    d->image[3] = d->k.ctrl;
    d->prev = EDGES;  // as cia_bus_run() starts
    d->cnt_sp = d->k.sr_out;
    d->cnt_pin = d->sp_pin = true;
}

// The rise word as the rise sampler pushes it (GPIO0 to GPIO26): PHI2 high,
// ~RESET high, CNT, SP and ~FLAG at their levels, and everything else as it
// may be at the rise: the data bus, A0 to A3, R/~W and ~CS (not valid yet
// at the rise), the controller pins and ~IRQ.
static uint32_t rise_word(bool cnt, bool sp, bool flag) {
    const uint32_t any = CIA_S_D | (0xFu << CIA_GPIO_A0) | (0x7Fu << 14) | (1u << CIA_GPIO_IRQ) | CIA_S_RW | CIA_S_CS;
    return (rnd() & any & ~(uint32_t)CIA_S_RESET) | (1u << CIA_GPIO_PHI2) | CIA_S_RESET | (cnt ? CIA_S_CNT : 0) |
           (sp ? CIA_S_SP : 0) | (flag ? CIA_S_FLAG : 0);
}

// One pass of the bus loop. access: -1 none, else the register. early: the
// pass is in time, so the clock goes before the access where
// cia_pass_tail() lets it, as in the bus loop. The edges come from the
// rise words through cia_pass_edges(), as in the bus loop.
static void dut_cycle(dut_t *d, int reg, bool write, uint8_t v, bool tod, bool cnt_pin, bool sp, bool flag,
                      bool early) {
    d->irq = cia_core_irq(&d->k);
    d->pc = reg == CIA_PRB;
    unsigned chg = 0;
    uint32_t s = rise_word(cnt_pin, sp, flag);
    const uint32_t edges = cia_pass_edges(&s, &d->prev, EDGES | EDGE_OTHER, d->cnt_sp);
    const bool cnt = s & CIA_S_CNT;
    const bool rise = edges & s & CIA_S_CNT;
    if (early) {
        d->asked++;
        d->why_cnt += (edges & CIA_S_CNT) != 0;
        d->why_flag += (edges & CIA_S_FLAG) != 0;
        d->why_reload += !cia_core_no_reload(&d->k);
    }
    early = early && cia_pass_tail(false, edges, &d->k);
    const cia_core_before_t before = cia_core_before(&d->k);
    bool late = false;
    if (early) {
        // The clock, then the access.
        chg = cia_core_clock(&d->k, &d->cia, 0);
        d->early++;
        if (reg >= 0 && !write) {
            if (reg == CIA_ICR) {
                cia_core_read_icr_late(&d->k);
                d->again++;
            } else {
                chg |= cia_core_read_effects(&d->k, &d->cia, (unsigned)reg);
            }
        } else if (reg >= 0) {
            late = true;
        }
        goto after_clock;
    }
    if (reg >= 0 && !write) {
        chg = cia_core_read_effects(&d->k, &d->cia, (unsigned)reg);
    } else if (reg >= 0) {
        late = !cia_core_write_first(&d->k, (unsigned)reg, rise);
        if (!late) {
            chg = cia_core_write(&d->k, &d->cia, (unsigned)reg, v, cnt);
            d->first++;
        }
    }
    uint32_t step = 0;
    if (edges & CIA_S_CNT) {
        step = cia_core_cnt(&d->k, &d->cia, cnt, sp);
    }
    if (edges & ~s & CIA_S_FLAG) {
        cia_core_flag(&d->k);
    }
    chg |= cia_core_clock(&d->k, &d->cia, step);
after_clock:
    if (late) {
        chg |= cia_core_write_late(&d->k, &d->cia, &before, (unsigned)reg, v, cnt, rise, sp);
        d->late++;
    }
    if (tod) {
        chg |= cia_core_tod(&d->k, &d->cia);
    }
    if (chg & CIA_CORE_LEVELS) {
        d->levels = cia_core_levels(&d->k);
    }
    if (chg & CIA_CORE_SERIAL) {
        const bool drives = cia_core_serial_drives(&d->k);
        d->cnt_pin = !drives || (d->k.sr_out & CIA_CORE_CNT);
        d->sp_pin = !drives || (d->k.sr_out & CIA_CORE_SP);
        // As show_serial_now(): the next pass takes CNT as set here.
        d->prev |= cia_pass_own_cnt(&d->k);
        d->cnt_sp = d->k.sr_out;
    }
    d->image[1] = d->k.counters;
    d->image[3] = d->k.ctrl;
    if (chg & CIA_CORE_PORTS) {
        d->image[0] = cia_core_ports_word(&d->cia, 0xFFFF);
    }
    if (chg & CIA_CORE_TOD) {
        d->image[2] = cia_core_tod_word(&d->cia);
    }
}

static int compare(const dut_t *d, const cia_t *r, unsigned seed, unsigned cycle) {
    for (unsigned i = 0; i < 16; i++) {
        const uint8_t got = (uint8_t)(d->image[i >> 2] >> (8u * (i & 3u)));
        if (got != cia_peek(r, i)) {
            printf("seed %u cycle %u: register %u is %02x, not %02x\n", seed, cycle, i, got, cia_peek(r, i));
            return 1;
        }
    }
    const uint32_t levels = cia_pa_out(r) | ((uint32_t)cia_pb_out(r) << 8);
    if (d->irq != cia_irq(r) || d->levels != levels || d->pc != r->pc || d->cnt_pin != r->cnt_out ||
        d->sp_pin != (!(r->ta.cr & 0x40) || r->sp_out)) {
        printf("seed %u cycle %u: outputs differ: irq %d/%d levels %04x/%04x pc %d/%d cnt %d/%d sp %d/%d\n", seed,
               cycle, d->irq, cia_irq(r), (unsigned)d->levels, (unsigned)levels, d->pc, r->pc, d->cnt_pin,
               r->cnt_out, d->sp_pin, !(r->ta.cr & 0x40) || r->sp_out);
        return 1;
    }
    return 0;
}

int main(int argc, char **argv) {
    const unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 1000;
    const unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 20000;
    unsigned long first = 0, late = 0, early = 0, again = 0;
    unsigned long asked = 0, why_cnt = 0, why_flag = 0, why_reload = 0;
    unsigned long total = 0, underflows = 0, starts = 0, bytes = 0, alarms = 0;
    int failed = 0;
    for (unsigned seed = 1; seed <= seeds && !failed; seed++) {
        rng = seed * 2654435761u | 1u;
        // Each seed has its own mix: how busy the bus is and how often the
        // inputs move.
        const uint32_t access_in = 1u + (rnd() % 64u);
        const uint32_t edge_in = 2u + (rnd() % 400u);
        // Every fourth one keeps the serial port busy: fast bytes out, and
        // its direction switched at any time.
        const bool serial = seed % 4u == 0;
        // Every fourth other one writes the timers' control registers and
        // latches back to back, with fast CNT edges: writes that come after
        // the clock in the bus loop (cia_core_write_late()).
        const bool controls = seed % 4u == 2;
        const cia_model_t model = (seed % 3u) ? CIA_MODEL_6526 : CIA_MODEL_8521;
        dut_t d;
        cia_t r;
        dut_init(&d, model);
        cia_init(&r, model);
        bool cnt = true;
        for (unsigned c = 0; c < n && !failed; c++) {
            if (rnd() % edge_in == 0) {
                cnt = !cnt;
            }
            const bool flag = rnd() % edge_in != 0;
            const bool sp = rnd() & 1u;
            const bool tod = rnd() % (edge_in * 4u) == 0;
            int reg = -1;
            bool write = false;
            uint8_t v = 0;
            if (controls) {
                static const uint8_t regs[8] = {CIA_CRA, CIA_CRB, CIA_CRA, CIA_CRB, CIA_TAHI, CIA_TBHI, CIA_TALO, CIA_ICR};
                if (rnd() & 1u) {
                    cnt = !cnt;
                }
                if (rnd() % 3u) {
                    reg = regs[rnd() & 7u];
                    write = true;
                    v = value_for((unsigned)reg);
                }
            } else if (rnd() % access_in == 0) {
                reg = (int)(rnd() & 0xFu);
                write = rnd() & 1u;
                v = value_for((unsigned)reg);
                if (serial && (rnd() & 3u)) {
                    static const uint8_t regs[4] = {CIA_SDR, CIA_SDR, CIA_CRA, CIA_TALO};
                    reg = regs[rnd() & 3u];
                    write = true;
                    v = reg == CIA_SDR    ? (uint8_t)rnd()
                        : reg == CIA_TALO ? (uint8_t)(rnd() & 3u)
                                          : (uint8_t)(0x01u | ((rnd() & 3u) ? 0x40u : 0));
                }
            }
            // In half of the seeds both models see their own CNT, as on the
            // board. While the CIA drives CNT (serial output) no one else
            // pulls it low, as in a C64, and the line is its own: the bus
            // loop takes it from what it set (cia_pass_own_cnt()).
            const bool out = r.ta.cr & 0x40u;
            const bool cnt_in = out ? r.cnt_out : cnt && ((seed & 8u) || r.cnt_out);
            r.cnt_in = cnt_in;
            r.flag_in = flag;
            r.sp_in = sp;
            if (reg >= 0) {
                if (write) {
                    cia_write(&r, (unsigned)reg, v);
                } else {
                    cia_read_effects(&r, (unsigned)reg);
                }
            }
            if (tod) {
                cia_tod_tick(&r);
            }
            const uint8_t icr = r.icr;
            cia_clock(&r);
            // Every other cycle with the clock first where it may.
            dut_cycle(&d, reg, write, v, tod, cnt_in, sp, flag, ((seed + c) & 1u) != 0);
            underflows += r.ta.underflow + r.tb.underflow;
            starts += r.irq_out && !r.irq_prev;
            bytes += (r.icr & ~icr & CIA_INT_SP) != 0;
            alarms += (r.icr & CIA_INT_ALARM) != 0;
            total++;
            failed |= compare(&d, &r, seed, c);
        }
        first += d.first;
        late += d.late;
        early += d.early;
        again += d.again;
        asked += d.asked;
        why_cnt += d.why_cnt;
        why_flag += d.why_flag;
        why_reload += d.why_reload;
    }
    (void)starts;
    printf("core: %lu cycles, %lu underflows, %lu serial bytes, %lu cycles with an alarm\n", total, underflows, bytes,
           alarms);
    printf("core: %lu writes before the clock, %lu after it\n", first, late);
    printf("core: %lu clocks before the access, %lu of them with a read of ICR after it\n", early, again);
    printf("core: of %lu passes in time, not first for a CNT edge %lu, a ~FLAG edge %lu, a reload %lu\n", asked,
           why_cnt, why_flag, why_reload);
    // The clock must go first in most passes that are in time (#250: on the
    // bench it never did).
    if (asked && early * 2u < asked) {
        printf("core: FAIL: the clock went first in only %lu of %lu passes in time\n", early, asked);
        failed = 1;
    }
    printf(failed ? "core: FAIL\n" : "core: all cycles match the reference\n");
    return failed;
}
