// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card as a USB drive (#96): who has the card, the firmware or a PC,
// and the block access of USB mass storage. Plain C, so the host tests run
// it; the USB side is in the Compact64SdUsb library (TinyUSB's MSC class).
//
// The card is either mounted by the firmware (FatFs, and the features that
// read it: the virtual drive, the Datasette, ROM images) or offered to the
// PC, never both:
//
//   NO_CARD ──card──> FIRMWARE ──PC attached, allowed──> TO_USB ──released──> USB
//      ^                 ^                                                      │
//      └──card out───────┴──── PC ejects or unplugs, not allowed (quiet) ───────┘
//
//   - A new card always goes to the firmware first, which reads its
//     settings (/compact64.ini) before it can hand the card over.
//   - Handing over: the core asks the firmware to let go (release hook:
//     pause the features, close files, f_unmount). The firmware may say
//     "not yet" (a transfer in progress); the core asks again on the next
//     poll, and the PC sees "no medium" in the meantime. Once released, the
//     PC sees a new medium (unit attention) and reads it.
//   - Handing back: when the PC ejects the drive (START STOP UNIT), when
//     it is unplugged (VBUS or the USB configuration goes), when the
//     firmware no longer allows it (c64msc_allow(false), for example when
//     the C64 is switched on), or when the user takes it back
//     (c64msc_take_back()). For c64msc_allow(false) the core waits until
//     the PC allows medium removal (PREVENT ALLOW MEDIUM REMOVAL: Linux,
//     for one, prevents it while the volume is mounted, because it keeps
//     file system data in its cache) and has not read or written for
//     C64MSC_QUIET_MS, so that neither the PC's cache nor a copy is cut
//     off; the PC then sees the medium go away. While it waits,
//     c64msc_pc_holds() is true: tell the user to eject the drive on the
//     PC. c64msc_take_back() does not wait: it is the same as pulling a
//     USB stick, for an explicit user action only. Everything the PC has
//     sent is on the card before the firmware gets it back (acquire hook:
//     f_mount, resume).
//   - Card out: whoever had it loses it; writes not yet on the card are lost.
//
// The PC's reads and writes come from the USB stack (an interrupt on the
// RP2350) in pieces of up to 64 bytes (Arduino-Pico's own USB stack) or
// 512 bytes (Adafruit TinyUSB), at any offset. A read cache of
// C64MSC_CACHE_BLOCKS blocks reads ahead with one CMD18, and a write buffer
// of as many blocks collects consecutive blocks for one CMD25. The write
// buffer is written out at the end of every WRITE(10) command (c64msc_flush
// from the USB stack), when it is full, before a read, on SYNCHRONIZE
// CACHE, on eject, on unplug, and after C64MSC_FLUSH_MS without writes.
//
// The USB stack and the main loop may run at the same time (an interrupt,
// or the other core): the main loop takes a lock for every card access and
// change of owner, and the USB side never waits for it (c64msc_hooks_t).

#ifndef C64MSC_H
#define C64MSC_H

#include <stdbool.h>
#include <stdint.h>

#include "c64sd_disk.h"

