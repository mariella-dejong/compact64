// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The .d64 format for the virtual drive, see d64.h.

#include "d64.h"

#include <string.h>

unsigned d64_sectors(unsigned track) {
    if (track < 1 || track > D64_MAX_TRACKS) {
        return 0;
    }
    return track <= 17 ? 21 : track <= 24 ? 19 : track <= 30 ? 18 : 17;
}

long d64_offset(unsigned track, unsigned sector) {
    if (sector >= d64_sectors(track)) {
        return -1;
    }
    long n = 0;
    for (unsigned t = 1; t < track; t++) {
        n += d64_sectors(t);
    }
    return (n + sector) * 256;
}

static int read_sec(const vd_image_t *img, unsigned track, unsigned sector, uint8_t *buf) {
    if (!img || !img->read_sector || sector >= d64_sectors(track)) {
        return -1;
    }
    return img->read_sector(img->ctx, track, sector, buf) < 0 ? -1 : 0;
}

// A name field of 16 bytes, padded with 0xA0, as a C string.
static void name_of(const uint8_t *field, char out[17]) {
    unsigned n = 0;
    while (n < 16 && field[n] != 0xA0) {
        out[n] = (char)field[n];
        n++;
    }
    out[n] = '\0';
}

int d64_header(const vd_image_t *img, char name[17], char id[6], unsigned *free_blocks) {
    uint8_t bam[256];
    if (read_sec(img, D64_DIR_TRACK, 0, bam) < 0) {
        return -1;
    }
    for (unsigned i = 0; i < 16; i++) {
        name[i] = bam[0x90 + i] == 0xA0 ? ' ' : (char)bam[0x90 + i];
    }
    name[16] = '\0';
    for (unsigned i = 0; i < 5; i++) {
        id[i] = bam[0xA2 + i] == 0xA0 ? ' ' : (char)bam[0xA2 + i];
    }
    id[5] = '\0';
    unsigned n = 0;
    for (unsigned t = 1; t <= D64_TRACKS; t++) {
        if (t != D64_DIR_TRACK) {  // the 1541 does not count the directory track
            n += bam[4 * t];
        }
    }
    *free_blocks = n;
    return 0;
}

int d64_dir_open(const vd_image_t *img, d64_dir_t *dir) {
    memset(dir, 0, sizeof(*dir));
    dir->img = img;
    dir->track = D64_DIR_TRACK;
    dir->sector = 1;
    if (read_sec(img, dir->track, dir->sector, dir->buf) < 0) {
        return -1;
    }
    dir->sectors = 1;
    return 0;
}

int d64_dir_next(d64_dir_t *dir, d64_entry_t *e) {
    for (;;) {
        if (dir->index == 8) {
            const uint8_t t = dir->buf[0], s = dir->buf[1];
            if (t == 0) {
                return 0;
            }
            if (++dir->sectors > D64_MAX_SECTORS || read_sec(dir->img, t, s, dir->buf) < 0) {
                return -1;
            }
            dir->track = t;
            dir->sector = s;
            dir->index = 0;
        }
        const uint8_t *p = &dir->buf[32 * dir->index++];
        if ((p[2] & 0x07) == D64_DEL && !(p[2] & 0x80)) {
            continue;  // deleted or never used
        }
        e->type = p[2] & 0x07;
        e->closed = (p[2] & 0x80) != 0;
        e->locked = (p[2] & 0x40) != 0;
        e->track = p[3];
        e->sector = p[4];
        name_of(&p[5], e->name);
        e->blocks = (uint16_t)(p[30] | (p[31] << 8));
        return 1;
    }
}

bool d64_match(const char *pattern, const char *name) {
    for (;; pattern++, name++) {
        if (*pattern == '*') {
            return true;
        }
        if (*pattern == '\0' || *name == '\0') {
            return *pattern == *name;
        }
        if (*pattern != '?' && *pattern != *name) {
            return false;
        }
    }
}

int d64_find(const vd_image_t *img, const char *pattern, uint8_t type, d64_entry_t *e) {
    d64_dir_t dir;
    if (d64_dir_open(img, &dir) < 0) {
        return -1;
    }
    int r;
    while ((r = d64_dir_next(&dir, e)) > 0) {
        if (e->type != D64_DEL && (type == D64_DEL || e->type == type) && d64_match(pattern, e->name)) {
            return 1;
        }
    }
    return r;
}

int d64_file_open(const vd_image_t *img, uint8_t track, uint8_t sector, d64_file_t *f) {
    memset(f, 0, sizeof(*f));
    f->img = img;
    if (read_sec(img, track, sector, f->buf) < 0) {
        return -1;
    }
    f->pos = 2;
    f->sectors = 1;
    f->open = true;
    return 0;
}

// The index of the last byte in the sector in buf.
static unsigned last_index(const d64_file_t *f) {
    return f->buf[0] == 0 ? f->buf[1] : 255u;
}

// Makes buf[pos] the next byte: 1, or 0 at the end of the file.
static int ensure(d64_file_t *f) {
    if (!f->open) {
        return 0;
    }
    while (f->pos > last_index(f)) {
        if (f->buf[0] == 0) {
            return 0;
        }
        if (++f->sectors > D64_MAX_SECTORS || read_sec(f->img, f->buf[0], f->buf[1], f->buf) < 0) {
            f->open = false;
            return -1;
        }
        f->pos = 2;
    }
    return 1;
}

int d64_file_peek(d64_file_t *f, uint8_t *byte, bool *last) {
    const int r = ensure(f);
    if (r <= 0) {
        return r;
    }
    *byte = f->buf[f->pos];
    *last = f->buf[0] == 0 && f->pos == f->buf[1];
    return 1;
}

int d64_file_read(d64_file_t *f, uint8_t *byte, bool *last) {
    const int r = d64_file_peek(f, byte, last);
    if (r > 0) {
        f->pos++;
    }
    return r;
}
