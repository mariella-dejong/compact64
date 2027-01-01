// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See disk_write.h.

#include "disk_write.h"

#include <string.h>

#include "dos.h"

// Bytes of a directory entry, after its place in the sector.
enum { E_TYPE = 2, E_TRACK = 3, E_SECTOR = 4, E_NAME = 5, E_SIDE_TRACK = 21, E_SIDE_SECTOR = 22, E_BLOCKS = 30 };
#define CLOSED 0x80u
#define LOCKED 0x40u

static uint8_t *sector_at(const disk_image_t *img, unsigned track, unsigned sector) {
    const int i = d64_index(track, sector);
    return i < 0 || (unsigned)i >= img->sectors ? NULL : &img->data[256 * i];
}

static unsigned blocks_of(const uint8_t *e) { return e[E_BLOCKS] | (unsigned)e[E_BLOCKS + 1] << 8; }

// ---- The BAM ----

static void bam_take(uint8_t *bam, unsigned track, unsigned sector) {
    if (d64_bam_free(bam, track, sector)) {
        bam[4 * track + 1 + sector / 8] &= (uint8_t)~(1u << (sector % 8));
        bam[4 * track]--;
    }
}

static void bam_give(uint8_t *bam, unsigned track, unsigned sector) {
    if (track >= 1 && track <= D64_TRACKS && sector < d64_sectors(track) && !d64_bam_free(bam, track, sector)) {
        bam[4 * track + 1 + sector / 8] |= (uint8_t)(1u << (sector % 8));
        bam[4 * track]++;
    }
}

// Tracks 1 to 35 with all sectors free that are not in `used`.
static void bam_make(uint8_t *bam, const uint8_t *used) {
    memset(&bam[4], 0, 4 * D64_TRACKS);
    for (unsigned t = 1; t <= D64_TRACKS; t++) {
        for (unsigned s = 0; s < d64_sectors(t); s++) {
            if (!d64_in_set(used, d64_index(t, s))) {
                bam_give(bam, t, s);
            }
        }
    }
}

// ---- The check ----

// Adds a chain to the set. False: it leaves the disk, or comes to a sector that
// is in the set already, which is also how a loop ends.
static bool add_chain(const disk_image_t *img, unsigned t, unsigned s, uint8_t *used) {
    for (;;) {
        const uint8_t *p = sector_at(img, t, s);
        if (!p || d64_in_set(used, d64_index(t, s))) {
            return false;
        }
        d64_add_to_set(used, d64_index(t, s));
        if (p[0] == 0) {
            return true;
        }
        t = p[0];
        s = p[1];
    }
}

// An entry without blocks is mostly a line of text in the directory, with any
// track and sector, so its sectors are not looked at. Only V keeps them if they
// are a good chain all the same.
static bool is_text(const uint8_t *e) { return (e[E_TYPE] & 7u) == D64_DEL || blocks_of(e) == 0; }

typedef bool (*entry_fn)(const disk_image_t *img, const uint8_t *e, uint8_t *used);

static bool add_file(const disk_image_t *img, const uint8_t *e, uint8_t *used) {
    if (is_text(e)) {
        return true;
    }
    return add_chain(img, e[E_TRACK], e[E_SECTOR], used) &&
           ((e[E_TYPE] & 7u) != D64_REL || !e[E_SIDE_TRACK] || add_chain(img, e[E_SIDE_TRACK], e[E_SIDE_SECTOR], used));
}

static bool add_text(const disk_image_t *img, const uint8_t *e, uint8_t *used) {
    uint8_t with[D64_SET_BYTES];
    memcpy(with, used, sizeof(with));
    if (is_text(e) && add_chain(img, e[E_TRACK], e[E_SECTOR], with)) {
        memcpy(used, with, sizeof(with));
    }
    return true;
}

