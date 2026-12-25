// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Who may use the SD card (#96): one lock for the card, its SPI bus and
// FatFs, shared by both cores of the supervisor.
//
// The supervisor uses the card from more than one place: the main loop on
// core 0 (card detect, settings, the Datasette's TAP stream, #97's direct
// load), the virtual drive on core 1 (#99), and a PC over USB (c64msc.h).
// The card, SPI0 and FatFs's buffers can serve only one of them at a time.
//
// Rules:
//   - Every FatFs call takes the lock by itself (FF_FS_REENTRANT, see
//     fatfs/README.md) and waits for it at most C64SD_LOCK_TIMEOUT_MS; if
//     the other core holds it longer, the call returns FR_TIMEOUT.
//   - f_mount(), f_unmount() and f_mkfs() are not covered by FatFs's own
//     locking: call them with the lock held. So are c64sd_init(),
//     c64sd_eject(), c64sd_disk_attach() and any direct c64sd_read() or
//     c64sd_write() outside FatFs.
//   - The lock is recursive per core: a caller that holds it can call
//     FatFs, which takes it again. Hold it across several calls that must
//     not be interleaved with the other core (open, seek, read, close of an
//     image).
//   - Never from an interrupt handler: the lock belongs to a core, so an
//     interrupt would enter a lock that its own core's main loop holds.
//     c64sd_lock_try() returns false in an interrupt handler.
//   - A time-critical loop (the bus loop of the virtual drive on core 1)
//     must not wait: use c64sd_lock_try() and come back later when it
//     returns false, or ask core 0 to do the card work (mounting an image,
//     reading a directory) and pick up the result.
//   - Before the card goes to a PC (c64msc.h, release hook), the firmware
//     takes the lock with c64sd_lock_try() ("not yet" when that fails),
//     closes its files, unmounts and detaches the disk, and lets go. While
//     the PC has the card, the disk is detached and every FatFs call
//     fails at once (FR_NOT_ENABLED with a path, FR_INVALID_OBJECT on an
//     open file), so the PC side needs no lock of this kind.
#ifndef C64SD_LOCK_H
#define C64SD_LOCK_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#ifndef C64SD_LOCK_TIMEOUT_MS
#define C64SD_LOCK_TIMEOUT_MS 1000u  // how long a FatFs call waits for the lock
#endif

// Takes the lock if it is free or already held by this core. Never waits.
bool c64sd_lock_try(void);
// Waits at most ms for the lock. False: not taken (timeout, or an interrupt handler).
bool c64sd_lock_wait(uint32_t ms);
// Waits for the lock as long as it takes (not in an interrupt handler).
void c64sd_lock(void);
// Gives back one level of the lock.
void c64sd_unlock(void);

#ifdef __cplusplus
}
#endif

#endif
