// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual drive as the simulation sees it, see fw_drive.cpp.

#ifndef SYSTEM_DRIVE_BOARD_H
#define SYSTEM_DRIVE_BOARD_H

#include "dos.h"
#include "drive.h"
#include "drive_1541.h"
#include "firmware.h"

struct DriveBoard {
    Firmware fw;
    void (*insert)(const uint8_t *d64);  // a disk image
    unsigned (*errors)();                // the drive's own count
    // Core 0's part of CD: and "$/" (drive_poll()), and the mounter for it,
    // before start().
    void (*poll)();
    void (*set_mounter)(int (*fn)(const dos_request_t *r, bool first, dos_answer_t *a));
    bool (*swap)();  // drive_swap()
    void (*insert_disk)();  // drive_insert()
    void (*change_disk)();  // drive_change()
    // The emulated 1541: its disk, before start(), and what drive_mode.h needs.
    void (*set_1541)(const drive_1541_disk_t *disk);
    drive_mode_link_t *(*mode_link)();
    bool (*changes_disk)();
    bool (*disk_answered)();
    bool (*runs_1541)();
    uint8_t *(*rom_buffer)();
    d41_status_t (*status_1541)();
    void (*set_device)(uint8_t device);
    // drive_flash_hold(): asks, and whether core 1 stands still.
    void (*hold)(bool on);
    bool (*held)();
    // ~RESET's falling edge: the latch that both cores read, and core 0's
    // word that it has cleared it.
    void (*reset_latch)(bool fell);
    void (*reset_taken)();
    unsigned (*resets)();    // of the drive, so far
    bool (*file_open)();     // a channel is open
    const char *(*mode)();   // iec_mode_name()
};
extern const DriveBoard fw_drive;

#endif
