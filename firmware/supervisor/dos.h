// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// DOS of the virtual drive (#99, level 1: the KERNAL protocol, like
// SD2IEC): channels 0 to 15 by secondary address, the command channel 15
// with the 1541's status messages, LOAD"$" as a directory listing, LOAD of
// a file by name with the 1541's patterns, and files opened for reading on
// channels 2 to 14. Read-only for now: writing gives "26,WRITE PROTECT ON".
// Plain C, called by the bus layer (iec.c) at byte boundaries.

#ifndef VD_DOS_H
#define VD_DOS_H

#include <stdbool.h>
#include <stdint.h>

#include "d64.h"

#ifdef __cplusplus
extern "C" {
#endif

// The directory listing as a BASIC program: header, up to 144 entries and
// "BLOCKS FREE.", 32 bytes per line.
#define DOS_DIR_MAX (2u + 32u * (1u + 144u + 1u) + 2u)
#define DOS_NAME_MAX 41u  // a file name with drive, pattern and ",P,R"

typedef enum {
    DOS_CH_CLOSED,
    DOS_CH_FILE,
    DOS_CH_DIR,
    DOS_CH_WAIT,  // opened while a CD: was pending: opened once it is done
} dos_ch_kind_t;

typedef struct {
    dos_ch_kind_t kind;
    d64_file_t file;  // DOS_CH_FILE
    uint16_t pos;     // DOS_CH_DIR: next byte of the listing
    char name[DOS_NAME_MAX];  // DOS_CH_WAIT: the name it was opened with
} dos_channel_t;

typedef enum { DOS_LISTEN_NONE, DOS_LISTEN_OPEN, DOS_LISTEN_DATA } dos_listen_t;

typedef struct {
    const vd_image_t *img;  // NULL: no disk ("74,DRIVE NOT READY")
    uint8_t device;         // set by "U0>" on the command channel
    // What the bus layer is listening for, and the bytes so far.
    dos_listen_t listen;
    uint8_t listen_sa;
    uint8_t name[DOS_NAME_MAX];
    uint8_t name_len;
    dos_channel_t ch[16];
    // The status message of channel 15, sent once, then "00, OK,00,00".
    char status[48];
    uint8_t status_len, status_pos;
    // Directory listing of the one channel that has it open.
    uint8_t dir[DOS_DIR_MAX];
    uint16_t dir_len;
    char last_file[17];  // for LOAD"*": the file loaded last
    // CD:name (SD2IEC). The DOS does not mount anything itself: it lets go
    // of the image (img = NULL) and sets mount_pending, and whoever runs it
    // (drive.cpp: core 0, through a handshake) mounts the image and calls
    // dos_mount_done(). Until then the command channel and the channels
    // opened meanwhile answer DOS_PENDING: the bus holds CLK, and the C64
    // waits for it without a timeout.
    bool can_mount;      // an image changer is there; otherwise CD: is a syntax error
    bool mount_pending;
    char mount_name[DOS_NAME_MAX];
} dos_t;

typedef enum {
    DOS_READY,    // *byte is the next byte, *eoi on the last one
    DOS_NONE,     // nothing to send: the talker stays silent (FILE NOT FOUND)
    DOS_PENDING,  // not yet: ask again (for slow image sources)
} dos_out_t;

// Power-on or bus reset: channels closed, status "73,...", no CD: pending
// (can_mount is cleared too: the caller sets it again).
void dos_reset(dos_t *dos, const vd_image_t *img, uint8_t device);
void dos_set_image(dos_t *dos, const vd_image_t *img);
// The answer to mount_pending: `img` is the image to go on with (after a
// failure the old one, or NULL), `status` the status code of the CD:. The channels opened
// meanwhile are opened now. Also valid when nothing is pending any more
// (a bus reset came in between): it then only sets the image.
void dos_mount_done(dos_t *dos, const vd_image_t *img, unsigned status);

// The bus layer, in the order it sees them. Under LISTEN: a secondary
// address with OPEN (0xF0), data (0x60) or CLOSE (0xE0), then the data
// bytes, then UNLISTEN.
void dos_listen(dos_t *dos, uint8_t secondary);
void dos_byte_in(dos_t *dos, uint8_t byte, bool eoi);
void dos_unlisten(dos_t *dos);
// Under TALK: the next byte of channel `sa`, which dos_advance() then
// consumes once the C64 has acknowledged it. A byte cut off by ATN is
// sent again.
dos_out_t dos_peek(dos_t *dos, uint8_t sa, uint8_t *byte, bool *eoi);
void dos_advance(dos_t *dos, uint8_t sa);

// Status codes (the 1541's numbers).
enum {
    DOS_OK = 0,
    DOS_READ_ERROR = 20,
    DOS_WRITE_PROTECT = 26,
    DOS_SYNTAX = 31,
    DOS_SYNTAX_NAME = 34,
    DOS_NOT_FOUND = 62,
    DOS_TYPE_MISMATCH = 64,
    DOS_DIR_ERROR = 71,
    DOS_VERSION = 73,
    DOS_NOT_READY = 74,
};
void dos_set_status(dos_t *dos, unsigned code);

#ifdef __cplusplus
}
#endif

#endif
