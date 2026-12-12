// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Checks the fast paths of the 6526 model (quiet cycles, cia_clock_quiet,
// and the usual timer cases in cia_clock_full): runs random accesses and
// inputs through the model and through a reference build without them
// (ref_cia.c), and compares the whole state, every register and every
// output after each cycle. The accesses favour what
// makes timers, interrupts and the serial port busy: small latches, starts
// and stops in every mode, one-shot, force loads, interrupt masks, CNT and
// ~FLAG edges, TOD ticks and alarms.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cia6526.h"

void ref_cia_init(cia_t *cia, cia_model_t model);
uint8_t ref_cia_peek(const cia_t *cia, unsigned reg);
void ref_cia_read_effects(cia_t *cia, unsigned reg);
void ref_cia_write(cia_t *cia, unsigned reg, uint8_t value);
unsigned ref_cia_tod_tick(cia_t *cia);
void ref_cia_clock_full(cia_t *cia);
uint8_t ref_cia_pb_out(const cia_t *cia);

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

// Copies of the state without the quiet-cycle fields, which only the model
// under test uses.
static void strip(const cia_t *c, cia_t *out) {
    memcpy(out, c, sizeof(*out));
    out->quiet = 0;
    out->quiet_dec_a = 0;
    out->quiet_dec_b = 0;
    out->quiet_pipes = 0;
    out->quiet_loop = 0;
}

static int compare(const cia_t *a, const cia_t *b, unsigned seed, unsigned cycle) {
    cia_t sa, sb;
    strip(a, &sa);
    strip(b, &sb);
    if (memcmp(&sa, &sb, sizeof(sa)) != 0) {
        printf("seed %u cycle %u: state differs\n", seed, cycle);
        printf("  ta %04x/%04x l %04x cr %02x/%02x pipe %02x/%02x uf %d/%d tg %d/%d\n", sa.ta.counter, sb.ta.counter,
               sa.ta.latch, sa.ta.cr, sb.ta.cr, sa.ta.pipe, sb.ta.pipe, sa.ta.underflow, sb.ta.underflow,
               sa.ta.toggle, sb.ta.toggle);
        printf("  tb %04x/%04x l %04x cr %02x/%02x pipe %02x/%02x uf %d/%d tg %d/%d\n", sa.tb.counter, sb.tb.counter,
               sa.tb.latch, sa.tb.cr, sb.tb.cr, sa.tb.pipe, sb.tb.pipe, sa.tb.underflow, sb.tb.underflow,
               sa.tb.toggle, sb.tb.toggle);
        printf("  icr %02x/%02x imr %02x irq_pipe %d/%d out %d/%d prev %d/%d tauprev %d/%d sr %d/%d sdrf %d/%d\n",
               sa.icr, sb.icr, sa.imr, sa.irq_pipe, sb.irq_pipe, sa.irq_out, sb.irq_out, sa.irq_prev, sb.irq_prev,
               sa.ta_underflow_prev, sb.ta_underflow_prev, sa.sr_count, sb.sr_count, sa.sdr_full, sb.sdr_full);
        printf("  fast: quiet %u pipes %u dec %u/%u loop %u\n", a->quiet, a->quiet_pipes, a->quiet_dec_a,
               a->quiet_dec_b, a->quiet_loop);
        return 1;
    }
    for (unsigned r = 0; r < 16; r++) {
        if (cia_peek(a, r) != ref_cia_peek(b, r)) {
            printf("seed %u cycle %u: register %u differs\n", seed, cycle, r);
            return 1;
        }
    }
    if (cia_irq(a) != b->irq_pin || cia_pb_out(a) != ref_cia_pb_out(b) || a->pc != b->pc) {
        printf("seed %u cycle %u: outputs differ\n", seed, cycle);
        return 1;
    }
    return 0;
}

// What the register holds: written back, as by a 6510 read-modify-write's
// dummy write, it may be a no-op (cia_write_noop).
static uint8_t value_held(const cia_t *c, unsigned reg) {
    switch (reg) {
    case CIA_PRA:
        return c->pra;
    case CIA_DDRA:
        return c->ddra;
    case CIA_DDRB:
        return c->ddrb;
    case CIA_TALO:
        return (uint8_t)c->ta.latch;
    case CIA_TBLO:
        return (uint8_t)c->tb.latch;
    case CIA_CRA:
        return c->ta.cr;
    case CIA_CRB:
        return c->tb.cr;
    default:
        return value_for(reg);
    }
}

