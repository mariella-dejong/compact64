// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// FatFs's disk functions (fatfs/diskio.h) on a c64sd_blockdev_t; see c64sd_disk.h.

#include "c64sd_disk.h"

#include "fatfs/ff.h"
#include "fatfs/diskio.h"

static const c64sd_blockdev_t *device;
static DSTATUS state = STA_NOINIT;

void c64sd_disk_attach(const c64sd_blockdev_t *dev) {
    device = dev;
    state = STA_NOINIT | (dev ? 0 : STA_NODISK);
}

DSTATUS disk_initialize(BYTE pdrv) {
    if (pdrv != 0 || !device) {
        return STA_NOINIT | STA_NODISK;
    }
    if (!device->init || device->init(device->ctx)) {
        state = device->write_protected ? STA_PROTECT : 0;
    }
    return state;
}

DSTATUS disk_status(BYTE pdrv) {
    if (pdrv != 0 || !device) {
        return STA_NOINIT | STA_NODISK;
    }
    return state;
}

DRESULT disk_read(BYTE pdrv, BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || !device || (state & STA_NOINIT)) {
        return RES_NOTRDY;
    }
    return device->read(device->ctx, (uint32_t)sector, buff, count) ? RES_OK : RES_ERROR;
}

DRESULT disk_write(BYTE pdrv, const BYTE *buff, LBA_t sector, UINT count) {
    if (pdrv != 0 || !device || (state & STA_NOINIT)) {
        return RES_NOTRDY;
    }
    if (state & STA_PROTECT) {
        return RES_WRPRT;
    }
    return device->write(device->ctx, (uint32_t)sector, buff, count) ? RES_OK : RES_ERROR;
}

DRESULT disk_ioctl(BYTE pdrv, BYTE cmd, void *buff) {
    if (pdrv != 0 || !device || (state & STA_NOINIT)) {
        return RES_NOTRDY;
    }
    switch (cmd) {
    case CTRL_SYNC:
        return RES_OK;  // c64sd_write() returns once the card is no longer busy
    case GET_SECTOR_COUNT:
        *(LBA_t *)buff = device->blocks(device->ctx);
        return RES_OK;
    case GET_BLOCK_SIZE:
        *(DWORD *)buff = 1;  // unknown erase block size
        return RES_OK;
    default:
        return RES_PARERR;
    }
}

static bool card_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    return c64sd_read(ctx, lba, buf, count) == C64SD_OK;
}

static bool card_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    return c64sd_write(ctx, lba, buf, count) == C64SD_OK;
}

static uint32_t card_blocks(void *ctx) {
    return ((const c64sd_card_t *)ctx)->blocks;
}

void c64sd_disk_card(c64sd_blockdev_t *dev, c64sd_card_t *card) {
    dev->ctx = card;
    dev->init = NULL;
    dev->read = card_read;
    dev->write = card_write;
    dev->blocks = card_blocks;
    // The CSD's PERM_WRITE_PROTECT and TMP_WRITE_PROTECT: cards that are worn out
    // may set the first one by themselves.
    dev->write_protected = (card->csd[14] & 0x30u) != 0;
}
