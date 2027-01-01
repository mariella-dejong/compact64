// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The disk in the emulated 1541 (#408): turns under the head and gives GCR
// bytes made from the sectors of a .d64, with sync marks, headers, gaps and the
// four speed zones, and takes what the drive writes. Plain C, no allocation.
//
// Each byte is made when the head gets to it. Encoding a whole track at once
// would take some 250 us, and the drive must not stop for that.
//
// What the drive writes stays in an overlay of the track (raw, marks) until the
// head leaves it, so that it reads back as written: the DOS's format routine
// writes patterns and measures them. Each data block found in it also goes to the
// image, through write_sector.
//
// Time is in cycles of the drive (1 us). gcr_t.next is the time of the next
// change; the caller compares it once per cycle and calls gcr_event().
//
// Simplified: the motor has its speed at once. What is written lies on byte
// borders. A half track, and a track that the image does not have, give noise
// without sync marks, as does a drive without a disk: the electronics count
// bytes all the same while the motor is on. So does a density two or more steps from that of the
// track: one step off, a real drive still reads, as each flux change corrects
// its clock.

#ifndef GCR1541_H
#define GCR1541_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define GCR_MAX_TRACK 7692u   // bytes, at density 3
#define GCR_MAX_HALF 84u      // half tracks: 2 is track 1, 84 is track 42
#define GCR_NEVER_CYCLES 0x40000000u

// What gcr_event() returns.
#define GCR_BYTE_READY 1u     // gcr_t.data has a new byte, or a written one was taken

typedef struct {
    void *ctx;
    // The 256 bytes of a sector, or NULL if the image does not have it. Called at
    // the start of each sector; the pointer is used until the next one.
    const uint8_t *(*sector)(void *ctx, unsigned track, unsigned sector);
    // A data block with the right checksum has been written. In the middle of a
    // drive cycle, so it must be quick. NULL: write protected.
    void (*write_sector)(void *ctx, unsigned track, unsigned sector, const uint8_t *buf256);
    // The error code of a sector from a .d64 with error information (1: none), or
    // NULL. 2, 3, 4, 5, 9 and 11 are made visible on the track.
    uint8_t (*error)(void *ctx, unsigned track, unsigned sector);
    uint8_t id[2];            // the disk's ID, bytes $A2 and $A3 of 18/0
} gcr_disk_t;

typedef struct {
    // For the caller
    uint32_t next;            // time of the next gcr_event()
    uint8_t data;             // the byte under the head, at the last BYTE_READY
    bool sync;                // a sync mark is under the head

    // The drive's side, through the functions below
    bool motor, writing;
    uint8_t density;          // 0 to 3
    uint8_t half;             // the head, in half tracks

    const gcr_disk_t *disk;
    uint8_t id[2];            // in the headers; a format changes it
    // The track
    uint8_t track;            // 0: nothing to read here
    uint8_t sectors, zone;
    uint16_t len;             // bytes in the track
    uint16_t sec_len;         // of a sector, the last one of a track is longer
    uint16_t pos;             // the byte under the head
    uint8_t sec;
    uint16_t off;             // the same byte within its sector
    const uint8_t *buf;       // data of that sector, or NULL
    uint8_t err, sum;
    uint8_t sum_words;        // how much of buf is in sum, in steps of 4 bytes
    uint8_t head[10];         // its header in GCR
    uint8_t grp[5];           // five bytes of its data block in GCR: group grp_n
    uint8_t grp_n;
    // The byte under the head
    uint8_t cur;
    uint8_t ones;             // 1 bits in a row before it, up to 16
    uint32_t t_byte, t_end;   // when it began, and when it ends
    bool edge;                // the next event is an edge of `sync`, not the end of the byte
    uint32_t noise;
    // Written, or read while `own_heads`
    uint16_t w_ffs;           // $FF bytes in a row
    int16_t w_n;              // bytes of the block after the sync mark, -1: none
    uint8_t w_grp[5];
    uint8_t w_kind;           // its first byte: $08, $07, or 0
    uint8_t w_sum;
    uint8_t w_dsec;           // the sector of the block, 0xFF: not known
    // Once the drive has written headers on the track, the sectors are no longer
    // where the image has them. Then a block belongs to the last header before it.
    bool own_heads;
    uint8_t h_sec;            // its sector, 0xFF: none
    uint16_t h_age;           // bytes since then
    uint8_t w_buf[260];
    bool touched;             // marks[] has bits set
    uint32_t marks[(GCR_MAX_TRACK + 31u) / 32u];
    uint8_t raw[GCR_MAX_TRACK];
    struct {
        uint32_t written, bad_blocks;
    } stats;
} gcr_t;

void gcr_init(gcr_t *g, uint32_t now);
// Another disk, or none (NULL). The caller works the write protect sensor.
void gcr_set_disk(gcr_t *g, const gcr_disk_t *disk, uint32_t now);
void gcr_set_motor(gcr_t *g, bool on, uint32_t now);
void gcr_set_head(gcr_t *g, unsigned half, uint32_t now);
void gcr_set_density(gcr_t *g, unsigned density, uint32_t now);
void gcr_set_writing(gcr_t *g, bool on, uint32_t now);
// Call at g->next, with the byte on the head's port. Sets data, sync and next.
unsigned gcr_event(gcr_t *g, uint8_t out);

// Cycles for a byte at a density: 32, 30, 28, 26.
static inline unsigned gcr_byte_cycles(unsigned density) { return 32u - 2u * density; }
void gcr_encode(const uint8_t in[4], uint8_t out[5]);
// False if one of the eight codes is not valid.
bool gcr_decode(const uint8_t in[5], uint8_t out[4]);

#ifdef __cplusplus
}
#endif

#endif
