// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The C64 image formats of the SD card (#96): .prg, .d64, .t64 and .tap.
// Parsing, listing and reading only; loading into RAM is #97, the virtual
// drive #99 and the virtual Datasette #101.
//
// Every parser reads through a c64img_reader_t, so the same code works on a
// file on the card (c64media.h) and on a buffer in memory (the host tests).
// The parsers never trust the image: every offset, track, sector, link and
// length is checked against the image's size, and chains are checked for
// loops, so a damaged or hostile file gives an error, not a crash.
//
// Formats, as documented by VICE ("VICE emulator file formats", vice-emu
// manual) and the 1541's own DOS:
//
//   .prg  two bytes load address (little endian), then the data.
//   .d64  256-byte sectors of a 1541 disk, track 1 first: 35 tracks (683
//         sectors), 40 or 42 tracks, each optionally followed by one error
//         byte per sector. The BAM is at 18/0, the directory chain starts at
//         the track and sector that the BAM names (normally 18/1).
//   .t64  a 64-byte header ("C64" ...) with a directory of 32-byte entries:
//         start and end address, offset of the data in the file, name.
//   .tap  "C64-TAPE-RAW", version, platform, video standard, data size, then
//         one byte per pulse (cycles / 8); a zero starts a long pulse
//         (version 0: no length; versions 1 and 2: 24-bit cycle count).

#ifndef C64IMG_H
#define C64IMG_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C64IMG_OK = 0,
    C64IMG_ERR_IO,          // the reader failed or returned less than asked
    C64IMG_ERR_SIZE,        // the file size does not fit the format
    C64IMG_ERR_MAGIC,       // the signature of the format is missing
    C64IMG_ERR_RANGE,       // an offset, track or sector outside the image
    C64IMG_ERR_LOOP,        // a track/sector chain visits a sector twice
    C64IMG_ERR_TOO_LONG,    // the data does not fit the buffer, or not in 64 KB
    C64IMG_ERR_NOT_FOUND,   // no such entry
    C64IMG_ERR_ARGS,
} c64img_status_t;

const char *c64img_status_name(c64img_status_t status);

// Reads len bytes at offset into buf; returns the number of bytes read, or
// a negative number on an error.
typedef int32_t (*c64img_read_fn)(void *ctx, uint32_t offset, void *buf, uint32_t len);

typedef struct {
    c64img_read_fn read;
    void *ctx;
    uint32_t size;  // file size in bytes
} c64img_reader_t;

// A reader over a buffer in memory.
void c64img_reader_mem(c64img_reader_t *reader, const void *data, uint32_t size);

// CBM file types (the low bits of a directory entry's type byte).
typedef enum {
    C64IMG_DEL = 0,
    C64IMG_SEQ = 1,
    C64IMG_PRG = 2,
    C64IMG_USR = 3,
    C64IMG_REL = 4,
} c64img_cbm_type_t;

// "DEL", "SEQ", "PRG", "USR", "REL", or "???".
const char *c64img_cbm_type_name(unsigned type);

// A file of an image, for listings (#97, #99).
typedef struct {
    uint8_t name[16];      // PETSCII, padded with 0xA0 (.d64) or spaces (.t64), as stored
    uint8_t name_len;      // without the padding
    uint8_t type;          // c64img_cbm_type_t
    bool closed;           // .d64: the file was closed properly (false: a "splat" file)
    bool locked;           // .d64: write protected
    uint16_t blocks;       // .d64: size in blocks as the directory says; .t64: (size + 253) / 254
    uint32_t size;         // bytes of data, load address included, as the chain or the offsets give
    uint16_t load;         // load address: the first two data bytes (0 if there are fewer)
    bool has_load;
    bool size_fixed;       // .t64: the end address was wrong and the size comes from the offsets
    bool bad_sectors;      // .d64: the chain crosses a sector that the error table marks
    c64img_status_t chain; // .d64: C64IMG_OK, or why the chain is broken (size counts up to there)
    // Where the data is, for c64img_*_read().
    uint8_t track, sector; // .d64: first sector
    uint32_t offset;       // .t64: offset of the data in the file
    uint16_t index;        // position in the directory, from 0
} c64img_file_t;

// Copies a PETSCII name to ASCII for display: letters, digits and the
// common punctuation as themselves, shifted letters as letters, the rest as
// '?'. out must have room for 17 bytes.
void c64img_name_ascii(const c64img_file_t *file, char *out);

// ---- .prg ------------------------------------------------------------------

typedef struct {
    uint16_t load;  // load address
    uint32_t end;   // first address after the data: load + size - 2, at most 0x10000
    uint32_t size;  // file size
} c64img_prg_t;

// A .prg needs at least one data byte after the load address, and must fit
// below 0x10000 from its load address.
c64img_status_t c64img_prg_parse(const c64img_reader_t *reader, c64img_prg_t *prg);

// ---- .d64 ------------------------------------------------------------------

#define C64IMG_D64_MAX_SECTORS 802  // 42 tracks

