// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See disk1541.h.

#include "disk1541.h"

// From SRAM on the RP2350, as gcr1541.c.
#if defined(PICO_RP2350) || defined(ARDUINO_ARCH_RP2040) || defined(D1541_TARGET)
#pragma GCC optimize("O2", "no-tree-switch-conversion")
#define FAST(name) __attribute__((noinline, section(".time_critical." #name))) name
#else
#define FAST(name) name
#endif

void disk1541_init(disk1541_t *k) {
    k->now = 0;
    k->covered = false;
    gcr_init(&k->gcr, 0);
}

void FAST(disk1541_set_disk)(disk1541_t *k, const gcr_disk_t *disk) { gcr_set_disk(&k->gcr, disk, k->now); }

void FAST(disk1541_move)(disk1541_t *k, d1541_disk_t *d) {
    gcr_t *const g = &k->gcr;
    // The inputs hold from the first of these cycles on.
    if (d->motor) {
        // The coils have current only while the motor is on. Each half track has
        // its coil: track 1 that of phase 0, track 18 that of phase 2. The coils
        // beside it pull the rotor one step; the opposite one pulls to both sides
        // alike, and it stays. At the stop (half track 2) the rotor slips.
        const unsigned step = (d->phase - (g->half - 2u)) & 3u;
        if (step & 1u) {
            gcr_set_head(g, step == 1 ? g->half + 1u : g->half - 1u, k->now);
        }
    }
    if (d->motor != g->motor) {
        gcr_set_motor(g, d->motor, k->now);
    }
    if (d->density != g->density) {
        gcr_set_density(g, d->density, k->now);
    }
    if (d->writing != g->writing) {
        gcr_set_writing(g, d->writing, k->now);
    }
    const uint32_t end = k->now + d->cycles;
    unsigned ev = 0;
    while ((int32_t)(end - g->next) >= 0) {
        const uint32_t at = g->next;
        const unsigned e = gcr_event(g, d->out);
        ev = at == end ? ev | e : 0;
    }
    k->now = end;
    d->sync = g->sync;
    d->data = g->data;
    d->byte_ready = (ev & GCR_BYTE_READY) != 0;
    d->protect = k->covered || (g->disk && !g->disk->write_sector);
    d->quiet = g->t_end - end - 1u;
}