// Calls fn for each closed file. The directory's chain is good.
static bool each_file(const disk_image_t *img, entry_fn fn, uint8_t *used) {
    const uint8_t *d = sector_at(img, D64_DIR_TRACK, 1);
    for (;;) {
        for (unsigned i = 0; i < 8; i++) {
            // A file that was not closed has no end that one could follow.
            if ((d[32 * i + E_TYPE] & CLOSED) && !fn(img, &d[32 * i], used)) {
                return false;
            }
        }
        if (d[0] == 0) {
            return true;
        }
        d = sector_at(img, d[0], d[1]);
    }
}

static bool used_sectors(const disk_image_t *img, uint8_t *used) {
    memset(used, 0, D64_SET_BYTES);
    d64_add_to_set(used, d64_index(D64_DIR_TRACK, 0));
    return add_chain(img, D64_DIR_TRACK, 1, used) && each_file(img, add_file, used);
}

bool disk_check(const disk_image_t *img) {
    uint8_t used[D64_SET_BYTES];
    if (!used_sectors(img, used)) {
        return false;
    }
    const uint8_t *bam = sector_at(img, D64_DIR_TRACK, 0);
    for (unsigned t = 1; t <= D64_TRACKS; t++) {
        unsigned n = 0;
        for (unsigned s = 0; s < d64_sectors(t); s++) {
            const bool free = d64_bam_free(bam, t, s);
            n += free;
            if (free && d64_in_set(used, d64_index(t, s))) {
                return false;
            }
        }
        if (bam[4 * t] != n) {
            return false;
        }
    }
    return true;
}

// ---- The directory ----

typedef struct {
    uint8_t track, sector;
    uint8_t *d, *e;  // the directory sector, and the entry in it
} place_t;

static bool name_is(const uint8_t *e, const char *name) {
    for (unsigned i = 0; i < 16; i++) {
        if (e[E_NAME + i] == 0xA0 || e[E_NAME + i] == 0 || !name[i]) {
            return !name[i] && (e[E_NAME + i] == 0xA0 || e[E_NAME + i] == 0);
        }
        if (e[E_NAME + i] != (uint8_t)name[i]) {
            return false;
        }
    }
    return true;
}

// The entry with this name, or with name NULL the first free one. False: none,
// and *p is the last directory sector.
static bool find(const disk_image_t *img, const char *name, place_t *p) {
    p->track = D64_DIR_TRACK;
    p->sector = 1;
    for (;;) {
        p->d = sector_at(img, p->track, p->sector);
        for (unsigned i = 0; i < 8; i++) {
            p->e = &p->d[32 * i];
            if (name ? p->e[E_TYPE] && name_is(p->e, name) : !p->e[E_TYPE]) {
                return true;
            }
        }
        if (p->d[0] == 0) {
            return false;
        }
        p->track = p->d[0];
        p->sector = p->d[1];
    }
}

// Where a new directory sector goes. False: track 18 is full.
static bool new_dir_sector(const uint8_t *bam, const place_t *last, uint8_t *t, uint8_t *s) {
    *t = D64_DIR_TRACK;
    *s = last->sector;
    return d64_next_free(bam, NULL, t, s);
}

static bool is_open(const disk_job_t *job, const uint8_t *e) {
    for (unsigned i = 0; i < job->opens; i++) {
        if (job->open[i][0] == e[E_TRACK] && job->open[i][1] == e[E_SECTOR]) {
            return true;
        }
    }
    return false;
}

// ---- The rounds ----

static uint8_t *add_block(disk_change_t *c, unsigned track, unsigned sector, const uint8_t *from) {
    disk_block_t *b = &c->block[c->blocks++];
    b->track = (uint8_t)track;
    b->sector = (uint8_t)sector;
    if (from) {
        memcpy(b->b, from, 256);
    } else {
        memset(b->b, 0, 256);
    }
    return b->b;
}

static void free_chain(const disk_image_t *img, uint8_t *bam, unsigned t, unsigned s) {
    while (t) {  // it is good, disk_check() has seen it
        const uint8_t *p = sector_at(img, t, s);
        bam_give(bam, t, s);
        t = p[0];
        s = p[1];
    }
}