typedef struct {
    uint8_t tracks;          // 35, 40 or 42
    bool error_table;        // one error byte per sector after the sectors
    uint16_t sectors;        // 683, 768 or 802
    uint8_t dir_track, dir_sector;  // first directory sector, from the BAM
    uint8_t name[16];        // disk name, PETSCII, 0xA0 padded
    uint8_t name_len;
    uint8_t id[5];           // disk ID and DOS type as shown in a listing: "ID 2A"
    uint16_t blocks_free;    // from the BAM, tracks 1 to 35 except 18
    const c64img_reader_t *reader;
} c64img_d64_t;

// Number of sectors of a track (1 to 42), 0 for no such track.
unsigned c64img_d64_sectors(unsigned track);

// Byte offset of track/sector in the image, or -1 if it is not on this disk.
int32_t c64img_d64_offset(const c64img_d64_t *disk, unsigned track, unsigned sector);

// Checks the size and reads the BAM. The reader must stay valid while disk is used.
c64img_status_t c64img_d64_open(const c64img_reader_t *reader, c64img_d64_t *disk);

// Calls fn for each file of the directory, in order, with the size and load
// address worked out from the file's chain (a broken chain is reported in
// the file's chain field, and the listing goes on). Stops at an error in the
// directory chain itself, or when fn returns false. Empty and scratched
// entries (type byte 0) are skipped; DEL entries without blocks ("directory
// art") are listed with size 0. *count (if not NULL) gets the number of
// files reported.
typedef bool (*c64img_file_fn)(void *ctx, const c64img_file_t *file);
c64img_status_t c64img_d64_list(const c64img_d64_t *disk, c64img_file_fn fn, void *ctx,
                                unsigned *count);

// Finds a file by its PETSCII name (exact, without padding; "*" matches
// the first PRG file).
c64img_status_t c64img_d64_find(const c64img_d64_t *disk, const uint8_t *name, size_t len,
                                c64img_file_t *file);

// Reads a file's data (load address included) by following its chain.
c64img_status_t c64img_d64_read(const c64img_d64_t *disk, const c64img_file_t *file, uint8_t *buf,
                                uint32_t cap, uint32_t *len);

// The error byte of a sector: 1 (or 0) means no error. Returns 1 without an error table.
uint8_t c64img_d64_error(const c64img_d64_t *disk, unsigned track, unsigned sector);

// ---- .t64 ------------------------------------------------------------------

// More directory entries than this is not a tape image (real ones have a few dozen).
#define C64IMG_T64_MAX_ENTRIES 1024

typedef struct {
    uint16_t version;
    uint16_t max_entries;
    uint16_t used_entries;   // as the header says (often wrong; c64img_t64_list counts)
    uint8_t name[24];        // tape name, PETSCII, space padded
    uint8_t name_len;
    const c64img_reader_t *reader;
} c64img_t64_t;

c64img_status_t c64img_t64_open(const c64img_reader_t *reader, c64img_t64_t *tape);

// Calls fn for each used entry. The size is end - start, unless that does
// not fit the file or overlaps the next entry's data; then it runs to the
// next entry's data or the end of the file, and size_fixed is set. size
// includes the 2 bytes of the load address that c64img_t64_read() puts in
// front, like a .prg.
c64img_status_t c64img_t64_list(const c64img_t64_t *tape, c64img_file_fn fn, void *ctx,
                                unsigned *count);

// Reads an entry as a .prg: load address, then the data.
c64img_status_t c64img_t64_read(const c64img_t64_t *tape, const c64img_file_t *file, uint8_t *buf,
                                uint32_t cap, uint32_t *len);

// ---- .tap ------------------------------------------------------------------

typedef struct {
    uint8_t version;     // 0, 1 or 2 (2: half waves, C16)
    uint8_t platform;    // 0 C64, 1 VIC-20, 2 C16/Plus4, 3 PET, 4 C5x0, 5 C6x0/C7x0
    uint8_t video;       // 0 PAL, 1 NTSC, 2 old NTSC, 3 PAL-N
    uint32_t data_size;  // bytes of pulse data that are in the file
    bool size_mismatch;  // the header's size differs from the file; data_size is what is there
    const c64img_reader_t *reader;
} c64img_tap_t;

c64img_status_t c64img_tap_open(const c64img_reader_t *reader, c64img_tap_t *tap);

// Streams the pulses: no parsing of the recorded data (#101).
typedef struct {
    const c64img_tap_t *tap;
    uint32_t pos;          // offset in the data
    uint8_t buf[64];
    uint32_t buf_pos, buf_len;
    c64img_status_t status;
} c64img_tap_stream_t;

void c64img_tap_stream(const c64img_tap_t *tap, c64img_tap_stream_t *s);

// The length of the next pulse in cycles of the recording's clock, or 0
// at the end of the data or on an error (then s->status says which). A
// version 0 zero byte counts as 256 * 8 cycles, its unknown length.
uint32_t c64img_tap_next(c64img_tap_stream_t *s);

// The offset in the data of the next byte the stream reads, and a jump to
// such an offset (rewind and wind, #101). Seeking clears an error.
uint32_t c64img_tap_tell(const c64img_tap_stream_t *s);
void c64img_tap_seek(c64img_tap_stream_t *s, uint32_t offset);

#ifdef __cplusplus
}
#endif

#endif
