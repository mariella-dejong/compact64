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

int d64_index(unsigned track, unsigned sector) {
    if (sector >= d64_sectors(track)) {
        return -1;
    }
    const unsigned t = track - 1;  // whole tracks before this one
    const unsigned before = t <= 17   ? 21 * t
                            : t <= 24 ? 357 + 19 * (t - 17)
                            : t <= 30 ? 490 + 18 * (t - 24)
                                      : 598 + 17 * (t - 30);
    return (int)(before + sector);
}

long d64_offset(unsigned track, unsigned sector) {
    const int i = d64_index(track, sector);
    return i < 0 ? -1 : 256L * i;
}

bool d64_in_set(const uint8_t *set, int index) { return (set[index / 8] >> (index % 8)) & 1u; }

void d64_add_to_set(uint8_t *set, int index) { set[index / 8] |= (uint8_t)(1u << (index % 8)); }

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

// ---- Free sectors ----

bool d64_bam_free(const uint8_t *bam, unsigned track, unsigned sector) {
    return track <= D64_TRACKS && sector < d64_sectors(track) && ((bam[4 * track + 1 + sector / 8] >> (sector % 8)) & 1u);
}

// The first free sector of the track from `sector` on, then from 0.
static bool free_on_track(const uint8_t *bam, const uint8_t *taken, unsigned track, uint8_t *sector) {
    const unsigned n = d64_sectors(track);
    for (unsigned k = 0; k < 2; k++) {
        for (unsigned s = k ? 0 : *sector; s < n; s++) {
            if (d64_bam_free(bam, track, s) && !(taken && d64_in_set(taken, d64_index(track, s)))) {
                *sector = (uint8_t)s;
                return true;
            }
        }
    }
    return false;
}

bool d64_next_free(const uint8_t *bam, const uint8_t *taken, uint8_t *track, uint8_t *sector) {
    uint8_t s = 0;
    if (*track == 0) {  // a new file: the nearest track to the directory with room
        for (unsigned d = 1; d < D64_DIR_TRACK; d++) {
            for (unsigned k = 0; k < 2; k++) {
                const unsigned t = k ? D64_DIR_TRACK + d : D64_DIR_TRACK - d;
                s = 0;
                if (free_on_track(bam, taken, t, &s)) {
                    *track = (uint8_t)t;
                    *sector = s;
                    return true;
                }
            }
        }
        return false;
    }
    const bool dir = *track == D64_DIR_TRACK;
    s = *sector;
    unsigned t = *track;
    // To the edge of the disk, then the other side of the directory, then
    // this side once more from the directory on.
    for (unsigned turns = 0; turns < 3;) {
        unsigned next = s + (dir ? 3u : 10u);
        const unsigned n = d64_sectors(t);
        if (next >= n) {
            next -= n;
            next -= next ? 1u : 0u;
        }
        uint8_t from = (uint8_t)next;
        if (free_on_track(bam, taken, t, &from)) {
            *track = (uint8_t)t;
            *sector = from;
            return true;
        }
        if (dir) {
            return false;
        }
        if (t < D64_DIR_TRACK) {
            t--;
        } else {
            t++;
        }
        if (t == 0 || t > D64_TRACKS) {
            t = t ? D64_DIR_TRACK - 1u : D64_DIR_TRACK + 1u;
            s = 0;
            turns++;
        }
    }
    return false;
}