int main(int argc, char **argv) {
    const unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 400;
    const unsigned n = argc > 2 ? (unsigned)strtoul(argv[2], NULL, 0) : 20000;
    unsigned long quiet = 0, total = 0, noops = 0;
    int failed = 0;
    for (unsigned seed = 1; seed <= seeds && !failed; seed++) {
        rng = seed * 2654435761u | 1u;
        // Each seed has its own mix: how busy the bus is and how often the
        // inputs move, so that some runs stay quiet for long stretches.
        const uint32_t access_in = 2u + (rnd() % 64u);
        const uint32_t edge_in = 4u + (rnd() % 400u);
        const cia_model_t model = (seed & 1) ? CIA_MODEL_6526 : CIA_MODEL_8521;
        cia_t a, b;
        cia_init(&a, model);
        ref_cia_init(&b, model);
        bool cnt = true, flag = true;
        for (unsigned c = 0; c < n && !failed; c++) {
            if (rnd() % edge_in == 0) {
                cnt = !cnt;
            }
            flag = rnd() % edge_in != 0;
            a.cnt_in = b.cnt_in = cnt;
            a.flag_in = b.flag_in = flag;
            a.sp_in = b.sp_in = rnd() & 1u;
            if (rnd() % access_in == 0) {
                const unsigned reg = rnd() & 0xFu;
                if (rnd() & 1u) {
                    const uint8_t v = (rnd() & 3u) ? value_for(reg) : value_held(&a, reg);
                    // The bus loop leaves out a write that changes nothing.
                    if (cia_write_noop(&a, reg, v)) {
                        noops++;
                    } else {
                        cia_write(&a, reg, v);
                    }
                    ref_cia_write(&b, reg, v);
                } else {
                    if (cia_peek(&a, reg) != ref_cia_peek(&b, reg)) {
                        printf("seed %u cycle %u: read of %u differs\n", seed, c, reg);
                        failed = 1;
                    }
                    cia_read_effects(&a, reg);
                    ref_cia_read_effects(&b, reg);
                }
            }
            if (rnd() % (edge_in * 4u) == 0) {
                // A tick must say what it changed (the bus loop updates
                // the register image from that).
                uint8_t tod[4], icr = b.icr;
                memcpy(tod, b.tod, sizeof(tod));
                cia_tod_tick(&a);
                const unsigned changed = ref_cia_tod_tick(&b);
                if ((!(changed & CIA_TOD_REGS) && memcmp(tod, b.tod, sizeof(tod)) != 0) ||
                    (!(changed & CIA_TOD_ICR) && icr != b.icr)) {
                    printf("seed %u cycle %u: TOD tick changed registers but said not\n", seed, c);
                    failed = 1;
                }
            }
            // The bus loop's stretch takes a ~FLAG edge ahead of the quiet
            // cycle (cia_flag_quiet), with no interrupt in the pipeline.
            if ((rnd() & 1u) && a.quiet && a.cnt_in == a.cnt_prev && a.flag_in != a.flag_prev && !a.irq_pipe) {
                if (cia_flag_quiet(&a) && a.flag_prev != a.flag_in) {
                    printf("seed %u cycle %u: cia_flag_quiet left the edge\n", seed, c);
                    failed = 1;
                }
            }
            if (cia_clock_quiet(&a)) {
                quiet++;
            } else {
                cia_clock_full(&a);
            }
            ref_cia_clock_full(&b);
            total++;
            failed |= compare(&a, &b, seed, c);
        }
    }
    printf("quiet: %lu of %lu cycles took the fast path (%.0f %%)\n", quiet, total,
           total ? 100.0 * (double)quiet / (double)total : 0.0);
    printf("quiet: %lu writes left out as no-ops\n", noops);
    printf(failed ? "quiet: FAIL\n" : "quiet: all cycles match the reference\n");
    return failed;
}
