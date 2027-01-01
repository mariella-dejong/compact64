// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual drive (#99) in the supervisor: the serial bus device (iec.c)
// and its DOS (dos.c, d64.c) on core 1, in a loop of its own. Built only
// with SV_DRIVE=1 (`firmware/build.sh supervisor-drive`); off by default
// until the drive has run with a real C64 or on the Compact 64 board.

#ifndef SV_DRIVE_H
#define SV_DRIVE_H

#ifndef SV_DRIVE
#define SV_DRIVE 0
#endif

#if SV_DRIVE

#include <stdbool.h>
#include <stdint.h>

#include "d64.h"
#include "drive_mode.h"
#include "iec.h"

// Rules for the image source (#96), which runs on core 0:
//   - Core 1 never touches the SD card. Everything that needs the card
//     (mounting an image, reading a directory, later writing back) runs on
//     core 0, under the SD card lock (c64sd_lock() of Compact64Sd, #96).
//   - read_sector must return within about 100 us, as core 1 calls it in
//     the middle of the bus handshake (README.md, Virtual drive): an image
//     copied into RAM at mount time meets that, a read from the card does
//     not.
//   - An image handed to core 1 belongs to it until core 1 has let go of
//     it: after drive_set_image() returned true with another image, or once
//     the mounter has been called for a CD: (core 1 let go of the old
//     image before it asked). Only then may core 0 free or overwrite it.
//   - While core 0 has a DOS_REQ_WRITE, core 1 neither reads nor writes the
//     image (dos_t.busy), and core 0 may change it. At other times core 1 may
//     write into sectors that are free on the disk.

// The disk of the emulated 1541 (#408), for core 1: drive_card.h has them, for the
// image that the mounter put in last. sector: NULL without one. All must run from
// RAM and never wait.
typedef struct {
    void *ctx;
    const uint8_t *(*sector)(void *ctx, unsigned track, unsigned sector);
    void (*write_sector)(void *ctx, unsigned track, unsigned sector, const uint8_t *buf256);
    uint8_t (*error)(void *ctx, unsigned track, unsigned sector);
    bool (*is_protected)(void *ctx);
    bool (*unsaved)(void *ctx);  // some of what was written is not on the card yet
} drive_1541_disk_t;
// Core 0, before drive_init().
void drive_set_1541(const drive_1541_disk_t *disk);

// The emulated 1541 instead of the DOS of dos.c, or the DOS again: drive_mode.h, with
// this as its link and with drive_has_1541() for `possible`. Core 1 changes over
//   - to the 1541 when the DOS has no request under way, no file open for writing, and
//     none for reading or the bus quiet for DRIVE_SWAP_QUIET_US;
//   - to the DOS when the 1541's motor is off, all it wrote is on the card, and the bus
//     has had all lines high for DRIVE_MODE_QUIET_US. After a reset of the C64 only the card counts.
// Either begins as after a reset and without a disk from the card.
drive_mode_link_t *drive_mode_link(void);
bool drive_has_1541(void);
bool drive_runs_1541(void);
// 16 KB for the ROM. Core 0 may write to it while drive_mode_free().
uint8_t *drive_rom_buffer(void);
// Core 0: a disk is on its way into the drive, or asked for (drive_insert(),
// drive_change(), drive_swap() or CD:).
bool drive_changes_disk(void);
// Core 0: the mounter has answered for a disk since core 1 last changed over, so the
// drive has what the mounter says.
bool drive_disk_answered(void);
// The number that the 1541 has for a setting of 4 to 30: its jumpers allow 8 to 11,
// so it is 8 for all others.
uint8_t drive_1541_number(uint8_t device);

// Core 0, in setup() after hw_init(): the bus inputs, the image, the
// device number (from the settings, #111), and core 1's start.
void drive_init(uint8_t device);

// Core 0: hands `img` to core 1 (NULL: no disk, "74,DRIVE NOT READY") and
// waits at most timeout_ms for it to take it over between two bus steps.
// True: core 1 now uses `img` and no longer the previous image. False:
// core 1 did not answer in time (stopped, or parked for a flash write);
// the request stays, and the previous image must be kept.
bool drive_set_image(const vd_image_t *img, uint32_t timeout_ms);

