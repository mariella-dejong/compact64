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
    k->phase = k->gcr.half & 3u;
}

void FAST(disk1541_set_disk)(disk1541_t *k, const gcr_disk_t *disk) { gcr_set_disk(&k->gcr, disk, k->now); }

void FAST(disk1541_move)(disk1541_t *k, d1541_disk_t *d) {
    gcr_t *const g = &k->gcr;
    // The inputs hold from the first of these cycles on.
    if (d->phase != k->phase) {
        // One step to the next phase, either way. Two at once pull the rotor to
        // both sides alike: it stays.
        const unsigned step = (d->phase - k->phase) & 3u;
        k->phase = d->phase;
        if (step != 2) {
            // At the stop (half track 2) the head stays and the rotor slips.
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
    const uint32_t byte_end = g->edge ? g->t_byte + gcr_byte_cycles(g->track ? g->zone : g->density) : g->next;
    d->quiet = byte_end - end - 1u;
}