static void free_file(const disk_image_t *img, uint8_t *bam, const uint8_t *e) {
    // The sectors of a file that was not closed stay taken: nobody knows
    // where it ends, and a 1541 that follows it can free those of others.
    if (!(e[E_TYPE] & CLOSED) || is_text(e)) {
        return;
    }
    free_chain(img, bam, e[E_TRACK], e[E_SECTOR]);
    if ((e[E_TYPE] & 7u) == D64_REL) {
        free_chain(img, bam, e[E_SIDE_TRACK], e[E_SIDE_SECTOR]);
    }
}

static int open_file(const disk_image_t *img, disk_job_t *job) {
    const uint8_t *bam = sector_at(img, D64_DIR_TRACK, 0);
    place_t p;
    job->target[0] = job->target[1] = 0;
    job->track = job->sector = 0;
    if (find(img, job->name, &p)) {
        const uint8_t type = p.e[E_TYPE] & 7u;
        if (job->mode == DISK_NEW) {
            return DOS_FILE_EXISTS;
        }
        if (!(p.e[E_TYPE] & CLOSED) || is_open(job, p.e)) {
            return DOS_WRITE_OPEN;
        }
        if ((type != job->type && !(job->mode == DISK_APPEND && job->type == D64_DEL)) || type == D64_DEL ||
            type == D64_REL) {
            return DOS_TYPE_MISMATCH;
        }
        if (p.e[E_TYPE] & LOCKED) {
            return DOS_WRITE_PROTECT;
        }
        if (is_text(p.e)) {
            return DOS_DIR_ERROR;
        }
        job->type = type;
        job->target[0] = p.e[E_TRACK];
        job->target[1] = p.e[E_SECTOR];
        if (job->mode == DISK_APPEND) {
            uint8_t t = p.e[E_TRACK], s = p.e[E_SECTOR];
            const uint8_t *last;
            while ((last = sector_at(img, t, s))[0]) {
                t = last[0];
                s = last[1];
            }
            job->tail_at[0] = t;
            job->tail_at[1] = s;
            memcpy(job->tail, last, 256);
            return DOS_OK;
        }
    } else if (job->mode == DISK_APPEND) {
        return DOS_NOT_FOUND;
    } else if (!find(img, NULL, &p)) {
        uint8_t t, s;
        if (!new_dir_sector(bam, &p, &t, &s)) {
            return DOS_DISK_FULL;
        }
    }
    return d64_next_free(bam, job->reserved, &job->track, &job->sector) ? DOS_OK : DOS_DISK_FULL;
}

static void fill_entry(uint8_t *e, const disk_job_t *job) {
    memset(&e[E_TYPE], 0, 30);
    e[E_TYPE] = (uint8_t)(CLOSED | job->type);
    e[E_TRACK] = job->track;
    e[E_SECTOR] = job->sector;
    memset(&e[E_NAME], 0xA0, 16);
    memcpy(&e[E_NAME], job->name, strlen(job->name));
    e[E_BLOCKS] = (uint8_t)job->blocks;
    e[E_BLOCKS + 1] = (uint8_t)(job->blocks >> 8);
}

