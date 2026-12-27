// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The block device under FatFs (drive 0): the SD card (c64sd_card.h) on the
// board, a RAM disk in the host tests. c64sd_disk_attach() connects one;
// FatFs then reaches it through disk_read(), disk_write() and the other
// functions of fatfs/diskio.h, which c64sd_disk.c implements.
//
// The same block device is what USB mass storage (#96, later) offers to a
// PC while the card is not mounted; the two must never use it at once.

#ifndef C64SD_DISK_H
#define C64SD_DISK_H

#include <stdbool.h>
#include <stdint.h>

#include "c64sd_card.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    void *ctx;
    // Each returns true on success. init may do nothing.
    bool (*init)(void *ctx);
    bool (*read)(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count);
    bool (*write)(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count);
    uint32_t (*blocks)(void *ctx);  // number of 512-byte blocks
    bool write_protected;
} c64sd_blockdev_t;

// Connects (or with NULL, disconnects) the device of drive 0. Unmount the
// file system (f_unmount) before changing it.
void c64sd_disk_attach(const c64sd_blockdev_t *dev);

// A block device on an initialised card. The card must stay valid.
void c64sd_disk_card(c64sd_blockdev_t *dev, c64sd_card_t *card);

#ifdef __cplusplus
}
#endif

#endif
