// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Joins the electronics of the emulated 1541 (drive1541.h) and the disk under
// its head (gcr1541.h): the hook d1541_hooks_t.disk.

#ifndef DISK1541_H
#define DISK1541_H

#include <stdbool.h>
#include <stdint.h>

#include "drive1541.h"
#include "gcr1541.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    gcr_t gcr;
    uint32_t now;     // the disk is up to date to this cycle
    uint8_t phase;    // of the stepper, as last seen
    bool covered;     // the light barrier: no disk, or one that is being changed
} disk1541_t;

void disk1541_init(disk1541_t *k);
// Another disk, or none. The caller sets `covered` and clears it again, as the DOS
// finds a disk change by the write protect sensor.
void disk1541_set_disk(disk1541_t *k, const gcr_disk_t *disk);
// d1541_hooks_t.disk, with a disk1541_t.
void disk1541_move(disk1541_t *k, d1541_disk_t *d);
// The track under the head, in half tracks.
static inline unsigned disk1541_half(const disk1541_t *k) { return k->gcr.half; }

#ifdef __cplusplus
}
#endif

#endif
