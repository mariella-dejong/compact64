// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Disk images for the virtual drive (#99): the image interface that the SD
// card code (drive_card.h) provides, and the .d64 format on top of it: 35
// tracks with 683 sectors of 256 bytes, or 40 or 42 tracks (768 or 802). Plain C, also built by the host tests.
//
// Format: the BAM in track 18 sector 0 (disk name at 0x90, ID and DOS type
// at 0xA2, free sectors per track at 4 + 4 * (track - 1)), the directory
// from track 18 sector 1 on (8 entries of 32 bytes per sector), and files as
// chains of sectors: byte 0 the next track (0 in the last sector), byte 1
// the next sector or, in the last sector, the index of the last byte used.

#ifndef VD_D64_H
#define VD_D64_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define D64_TRACKS 35u  // of a 1541 disk; the BAM covers these
#define D64_SECTORS 683u
#define D64_MAX_TRACKS 42u  // of the longer images
#define D64_MAX_SECTORS 802u
#define D64_SIZE (D64_SECTORS * 256u)
#define D64_DIR_TRACK 18u

// The image behind the drive. read_sector returns 0, or a negative number
// for an error, also for a sector that this image does not have. The caller keeps the struct alive while it is mounted.
// Changing the image ("CD:name") is not the image's business: the DOS asks
// for it (dos_t.mount_pending) and core 0 does it (drive.h).
typedef struct vd_image {
    void *ctx;
    int (*read_sector)(void *ctx, unsigned track, unsigned sector, uint8_t *buf256);
    // Writes into the copy in RAM; the card gets it later, see disk_write.h.
    // NULL: read-only, like a write-protected disk.
    int (*write_sector)(void *ctx, unsigned track, unsigned sector, const uint8_t *buf256);
} vd_image_t;

// File types in a directory entry (bits 0 to 2 of byte 2).
enum { D64_DEL = 0, D64_SEQ = 1, D64_PRG = 2, D64_USR = 3, D64_REL = 4 };

typedef struct {
    char name[17];      // without the 0xA0 padding, NUL-terminated
    uint8_t type;       // D64_PRG, ...
    bool closed;        // bit 7: properly closed (else a "splat" file, *PRG)
    bool locked;        // bit 6
    uint8_t track, sector;  // first sector
    uint16_t blocks;
} d64_entry_t;

typedef struct {
    const vd_image_t *img;
    uint8_t track, sector;  // directory sector in buf
    uint8_t index;          // next entry in it, 0 to 8
    uint8_t buf[256];
    unsigned sectors;       // read so far, against a looped chain
} d64_dir_t;

typedef struct {
    const vd_image_t *img;
    uint8_t buf[256];
    uint16_t pos;           // next byte in buf
    unsigned sectors;       // read so far, against a looped chain
    bool open;
} d64_file_t;

// Sectors in a track, 0 for a track that does not exist.
unsigned d64_sectors(unsigned track);
// Byte offset of a sector in a .d64 file, or -1.
long d64_offset(unsigned track, unsigned sector);
// The number of a sector, 0 for 1/0, or -1; and a set of sectors by it.
int d64_index(unsigned track, unsigned sector);
#define D64_SET_BYTES ((D64_MAX_SECTORS + 7u) / 8u)
bool d64_in_set(const uint8_t *set, int index);
void d64_add_to_set(uint8_t *set, int index);

// Disk name (16 characters, padding as spaces), ID and DOS type ("ID 2A",
// 5 characters) and the number of free blocks. Returns 0 or negative.
int d64_header(const vd_image_t *img, char name[17], char id[6], unsigned *free_blocks);

int d64_dir_open(const vd_image_t *img, d64_dir_t *dir);
// The next entry that is not deleted: 1, 0 at the end, negative on error.
int d64_dir_next(d64_dir_t *dir, d64_entry_t *e);

// The 1541's pattern rules: '*' matches the rest, '?' any one character.
bool d64_match(const char *pattern, const char *name);
// The first entry whose name matches `pattern` (and type, unless
// D64_DEL is given for any type): 1 found, 0 not found, negative on error.
int d64_find(const vd_image_t *img, const char *pattern, uint8_t type, d64_entry_t *e);

int d64_file_open(const vd_image_t *img, uint8_t track, uint8_t sector, d64_file_t *f);
// The next byte of the file: 1 with *last true on the last byte, 0 after
// it, negative on error.
int d64_file_read(d64_file_t *f, uint8_t *byte, bool *last);
// The same without advancing.
int d64_file_peek(d64_file_t *f, uint8_t *byte, bool *last);

// Whether the BAM (sector 18/0) marks a sector of tracks 1 to 35 as free.
// False for any other sector, as there is nothing about it in the BAM.
bool d64_bam_free(const uint8_t *bam, unsigned track, unsigned sector);
// The sector where a 1541 goes on writing after *track, *sector, or begins
// (*track 0): next to the directory, then outwards, 10 sectors apart, the
// directory itself (*track 18) 3 apart. `taken` is a set of sectors that are not free
// although the BAM says so, or NULL. False: the disk, or track 18, is full.
bool d64_next_free(const uint8_t *bam, const uint8_t *taken, uint8_t *track, uint8_t *sector);

#ifdef __cplusplus
}
#endif

#endif
