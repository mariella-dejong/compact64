// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The disk of the emulated 1541 as core 1 uses it, see drive_card.h. All of it
// runs from RAM, also while core 0 writes the flash, so it calls nothing that is
// in flash: no d64.c, no memcpy().

#include "drive_card.h"

#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_ON_DEVICE)
#include "pico.h"
#define DISK_FAST(f) __not_in_flash_func(f)
#else
#define DISK_FAST(f) f
#endif

// The number of a sector, or `sectors` if the image does not have it.
static __attribute__((noinline)) unsigned DISK_FAST(index_of)(unsigned sectors, unsigned track, unsigned sector) {
    const unsigned t = track - 1;
    if (t >= D64_MAX_TRACKS) {
        return sectors;
    }
    const unsigned in_track = t < 17 ? 21 : t < 24 ? 19 : t < 30 ? 18 : 17;
    const unsigned before = t < 17 ? 21 * t : t < 24 ? 357 + 19 * (t - 17) : t < 30 ? 490 + 18 * (t - 24) : 598 + 17 * (t - 30);
    return sector < in_track && before + sector < sectors ? before + sector : sectors;
}

const uint8_t *DISK_FAST(drive_card_sector)(void *ctx, unsigned track, unsigned sector) {
    const drive_card_t *c = ctx;
    const unsigned sectors = c->size / 256u;
    const unsigned i = index_of(sectors, track, sector);
    return c->raw.on && i < sectors ? &c->data[256u * i] : NULL;
}

void DISK_FAST(drive_card_write_sector)(void *ctx, unsigned track, unsigned sector, const uint8_t *buf256) {
    drive_card_t *c = ctx;
    const unsigned sectors = c->size / 256u;
    const unsigned i = index_of(sectors, track, sector);
    if (c->raw.on && !c->raw.read_only && i < sectors) {
        // Refused only after minutes as a protected disk, see disk_queue.h.
        (void)disk_queue_put(&c->raw.queue, i, &c->data[256u * i], buf256);
    }
}

uint8_t DISK_FAST(drive_card_sector_error)(void *ctx, unsigned track, unsigned sector) {
    const drive_card_t *c = ctx;
    const unsigned sectors = c->size / 256u;
    const unsigned i = index_of(sectors, track, sector);
    const bool table = c->raw.on && c->file_size > c->size && c->file_size <= sizeof(c->data);
    const uint8_t code = table && i < sectors ? c->data[c->size + i] : 1;
    return code ? code : 1;
}

bool DISK_FAST(drive_card_protected)(const drive_card_t *c) {
    return !c->raw.on || c->raw.read_only || c->raw.status != DOS_OK || disk_queue_far(&c->raw.queue);
}

bool DISK_FAST(drive_card_all_saved)(const drive_card_t *c) { return disk_queue_empty(&c->raw.queue); }