#ifdef __cplusplus
extern "C" {
#endif

#ifndef C64MSC_CACHE_BLOCKS
#define C64MSC_CACHE_BLOCKS 8u  // 4 KB read cache and 4 KB write buffer
#endif
#define C64MSC_QUIET_MS 1000u   // no PC access for this long before the firmware takes the card back
#define C64MSC_FLUSH_MS 20u     // write the buffer out after this long without writes

typedef enum {
    C64MSC_NO_CARD = 0,  // no working card
    C64MSC_FIRMWARE,     // the firmware has the card
    C64MSC_TO_USB,       // waiting for the firmware to let go
    C64MSC_USB,          // the PC has the card
} c64msc_owner_t;

const char *c64msc_owner_name(c64msc_owner_t owner);

typedef struct {
    void *ctx;
    // The firmware lets go of the card: pause what uses it, close files,
    // f_unmount, c64sd_disk_attach(NULL). Return false for "not yet"; with
    // forced (the card is gone) the answer does not matter.
    bool (*release)(void *ctx, bool forced);
    // The firmware takes the card (again): c64sd_disk_attach(dev), f_mount,
    // resume what uses it.
    void (*acquire)(void *ctx, const c64sd_blockdev_t *dev);
    uint32_t (*millis)(void *ctx);
    // The lock between the USB side and the main loop (NULL: none). The
    // main loop takes it with lock() for every card access and change of
    // owner; the USB side enters with usb_enter(), which must not block
    // (false: busy, the USB stack asks again), and leaves with usb_leave().
    // With Arduino-Pico's USB stack, lock() is the stack's own mutex, which
    // keeps the USB task from running, and usb_enter/usb_leave are NULL.
    void (*lock)(void *ctx);
    void (*unlock)(void *ctx);
    bool (*usb_enter)(void *ctx);
    void (*usb_leave)(void *ctx);
} c64msc_hooks_t;

typedef struct {
    c64msc_hooks_t hooks;
    volatile c64msc_owner_t owner;
    const c64sd_blockdev_t *dev;      // the card in use
    const c64sd_blockdev_t *new_dev;  // the card as last reported (NULL: none)
    bool card_changed;
    bool host, allowed;
    volatile bool prevent;          // set from the USB side
    volatile bool host_ejected;     // set from the USB side
    volatile bool unit_attention;   // tell the PC the medium changed, once
    uint32_t last_io, last_write;
    uint32_t blocks;
    // Read cache: blocks rlba to rlba + rcount - 1.
    uint8_t rbuf[C64MSC_CACHE_BLOCKS * 512u];
    uint32_t rlba, rcount;
    // Write buffer: wcount whole blocks from wlba on, and wfill bytes of the next.
    uint8_t wbuf[C64MSC_CACHE_BLOCKS * 512u];
    uint32_t wlba, wcount, wfill;
    bool write_failed;        // a buffered write failed: the next PC access fails
    // Statistics
    uint32_t blocks_read, blocks_written, card_reads, card_writes, errors, lost_writes, handovers;
} c64msc_t;

void c64msc_init(c64msc_t *m, const c64msc_hooks_t *hooks);

// ---- Main loop -------------------------------------------------------------------

// The card: a block device on an initialised card, or NULL when it is out
// (or failed to start). Call on every change of the card.
void c64msc_card(c64msc_t *m, const c64sd_blockdev_t *dev);
// A PC is attached: VBUS is there and the USB device is configured.
void c64msc_host(c64msc_t *m, bool attached);
// Whether the firmware lets the PC have the card at all (default: yes).
// With false the card comes back once the PC allows removal and is quiet.
void c64msc_allow(c64msc_t *m, bool allowed);
// Takes the card back from the PC now, whatever the PC says, as if it had
// ejected it (it gets the card again when plugged in again). Data the PC
// still has in its cache is lost: only on an explicit user action.
void c64msc_take_back(c64msc_t *m);
// The firmware has withdrawn the card (c64msc_allow(false)), but the PC
// keeps it mounted (it prevents medium removal): the user should eject the
// drive on the PC, or take it back with c64msc_take_back().
bool c64msc_pc_holds(const c64msc_t *m);
// Runs the changes of owner and the delayed write; call it often from the
// main loop. Returns the owner.
c64msc_owner_t c64msc_poll(c64msc_t *m);

// ---- USB side ----------------------------------------------------------------------

// The medium is there for the PC. With a unit attention pending, the first
// call returns false and clears it (*attention true): the PC reads the medium again.
bool c64msc_ready(c64msc_t *m, bool *attention);
uint32_t c64msc_blocks(const c64msc_t *m);
bool c64msc_writable(const c64msc_t *m);
// READ(10) and WRITE(10) data: len bytes from byte offset in block lba on.
// Return len, 0 for "busy, call again", or -1 for an error (the PC sees
// the command fail).
int32_t c64msc_read(c64msc_t *m, uint32_t lba, uint32_t offset, void *buf, uint32_t len);
int32_t c64msc_write(c64msc_t *m, uint32_t lba, uint32_t offset, const void *buf, uint32_t len);
// Writes the buffer out (end of WRITE(10), SYNCHRONIZE CACHE). False on a write error.
bool c64msc_flush(c64msc_t *m);
// START STOP UNIT: load_eject with start false is an eject.
void c64msc_start_stop(c64msc_t *m, bool start, bool load_eject);
// PREVENT ALLOW MEDIUM REMOVAL: while removal is prevented,
// c64msc_allow(false) does not take the card from the PC.
void c64msc_prevent(c64msc_t *m, bool prevent);

#ifdef __cplusplus
}
#endif

#endif