static int close_file(const disk_image_t *img, const disk_job_t *job, disk_change_t *c) {
    place_t p;
    const bool there = find(img, job->name, &p);
    if (there && (job->mode == DISK_NEW || p.e[E_TRACK] != job->target[0] || p.e[E_SECTOR] != job->target[1])) {
        return DOS_FILE_EXISTS;  // it came while this one was open
    }
    if (!there && job->mode == DISK_APPEND) {
        return DOS_NOT_FOUND;
    }
    uint8_t *bam = add_block(c, D64_DIR_TRACK, 0, sector_at(img, D64_DIR_TRACK, 0));
    uint8_t t = job->track, s = job->sector;
    for (unsigned i = 0; i < job->blocks; i++) {
        const uint8_t *b = sector_at(img, t, s);
        if (!b || t == D64_DIR_TRACK || !d64_bam_free(bam, t, s) || (b[0] == 0) != (i + 1 == job->blocks)) {
            return DOS_DIR_ERROR;
        }
        bam_take(bam, t, s);
        d64_add_to_set(c->data, d64_index(t, s));
        t = b[0];
        s = b[1];
    }
    if (job->mode == DISK_APPEND) {
        memcpy(add_block(c, job->tail_at[0], job->tail_at[1], NULL), job->tail, 256);
        uint8_t *e = add_block(c, p.track, p.sector, p.d) + (p.e - p.d);
        const unsigned n = blocks_of(e) + job->blocks;
        e[E_BLOCKS] = (uint8_t)n;
        e[E_BLOCKS + 1] = (uint8_t)(n >> 8);
        return DISK_MORE;
    }
    if (there) {
        fill_entry(add_block(c, p.track, p.sector, p.d) + (p.e - p.d), job);
        free_file(img, add_block(c, D64_DIR_TRACK, 0, bam), p.e);
        return DISK_MORE;
    }
    if (find(img, NULL, &p)) {
        fill_entry(add_block(c, p.track, p.sector, p.d) + (p.e - p.d), job);
        return DISK_MORE;
    }
    // A new directory sector with the entry, and then the link to it.
    if (!new_dir_sector(bam, &p, &t, &s)) {
        return DOS_DISK_FULL;
    }
    bam_take(bam, t, s);
    uint8_t *d = add_block(c, t, s, NULL);
    d[1] = 0xFF;
    fill_entry(d, job);
    d = add_block(c, p.track, p.sector, p.d);
    d[0] = t;
    d[1] = s;
    return DISK_MORE;
}

// Whether the entry's name matches one of the patterns.
static bool matches(const uint8_t *e, const char *patterns) {
    char name[17], one[17];
    unsigned n = 0;
    while (n < 16 && e[E_NAME + n] != 0xA0 && e[E_NAME + n]) {
        name[n] = (char)e[E_NAME + n];
        n++;
    }
    name[n] = '\0';
    while (*patterns) {
        const size_t len = strcspn(patterns, ",");
        const size_t k = len < 16 ? len : 16;
        memcpy(one, patterns, k);
        one[k] = '\0';
        if (k && d64_match(one, name)) {
            return true;
        }
        patterns += len + (patterns[len] ? 1 : 0);
    }
    return false;
}

// One directory sector per round: the entries go first, then their sectors are free.
static int scratch(const disk_image_t *img, disk_job_t *job, disk_change_t *c) {
    unsigned t = D64_DIR_TRACK, s = 1;
    do {
        const uint8_t *d = sector_at(img, t, s);
        unsigned n = 0;
        for (unsigned i = 0; i < 8; i++) {
            const uint8_t *e = &d[32 * i];
            if (!e[E_TYPE] || (e[E_TYPE] & LOCKED) || is_open(job, e) || !matches(e, job->text)) {
                continue;
            }
            if (!n++) {
                add_block(c, t, s, d);
                add_block(c, D64_DIR_TRACK, 0, sector_at(img, D64_DIR_TRACK, 0));
            }
            c->block[0].b[32 * i + E_TYPE] = 0;
            free_file(img, c->block[1].b, e);
        }
        if (n) {
            job->scratched = (uint16_t)(job->scratched + n);
            return DISK_MORE;
        }
        t = d[0];
        s = d[1];
    } while (t);
    return DOS_SCRATCHED;
}

static int rename_file(const disk_image_t *img, const disk_job_t *job, disk_change_t *c) {
    place_t p;
    if (find(img, job->name, &p)) {
        return DOS_FILE_EXISTS;
    }
    if (!find(img, job->text, &p)) {
        return DOS_NOT_FOUND;
    }
    if (is_open(job, p.e)) {
        return DOS_WRITE_OPEN;
    }
    uint8_t *e = add_block(c, p.track, p.sector, p.d) + (p.e - p.d);
    memset(&e[E_NAME], 0xA0, 16);
    memcpy(&e[E_NAME], job->name, strlen(job->name));
    return DISK_MORE;
}

