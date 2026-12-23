// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual drive (#99) in the supervisor: the serial bus device (iec.c)
// and its DOS (dos.c, d64.c) on core 1, in a loop of its own. Built only
// with SV_DRIVE=1 (`firmware/build.sh supervisor-drive`); off by default
// until the drive has been on the bench.

#ifndef SV_DRIVE_H
#define SV_DRIVE_H

#ifndef SV_DRIVE
#define SV_DRIVE 0
#endif

// The device number at power-on; `drive <n>` and "U0>" change it.
#ifndef SV_DRIVE_DEVICE
#define SV_DRIVE_DEVICE 8
#endif

#if SV_DRIVE

#include <stdint.h>

#include "d64.h"
#include "iec.h"

// Core 0, in setup() after hw_init(): the bus inputs, the image, and core
// 1's start.
void drive_init(void);

// The hook for the image source (#96): the SD card code mounts a .d64 and
// hands it over here (NULL: no disk, "74,DRIVE NOT READY"). Called from
// core 0; core 1 takes it over between two bus steps. read_sector must
// return within about 100 us, as core 1 calls it in the middle of the bus
// handshake (see README.md, Virtual drive): an image copied into RAM at
// mount time meets that, a read from the SD card does not.
void drive_set_image(const vd_image_t *img);
// The built-in demo disk: one BASIC program, "HELLO". The image at start
// until the SD card code is there.
const vd_image_t *drive_demo_image(void);

// Device number 4 to 30, or 0 to switch the drive off (no answer on the bus).
void drive_set_device(uint8_t device);

// Prints the `drive bench` line: the time of a bus step and of the DOS's
// longest calls, measured on core 0.
void drive_bench(void);

// Prints the `drive` line: device, mode, counters, the longest gap between
// two bus steps.
void drive_print_status(void);

#endif

#endif
