// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The sectors that the emulated 1541 (#408, core 1) has written into the image
// in RAM and that the SD card does not have yet (core 0). Plain C.
//
// Core 1 never waits: no lock, no list that can be full. Each sector has a
// stamp, the number of the last write to it. Core 0 saves the sector with the
// lowest stamp above `done`, and then sets `done` to that stamp. So:
//
//   - The card gets the sectors in the order of their *last* writes. A sector that
//     is written again before it was saved moves to the end.
//   - Nothing has to be cleared, and each variable has one writer: stamp[] and
//     seq are core 1's, `done` is core 0's. A write that comes at any moment of
//     a save gets a stamp above `done`, and is saved later.
//   - A torn copy is noticed: core 1 sets the stamp before it touches the
//     bytes, and seq after them. Core 0 takes only stamps up to seq, and looks
//     at the stamp again after it has copied the sector. If it is another one,
//     the copy is dropped, and the sector's turn comes later.
//
// Stamps have 16 bits and wrap. Each write also clears one old stamp, so none
// stays long enough to look new again; and disk_queue_put() refuses a write when
// one has been waiting for DISK_QUEUE_MAX others, which is minutes of writing
// without a pause. disk_queue_far() says so long before.

#ifndef VD_DISK_QUEUE_H
#define VD_DISK_QUEUE_H

#include <stdbool.h>
#include <stdint.h>

#include "d64.h"

#ifdef __cplusplus
extern "C" {
#endif

#define DISK_QUEUE_FAR 0x4000u
#define DISK_QUEUE_MAX 0x7000u

typedef struct {
    uint16_t stamp[D64_MAX_SECTORS];  // core 1; 0: nothing to save
    uint16_t seq;                     // core 1: the last write that is complete
    uint16_t sweep;                   // core 1
    uint16_t done;                    // core 0: all up to this one are saved
} disk_queue_t;

// Core 0, while core 1 does not use the disk.
void disk_queue_reset(disk_queue_t *q);

// ---- Core 1, runs from RAM ----

// Nothing waits. (Core 0 asks with disk_queue_any().)
bool disk_queue_empty(const disk_queue_t *q);
// Copies the 256 bytes to `sector` (4-byte aligned, in the image) and notes
// them. `index` as of d64_index(). False: refused, nothing was changed.
bool disk_queue_put(disk_queue_t *q, unsigned index, uint8_t *sector, const uint8_t *buf);
bool disk_queue_far(const disk_queue_t *q);

// ---- Core 0 ----
bool disk_queue_any(const disk_queue_t *q);
unsigned disk_queue_count(const disk_queue_t *q);
bool disk_queue_has(const disk_queue_t *q, unsigned index);
// The next one to save. False: none, or core 1 is just writing it again.
bool disk_queue_next(const disk_queue_t *q, unsigned *index, uint16_t *stamp);
// A copy of it. False: it was written again meanwhile.
bool disk_queue_copy(const disk_queue_t *q, unsigned index, uint16_t stamp, const uint8_t *sector, uint8_t *buf);
// A copy of a sector as it is now, whether it is saved or not. False: it is being
// written.
bool disk_queue_copy_now(const disk_queue_t *q, unsigned index, const uint8_t *sector, uint8_t *buf);
// The copy of `stamp` is on the card.
void disk_queue_done(disk_queue_t *q, uint16_t stamp);

#ifdef __cplusplus
}
#endif

#endif
