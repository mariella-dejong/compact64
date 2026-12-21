// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Checks the bench's fast loader (#184): the drive of
// firmware/bench/exerciser/cia_drive.c and the C64's receive loop of
// cia_cpu.c, against the 6526 model, with the same timing as the exerciser
// (gen_cia.c): the C64's pulls reach the bus 1 us after the end of a
// cycle, and a read of $DD00 sees CLK and DATA as they are 300 ns (T_PS)
// before PHI2 rises.
//
// Without NMIs, RDY stalls and `offset` programs, every byte the drive sends
// must arrive: that shows the protocol is one that works on a real C64 and
// drive, so the reads fall where a fast loader's would. Also prints how many
// reads came near an edge of CLK or DATA, in all programs, at 100 % and
// 110 % PAL and on NTSC.

#include <math.h>
#include <stdio.h>
#include <stdlib.h>

#include "cia6526.h"
#include "cia_cpu.h"
#include "cia_drive.h"

#define HIST 64u

typedef struct {
    double half;   // ns
    float bus_ns;
    const char *name;
} timing_t;

// Lines CLK and DATA over time.
static uint32_t h_t[HIST];
static uint8_t h_low[HIST];
static unsigned h_n;

// The lines at tick t: after the last change not after t (entry 0 is the
// start).
static uint8_t low_at(uint32_t t) {
    unsigned i = h_n - 1u;
    while (i > 0 && i + HIST > h_n && (int32_t)(h_t[i % HIST] - t) > 0) {
        i--;
    }
    return h_low[i % HIST];
}

// Bytes lost and sent in one run.
static void run(const timing_t *tm, unsigned speed, uint32_t seed, unsigned cycles, bool plain, unsigned *lost,
                unsigned *sent, unsigned *reads, unsigned *near) {
    cia_cpu_t *c = malloc(cia_cpu_size());
    const double half = tm->half * 100.0 / speed;
    const double cyc = 2.0 * half;
    const float drive_ns = (float)(1000.0 * 100.0 / speed);
    cia_drive_proto_t pr;
    cia_drive_proto(seed, (float)(cyc / drive_ns), tm->bus_ns / drive_ns, &pr);
    for (uint32_t s = seed; plain && pr.offset;) {
        s += 0x10000u;
        cia_drive_proto(s, (float)(cyc / drive_ns), tm->bus_ns / drive_ns, &pr);
    }
    if (plain) {
        pr.nmi = false;
    }
    const cia_cpu_cfg_t cfg = {.unit = 2, .badlines = !plain, .sprites = !plain, .drive = true, .proto = pr};
    cia_cpu_init(c, &cfg, seed);
    cia_t cia;
    cia_init(&cia, CIA_MODEL_6526);
    cia_drive_t d;
    const uint32_t t0 = 2000u + seed % 997u;
    cia_drive_init(&d, &pr, seed, t0, drive_ns, cia_bus_pulls(cia_pa_out(&cia)));
    h_t[0] = 0;
    h_low[0] = cia_drive_low(&d);
    h_n = 1;
    *reads = *near = 0;
    for (unsigned n = 0; n < cycles; n++) {
        const uint32_t s0 = (uint32_t)llround(n * cyc);
        const uint32_t s1 = (uint32_t)llround(n * cyc + half);
        const uint32_t s2 = (uint32_t)llround((n + 1) * cyc);
        cia_drive_c64(&d, s0 + (uint32_t)tm->bus_ns, cia_bus_pulls(cia_pa_out(&cia)));
        uint32_t t;
        uint8_t low;
        while (cia_drive_next(&d, s2 + 21u, &t, &low)) {
            h_t[h_n % HIST] = t;
            h_low[h_n % HIST] = low;
            h_n++;
        }
        const cia_cpu_bus_t b = cia_cpu_cycle(c);
        if (b.cia && b.rw) {
            const uint32_t t_ps = s1 - 300u;
            const uint8_t l = low_at(t_ps);
            const uint8_t out = cia_pa_out(&cia);
            cia.pa_pins = (uint8_t)((out & 0x3Fu) | ((l & CIA_BUS_CLK) ? 0 : 0x40u) | ((l & CIA_BUS_DATA) ? 0 : 0x80u));
            if (b.reg == CIA_PRA) {
                (*reads)++;
                for (unsigned i = h_n > HIST ? h_n - HIST : 1; i < h_n; i++) {
                    const int32_t dt = (int32_t)(h_t[i % HIST] - t_ps);
                    if (dt > -150 && dt < (int32_t)(s2 - t_ps)) {
                        (*near)++;
                        break;
                    }
                }
            }
            cia_cpu_read_data(c, cia_read(&cia, b.reg));
        } else if (b.cia) {
            cia_write(&cia, b.reg, b.data);
        }
        cia_clock(&cia);
        cia_cpu_set_irq(c, cia_irq(&cia));
    }
    // The C64 stores byte i at $C000 + i % 256: compare the last 255 with
    // what the drive sent, all but the last (perhaps still on its way).
    const uint8_t *mem = cia_cpu_mem(c);
    const unsigned m = d.sent > 1 ? d.sent - 1 : 0;
    *sent = m;
    *lost = 0;
    for (unsigned i = m > 255 ? m - 255 : 0; i < m; i++) {
        if (mem[0xC000u + i % 256u] != d.log[i % CIA_DRIVE_LOG]) {
            (*lost)++;
        }
    }
    if (d.overflow) {
        fprintf(stderr, "seed %u: drive queue overflow\n", seed);
        *lost += 1000;
    }
    free(c);
}

int main(int argc, char **argv) {
    const unsigned seeds = argc > 1 ? (unsigned)strtoul(argv[1], NULL, 0) : 300;
    const timing_t tms[] = {{507.5, 1000.0f, "PAL"}, {488.9, 1000.0f, "NTSC"}};
    const unsigned speeds[] = {100, 110};
    int fail = 0;
    for (unsigned k = 0; k < 2; k++) {
        for (unsigned v = 0; v < 2; v++) {
            if (k == 1 && v == 1) {
                continue;
            }
            unsigned lost = 0, sent = 0, empty = 0, reads = 0, near = 0, reads_all = 0, near_all = 0;
            for (unsigned seed = 1; seed <= seeds; seed++) {
                unsigned l, s, r, nr;
                run(&tms[k], speeds[v], seed, 20000, true, &l, &s, &r, &nr);
                lost += l;
                sent += s;
                empty += s < 20;
                reads += r;
                near += nr;
                run(&tms[k], speeds[v], seed, 3000, false, &l, &s, &r, &nr);
                reads_all += r;
                near_all += nr;
            }
            printf("drive %s %u %%: %u bytes, %u lost, %u runs with under 20; reads of $DD00 near an edge: "
                   "%u of %u (plain), %u of %u (all programs)\n",
                   tms[k].name, speeds[v], sent, lost, empty, near, reads, near_all, reads_all);
            fail |= lost != 0 || empty != 0;
        }
    }
    printf(fail ? "drive: FAIL\n" : "drive: ok\n");
    return fail;
}
