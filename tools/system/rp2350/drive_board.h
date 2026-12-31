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
};
extern const DriveBoard fw_drive;

#endif