// Files that were not closed go, then the BAM is made from the files that there are.
static int validate(const disk_image_t *img, disk_change_t *c) {
    const uint8_t *bam = sector_at(img, D64_DIR_TRACK, 0);
    if (!memcmp(&bam[0xAD], "GEOS", 4)) {
        return DOS_WRITE_PROTECT;  // GEOS has files whose sectors only GEOS can find
    }
    uint8_t used[D64_SET_BYTES];
    if (!used_sectors(img, used)) {
        return DOS_DIR_ERROR;
    }
    (void)each_file(img, add_text, used);
    unsigned t = D64_DIR_TRACK, s = 1;
    do {
        const uint8_t *d = sector_at(img, t, s);
        for (unsigned i = 0; i < 8; i++) {
            if (d[32 * i + E_TYPE] && !(d[32 * i + E_TYPE] & CLOSED)) {
                if (!c->blocks) {
                    add_block(c, t, s, d);
                }
                c->block[0].b[32 * i + E_TYPE] = 0;
            }
        }
        if (c->blocks) {
            return DISK_MORE;
        }
        t = d[0];
        s = d[1];
    } while (t);
    uint8_t *b = add_block(c, D64_DIR_TRACK, 0, bam);
    bam_make(b, used);
    return memcmp(b, bam, 256) ? DISK_MORE : DOS_OK;
}

// An empty directory, then the BAM. The other sectors keep what they have.
static int format_disk(const disk_image_t *img, const disk_job_t *job, disk_change_t *c) {
    const uint8_t *old = sector_at(img, D64_DIR_TRACK, 0);
    add_block(c, D64_DIR_TRACK, 1, NULL)[1] = 0xFF;
    uint8_t *bam = add_block(c, D64_DIR_TRACK, 0, NULL);
    uint8_t used[D64_SET_BYTES] = {0};
    d64_add_to_set(used, d64_index(D64_DIR_TRACK, 0));
    d64_add_to_set(used, d64_index(D64_DIR_TRACK, 1));
    bam_make(bam, used);
    bam[0] = D64_DIR_TRACK;
    bam[1] = 1;
    bam[2] = 'A';
    memset(&bam[0x90], 0xA0, 27);
    memcpy(&bam[0x90], job->name, strlen(job->name));
    memcpy(&bam[0xA2], job->has_id ? (const uint8_t *)job->id : &old[0xA2], 2);
    bam[0xA5] = '2';
    bam[0xA6] = 'A';
    return DISK_MORE;
}

int disk_plan(const disk_image_t *img, disk_job_t *job, disk_change_t *c) {
    memset(c->data, 0, sizeof(c->data));
    c->blocks = 0;
    const unsigned round = job->round;
    job->round = round < 255 ? (uint8_t)(round + 1) : 255;
    if (round && job->op != DISK_SCRATCH && job->op != DISK_VALIDATE) {
        return DOS_OK;  // they have one round
    }
    if (job->op != DISK_VALIDATE && job->op != DISK_FORMAT && !disk_check(img)) {
        return DOS_DIR_ERROR;
    }
    switch (job->op) {
    case DISK_OPEN:
        return open_file(img, job);
    case DISK_CLOSE:
        return close_file(img, job, c);
    case DISK_SCRATCH:
        return scratch(img, job, c);
    case DISK_RENAME:
        return rename_file(img, job, c);
    case DISK_VALIDATE:
        return validate(img, c);
    case DISK_FORMAT:
        return format_disk(img, job, c);
    }
    return DOS_SYNTAX;
}

void disk_apply(const disk_image_t *img, const disk_change_t *c) {
    for (unsigned i = 0; i < c->blocks; i++) {
        memcpy(sector_at(img, c->block[i].track, c->block[i].sector), c->block[i].b, 256);
    }
}
