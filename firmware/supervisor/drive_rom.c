// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See drive_rom.h.

#include "drive_rom.h"

#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"

#define HALF (DRIVE_ROM_SIZE / 2u)

static const char whole[] = "/roms/1541.bin";
static const char *const halves[2] = {"/roms/1541-c000.bin", "/roms/1541-e000.bin"};

// What the check needs of the 16 KB, so that they need not be in RAM.
typedef struct {
    uint32_t sum[2];
    uint8_t first;
    bool varied[2];
    uint8_t reset[2];
} seen_t;

static void look(seen_t *s, uint32_t at, const uint8_t *b, unsigned n) {
    for (unsigned i = 0; i < n; i++, at++) {
        const unsigned h = at / HALF;
        s->first = at % HALF ? s->first : b[i];
        s->varied[h] = s->varied[h] || b[i] != s->first;
        s->sum[h] += b[i];
        if (at >= DRIVE_ROM_SIZE - 4 && at < DRIVE_ROM_SIZE - 2) {
            s->reset[at % 2] = b[i];
        }
    }
}

// The bytes of one file. FR_NO_FILE: there is none. *ok false: a wrong size.
static FRESULT read_file(const char *path, uint32_t at, uint32_t size, uint8_t *to, seen_t *s, bool *ok, char *text,
                         size_t text_size) {
    FIL f;
    FRESULT r = f_open(&f, path, FA_READ);
    if (r != FR_OK) {
        return r == FR_NO_PATH ? FR_NO_FILE : r;
    }
    *ok = f_size(&f) == size;
    if (!*ok) {
        snprintf(text, text_size, "%s has %lu bytes, not %lu", path, (unsigned long)f_size(&f), (unsigned long)size);
    }
    for (uint32_t n = 0; *ok && r == FR_OK && n < size;) {
        uint8_t b[256];
        UINT got = 0;
        r = f_read(&f, b, sizeof(b), &got);
        if (r == FR_OK && got != sizeof(b)) {
            r = FR_DISK_ERR;
        }
        if (r == FR_OK) {
            look(s, at + n, b, sizeof(b));
            if (to) {
                memcpy(to + at + n, b, sizeof(b));
            }
            n += sizeof(b);
        }
    }
    f_close(&f);
    return r;
}

// The sum of the drive's own test, 0 to 254: bytes added with the carry.
static unsigned check_sum(const seen_t *s, unsigned half) { return s->sum[half] % 255u; }

static drive_rom_t judge(const seen_t *s, bool one_file, char *text, size_t size) {
    const unsigned sum[2] = {check_sum(s, 0), check_sum(s, 1)};
    const char *const name[2] = {one_file ? whole : halves[0], one_file ? whole : halves[1]};
    for (unsigned h = 0; h < 2; h++) {
        if (!s->varied[h]) {
            snprintf(text, size, "%s%s is the same byte throughout", one_file ? "one half of " : "", name[h]);
            return DRIVE_ROM_WRONG;
        }
    }
    if (sum[0] == 0xE0 && sum[1] == 0xC0) {
        snprintf(text, size, one_file ? "the two halves of %s are swapped" : "%s and the e000 file are swapped", name[0]);
        return DRIVE_ROM_WRONG;
    }
    if (s->reset[1] < 0xC0) {
        snprintf(text, size, "%s is no 1541 ROM: its reset vector is $%02X%02X", name[1], s->reset[1], s->reset[0]);
        return DRIVE_ROM_WRONG;
    }
    for (unsigned h = 0; h < 2; h++) {  // taken all the same: there are modified ROMs
        const unsigned want = h ? 0xE0 : 0xC0;
        if (sum[h] != want) {
            snprintf(text, size, "WARNING: %s is modified or damaged: checksum $%02X, not $%02X; used anyway", name[h], sum[h],
                     want);
            return DRIVE_ROM_OK;
        }
    }
    snprintf(text, size, "the ROM is good (%s)", one_file ? whole : "1541-c000.bin and 1541-e000.bin");
    return DRIVE_ROM_OK;
}

static drive_rom_t load(const drive_card_hooks_t *h, uint8_t *to, char *text, size_t size) {
    seen_t s;
    memset(&s, 0, sizeof(s));
    FRESULT r = h->mount(h->ctx);
    if (r != FR_OK) {
        if (h->card_in(h->ctx)) {
            snprintf(text, size, "the SD card cannot be read (error %d)", (int)r);
        } else {
            snprintf(text, size, "no SD card");
        }
        return DRIVE_ROM_UNREADABLE;
    }
    bool ok = true;
    bool one_file = true;
    r = read_file(whole, 0, DRIVE_ROM_SIZE, to, &s, &ok, text, size);
    if (r == FR_NO_FILE) {
        one_file = false;
        bool there[2] = {false, false};
        r = FR_OK;
        for (unsigned i = 0; i < 2 && r == FR_OK && ok; i++) {
            r = read_file(halves[i], i * HALF, HALF, to, &s, &ok, text, size);
            there[i] = r == FR_OK;
            r = r == FR_NO_FILE ? FR_OK : r;
        }
        if (r == FR_OK && ok && !(there[0] && there[1])) {
            if (there[0] || there[1]) {
                snprintf(text, size, "%s is missing", halves[there[0] ? 1 : 0]);
            } else {
                snprintf(text, size, "no ROM on the SD card: %s (16384 bytes) is missing", whole);
            }
            return DRIVE_ROM_NONE;
        }
    }
    if (r != FR_OK) {
        snprintf(text, size, "the SD card cannot be read (error %d)", (int)r);
        if (r == FR_DISK_ERR || r == FR_NOT_READY) {
            h->card_failed(h->ctx);
        }
        return DRIVE_ROM_UNREADABLE;
    }
    return ok ? judge(&s, one_file, text, size) : DRIVE_ROM_WRONG;
}

drive_rom_t drive_rom_load(const drive_card_hooks_t *h, uint8_t *to, char *text, size_t size) {
    drive_rom_t r = DRIVE_ROM_UNREADABLE;
    if (c64sd_lock_try()) {
        r = load(h, to, text, size);
        c64sd_unlock();
    } else {
        snprintf(text, size, "the SD card is busy");
    }
    if (r != DRIVE_ROM_OK && to) {
        memset(to, 0, DRIVE_ROM_SIZE);
    }
    return r;
}
