// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// What speed.py runs beside the 1541 model in its simulated Cortex-M33: the
// hooks, as small as they can be, and the drive itself. speed.py writes the
// programs into rom[] and counts the hooks apart.

#include "drive1541.h"

d1541_t drive;
uint8_t rom[0x4000];
uint32_t atn_shift = 31;  // ATN changes every 2^n cycles

static uint32_t left = 26;

#ifdef RECORD
static uint8_t ring[D1541_RING];
#endif

static uint8_t lines(uint32_t cycle) { return (uint8_t)((cycle >> atn_shift & 1u) | (cycle >> 3 & 6u)); }

static uint8_t hook_sync(void *ctx, uint32_t cycle) {
    (void)ctx;
#ifdef RECORD
    // As if the drive were 16 cycles behind. (The clocks of this loop are the hook's.)
    for (uint32_t c = cycle - D1541_RING_BACK; c != cycle + 17u; c++) {
        ring[c % D1541_RING] = lines(c);
    }
    drive.seen = cycle + 16u;
#endif
    return lines(cycle);
}

static void hook_pull(void *ctx, uint32_t cycle, uint8_t out) {
    (void)ctx;
    (void)cycle;
    (void)out;
}

static void hook_disk(void *ctx, d1541_disk_t *io) {
    (void)ctx;
    io->byte_ready = 0;
    if (!io->motor) {
        io->quiet = 1000;
        return;
    }
    left -= io->cycles;
    if (left == 0) {
        io->byte_ready = 1;
        io->data = (uint8_t)(io->data * 5u + 1u);
        left = 32u - 2u * io->density;
    }
    io->quiet = left - 1u;
}

void setup(void) {
    static const d1541_hooks_t hooks = {hook_sync, hook_pull, hook_disk, 0};
    left = 26;
    d1541_init(&drive, rom, 8, &hooks);
#ifdef RECORD
    d1541_record(&drive, ring, 0, 0);
#endif
    d1541_reset(&drive, 1000);
}

// A hash of the drive's state, which must be the same on both sides.
uint32_t digest(void) {
    uint32_t hash = drive.pc ^ (uint32_t)drive.a << 16 ^ (uint32_t)drive.x << 24 ^ drive.now;
    hash = hash * 31u + (drive.y | (uint32_t)d1541_status(&drive) << 8 | (uint32_t)drive.s << 16);
    for (uint32_t i = 0; i < sizeof(drive.ram); i++) {
        hash = hash * 31u + drive.ram[i];
    }
    return hash;
}

#ifndef __arm__
// On the host: the cycle of every opcode (D1541_FETCH in drive1541.c).
uint32_t fetches[1000000];
uint32_t fetched;

void note_fetch(uint32_t cycle) {
    if (fetched < sizeof(fetches) / sizeof(fetches[0])) {
        fetches[fetched++] = cycle;
    }
}
#endif

#ifdef __arm__  // no C library there
void *memset(void *to, int value, __SIZE_TYPE__ n) {
    for (uint8_t *p = to; n > 0; n--) {
        *p++ = (uint8_t)value;
    }
    return to;
}

void *memcpy(void *restrict to, const void *restrict from, __SIZE_TYPE__ n) {
    const uint8_t *q = from;
    for (uint8_t *p = to; n > 0; n--) {
        *p++ = *q++;
    }
    return to;
}
#endif
