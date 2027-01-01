// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual drive as the simulation sees it, see fw_drive.cpp.

#ifndef SYSTEM_DRIVE_BOARD_H
#define SYSTEM_DRIVE_BOARD_H

#include "firmware.h"

struct DriveBoard {
    Firmware fw;
    void (*insert)(const uint8_t *d64);  // a disk image
    unsigned (*errors)();                // the drive's own count
    // Core 0's part of CD: (drive_poll()), and the mounter for it, before start().
    void (*poll)();
    void (*set_mounter)(int (*fn)(const char *name, bool first, const void **img));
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
