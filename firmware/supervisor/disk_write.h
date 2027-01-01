// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Changes to a .d64 image for the virtual drive (#99): saving a file, and the
// commands S (scratch), R (rename), V (validate) and N (format). Only the
// decisions: what to write, and in which order. drive_card.c writes it to the
// card. Plain C, on core 0, with the image in RAM.
//
// Nothing that is on the disk is changed in place before the new data is
// complete. A change goes in rounds, and a round (disk_change_t) in this order:
//
//   1. data[]: sectors that are free on the disk, so nobody misses them yet.
//      Their contents are in the image in RAM already, as core 1 puts the
//      bytes of a SAVE there.
//   2. block[0], block[1], ...: the sectors that matter, one after the other.
//      First the BAM with the new sectors taken, then the directory, and last
//      the BAM with the sectors of the old file free.
//
// So if it stops anywhere, the disk has the old file or the new one, whole, and
// no sector of a file is marked as free. What can be left over are sectors that
// are marked as taken without a file; V frees them. Only when the card has taken
// all of a round does the image in RAM get block[] too (disk_apply()).
//
// Before each change the image is checked: every chain of sectors stays on the
// disk and has an end, no two share a sector, and the BAM marks all of them as
// taken. Otherwise nothing is written (71, DIR ERROR), as a write could then
// damage other files. V repairs a BAM that does not fit.

#ifndef VD_DISK_WRITE_H
#define VD_DISK_WRITE_H

#include <stdbool.h>
#include <stdint.h>

#include "d64.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum { DISK_OPEN, DISK_CLOSE, DISK_SCRATCH, DISK_RENAME, DISK_VALIDATE, DISK_FORMAT } disk_op_t;
typedef enum { DISK_NEW, DISK_REPLACE, DISK_APPEND } disk_mode_t;

#define DISK_JOB_TEXT 42u
#define DISK_JOB_OPEN 15u

// What the DOS (core 1) asks for. It belongs to core 0 until the answer.
typedef struct {
    disk_op_t op;
    uint8_t round;       // 0 at the start
    char name[17];       // OPEN, CLOSE: the file; RENAME: its new name; FORMAT: the disk's
    char text[DISK_JOB_TEXT];  // SCRATCH: patterns with commas between them; RENAME: the old name
    char id[2];          // FORMAT
    bool has_id;
    // OPEN and CLOSE
    disk_mode_t mode;
    uint8_t type;        // D64_PRG, ...; APPEND: D64_DEL for any, and the answer
    uint8_t track, sector;     // the first new sector: OPEN's answer, for CLOSE
    uint16_t blocks;     // CLOSE: how many new sectors there are
    uint8_t target[2];   // the first sector of the file that is replaced or added to, or 0
    uint8_t tail_at[2];  // APPEND: its last sector; OPEN reads it to tail, CLOSE writes it
    uint8_t *tail;
    const uint8_t *reserved;   // OPEN: a set of sectors that other new files have taken
    // The first sectors of the files that are open: they are not scratched.
    uint8_t open[DISK_JOB_OPEN][2], opens;
    uint16_t scratched;  // the answer to SCRATCH
} disk_job_t;

typedef struct {
    uint8_t *data;
    unsigned sectors;
} disk_image_t;

typedef struct {
    uint8_t track, sector;
    uint8_t b[256];
} disk_block_t;

typedef struct {
    uint8_t data[D64_SET_BYTES];
    unsigned blocks;
    disk_block_t block[3];
} disk_change_t;

// The next round of a job. DISK_MORE: write *c, apply it and call again. Else
// the job is over, with this DOS status (dos.h).
#define DISK_MORE (-1)
int disk_plan(const disk_image_t *img, disk_job_t *job, disk_change_t *c);
void disk_apply(const disk_image_t *img, const disk_change_t *c);

// The check from above.
bool disk_check(const disk_image_t *img);
// The sectors of the BAM, the directory and the closed files, whatever the BAM
// says. False: a chain is bad, and the set has only what comes before it.
bool disk_used(const disk_image_t *img, uint8_t *used);

#ifdef __cplusplus
}
#endif

#endif
