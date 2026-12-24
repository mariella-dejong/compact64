// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Builds .prg, .d64, .t64 and .tap images in memory for the host tests, so
// that no image with someone else's content is needed. The contents are
// made-up bytes.

#ifndef IMAGES_H
#define IMAGES_H

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "c64img.h"

// Pseudo-random test data.
static void fill(uint8_t *p, uint32_t n, uint32_t seed) {
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

// PETSCII from ASCII for names: upper-case letters, digits, punctuation.
static void petscii(uint8_t *out, const char *in, unsigned max, uint8_t pad) {
    unsigned i = 0;
    for (; in[i] && i < max; i++) {
        const char c = in[i];
        out[i] = (uint8_t)((c >= 'a' && c <= 'z') ? c - 32 : c);
    }
    for (; i < max; i++) {
        out[i] = pad;
    }
}

// ---- .prg ---------------------------------------------------------------------

static uint8_t *make_prg(uint16_t load, uint32_t data_len, uint32_t seed, uint32_t *size) {
    uint8_t *p = malloc(data_len + 2);
    p[0] = (uint8_t)load;
    p[1] = (uint8_t)(load >> 8);
    fill(p + 2, data_len, seed);
    *size = data_len + 2;
    return p;
}

// ---- .d64 ---------------------------------------------------------------------

typedef struct {
    uint8_t *data;
    uint32_t size;
    c64img_d64_t geo;   // for the offsets
    unsigned next_track, next_sector;  // next free data sector
    unsigned dir_sector;               // current directory sector on track 18
    unsigned dir_entries;
} d64b_t;

static uint8_t *d64b_sector(d64b_t *b, unsigned t, unsigned s) {
    return b->data + c64img_d64_offset(&b->geo, t, s);
}

static void d64b_init(d64b_t *b, unsigned tracks, int error_table) {
    const unsigned sectors = tracks == 35 ? 683 : tracks == 40 ? 768 : 802;
    memset(b, 0, sizeof(*b));
    b->size = sectors * 256u + (error_table ? sectors : 0);
    b->data = calloc(1, b->size);
    b->geo.tracks = (uint8_t)tracks;
    b->geo.sectors = (uint16_t)sectors;
    if (error_table) {
        memset(b->data + sectors * 256u, 1, sectors);
    }
    uint8_t *bam = d64b_sector(b, 18, 0);
    bam[0] = 18;
    bam[1] = 1;
    bam[2] = 'A';
    for (unsigned t = 1; t <= 35; t++) {
        bam[4 * t] = t == 18 ? 0 : (uint8_t)c64img_d64_sectors(t);
    }
    petscii(bam + 0x90, "TEST DISK", 16, 0xa0);
    bam[0xa0] = bam[0xa1] = 0xa0;
    bam[0xa2] = 'T';
    bam[0xa3] = 'D';
    bam[0xa4] = 0xa0;
    bam[0xa5] = '2';
    bam[0xa6] = 'A';
    d64b_sector(b, 18, 1)[1] = 0xff;  // empty last directory sector
    b->dir_sector = 1;
    b->next_track = 1;
}

static void d64b_next(d64b_t *b, unsigned *t, unsigned *s) {
    *t = b->next_track;
    *s = b->next_sector;
    if (++b->next_sector >= c64img_d64_sectors(b->next_track)) {
        b->next_sector = 0;
        b->next_track++;
        if (b->next_track == 18) {
            b->next_track = 19;
        }
    }
}

// Adds a file: its chain of sectors and a directory entry. type is the
// whole type byte (0x82 for a closed PRG). Returns the entry.
static uint8_t *d64b_add(d64b_t *b, const char *name, uint8_t type, const uint8_t *data, uint32_t len) {
    if (b->dir_entries == 8) {
        // A new directory sector, linked from the current one.
        const unsigned s = b->dir_sector + 1;
        uint8_t *cur = d64b_sector(b, 18, b->dir_sector);
        cur[0] = 18;
        cur[1] = (uint8_t)s;
        d64b_sector(b, 18, s)[1] = 0xff;
        b->dir_sector = s;
        b->dir_entries = 0;
    }
    uint8_t *e = d64b_sector(b, 18, b->dir_sector) + 32 * b->dir_entries++;
    e[2] = type;
    petscii(e + 5, name, 16, 0xa0);
    unsigned blocks = 0;
    if (len) {
        unsigned t, s;
        d64b_next(b, &t, &s);
        e[3] = (uint8_t)t;
        e[4] = (uint8_t)s;
        for (uint32_t pos = 0; pos < len; pos += 254) {
            uint8_t *sec = d64b_sector(b, t, s);
            const uint32_t n = len - pos < 254 ? len - pos : 254;
            memcpy(sec + 2, data + pos, n);
            blocks++;
            if (pos + 254 < len) {
                d64b_next(b, &t, &s);
                sec[0] = (uint8_t)t;
                sec[1] = (uint8_t)s;
            } else {
                sec[0] = 0;
                sec[1] = (uint8_t)(n + 1);
            }
        }
    }
    e[30] = (uint8_t)blocks;
    e[31] = (uint8_t)(blocks >> 8);
    return e;
}

// ---- .t64 ---------------------------------------------------------------------

typedef struct {
    const char *name;
    uint16_t load;
    uint32_t len;     // data bytes, without a load address
    uint16_t end;     // 0: load + len (right); otherwise written as is
    uint8_t entry_type;
} t64_entry_t;

static uint8_t *make_t64(const t64_entry_t *entries, unsigned n, unsigned max, uint32_t *size) {
    uint32_t total = 64 + 32 * max;
    for (unsigned i = 0; i < n; i++) {
        total += entries[i].len;
    }
    uint8_t *p = calloc(1, total);
    memcpy(p, "C64S tape image file", 20);
    p[32] = 0x01;
    p[33] = 0x01;
    p[34] = (uint8_t)max;
    p[35] = (uint8_t)(max >> 8);
    p[36] = (uint8_t)n;
    petscii(p + 40, "TEST TAPE", 24, 0x20);
    uint32_t off = 64 + 32 * max;
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = p + 64 + 32 * i;
        const uint16_t end = entries[i].end ? entries[i].end : (uint16_t)(entries[i].load + entries[i].len);
        e[0] = entries[i].entry_type ? entries[i].entry_type : 1;
        e[1] = 0x82;
        e[2] = (uint8_t)entries[i].load;
        e[3] = (uint8_t)(entries[i].load >> 8);
        e[4] = (uint8_t)end;
        e[5] = (uint8_t)(end >> 8);
        e[8] = (uint8_t)off;
        e[9] = (uint8_t)(off >> 8);
        e[10] = (uint8_t)(off >> 16);
        petscii(e + 16, entries[i].name, 16, 0x20);
        fill(p + off, entries[i].len, 100 + i);
        off += entries[i].len;
    }
    *size = total;
    return p;
}

// ---- .tap ---------------------------------------------------------------------

static uint8_t *make_tap(uint8_t version, const uint8_t *pulses, uint32_t n, uint32_t stated, uint32_t *size) {
    uint8_t *p = calloc(1, 20 + n);
    memcpy(p, "C64-TAPE-RAW", 12);
    p[12] = version;
    p[16] = (uint8_t)stated;
    p[17] = (uint8_t)(stated >> 8);
    p[18] = (uint8_t)(stated >> 16);
    p[19] = (uint8_t)(stated >> 24);
    memcpy(p + 20, pulses, n);
    *size = 20 + n;
    return p;
}

#endif