// What needs the SD card (#96), on core 0: the image changer for CD:name on the
// command channel, and the listing of a folder for LOAD"$/name".
// drive_poll() calls it from core 0's main loop, again and again while it
// returns DRIVE_MOUNT_BUSY, so that a long copy from the SD card can be
// split into steps of a few milliseconds (the watchdog, the rail watch and
// USB need the loop to go on). `first` is true on the first call for a
// request. Otherwise it returns the DOS status for the command channel (dos.h:
// DOS_OK, or why it failed) and, in *a, the image to go on with: the new
// one, or after a failure the previous one if it is still intact, or NULL; or
// the listing, which then stays as it is until the next DOS_REQ_LIST.
// Without a mounter, CD: is a syntax error. drive_card.h is the mounter for
// the SD card.
#define DRIVE_MOUNT_BUSY (-1)
typedef int (*drive_mounter_t)(const dos_request_t *r, bool first, dos_answer_t *a);
// Core 0, before drive_init().
void drive_set_mounter(drive_mounter_t fn);

// Core 0, once per pass of the main loop: runs the mounter for a CD: or "$/"
// that core 1 asked for, and hands the result back to it.
void drive_poll(void);
// Core 0: a change to the disk is on its way to the card, so the card cannot go
// to a PC yet.
bool drive_busy(void);
// The built-in demo disk: one BASIC program, "HELLO". The disk in the drive
// until the first CD:.
const vd_image_t *drive_demo_image(void);

// Core 0: the next disk of a set into the drive (the swap key, `drive swap`),
// see drive_card.h. Core 1 first ends what it is doing: a disk that is being
// read stays until the file is closed, or the bus has been quiet for
// DRIVE_SWAP_QUIET_US. Then it goes on as a CD:. False: the last one still
// waits for that, or there is no mounter. A reset of the C64 ends the wait, and
// the disk stays.
#define DRIVE_SWAP_QUIET_US 1000000u
//
// The emulated 1541 has no files: there the disk goes at once, but never while the
// head writes. Its ROM sees what a hand would do to the light barrier of the write protect
// sensor: covered, open, covered, each for DRIVE_HAND_US, and the new disk is in
// at the end.
#define DRIVE_HAND_US 100000u
bool drive_swap(void);

// Core 0: the disk of a program that is being started (launch.h), once the C64 has
// been reset for it. The mounter knows which image (drive_card_insert()). Core 1
// lets go of the old disk at once, so an access of the program waits for the new
// one. A reset that comes in between does not drop it. (The emulated 1541 stays in
// reset for that time, in which a 1541 pulls CLK and DATA low: the C64 waits.)
void drive_insert(void);
// The same for a disk that the user chooses (`drive insert`), at any time. The
// emulated 1541 goes on, as in drive_swap().
void drive_change(void);
// What U1401 writes to $BA, the KERNAL's last device (c64load.c, FA).
#define DRIVE_LAUNCH_DEVICE 8u

// Device number 4 to 30, or 0 to switch the drive off (no answer on the bus).
// A file that is open for writing is lost, one that is being closed is not. The
// emulated 1541 resets, as it looks at its jumpers only then.
void drive_set_device(uint8_t device);

// A number that changes with each byte moved and each step of work on the SD
// card, for 0.5 s after the disk was swapped, and twice a second while the DOS
// has an error message: for the ACT LED (sv_hw_activity()).
uint32_t drive_activity(void);

// Core 0, around a flash erase or program (#111): with `on`, asks core 1 to
// run only from RAM, with its interrupts off and without the DOS, and waits
// at most timeout_ms for it to say so. False: it did not (core 1 stopped,
// or not started): do not write. The bus goes on meanwhile; a transfer
// pauses, holding CLK or DATA, until drive_flash_hold(false, 0).
bool drive_flash_hold(bool on, uint32_t timeout_ms);

// Core 0, each time it has cleared the latch of ~RESET's falling edge
// (sv_hw_reset_fell()): core 1 reads the same latch, see drive_reset.h.
void drive_reset_taken(void);

// Prints the `drive bench` line: the time of a bus step and of the DOS's
// longest calls, measured on core 0.
void drive_bench(void);

// Prints the `drive` line: device, mode, counters, the longest gap between
// two bus steps.
void drive_print_status(void);

#endif

#endif
