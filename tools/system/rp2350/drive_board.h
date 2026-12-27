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
};
extern const DriveBoard fw_drive;

#endif
