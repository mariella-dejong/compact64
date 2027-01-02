// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// .d64 images from the SD card for the virtual drive, see drive_card.h.
// Core 1's part for the emulated 1541 is in drive_card_raw.c.

#include "drive_card.h"

#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"
#include "fatfs/diskio.h"

// Core 1, in the middle of the bus handshake: a copy out of RAM. The disk
// in `ctx` does not change while core 1 has it (drive.h).
static int read_sector(void *ctx, unsigned track, unsigned sector, uint8_t *buf) {
    const drive_card_t *c = ctx;
    const long o = d64_offset(track, sector);
    if (o < 0 || (uint32_t)o + 256u > c->size) {
        return -1;
    }
    memcpy(buf, &c->data[o], 256);
    return 0;
}

// Core 1, for a file that is being saved: a free sector of the copy in RAM.
static int write_sector(void *ctx, unsigned track, unsigned sector, const uint8_t *buf) {
    drive_card_t *c = ctx;
    const long o = d64_offset(track, sector);
    if (c->raw.on || o < 0 || (uint32_t)o + 256u > c->size) {
        return -1;
    }
    memcpy(&c->data[o], buf, 256);
    return 0;
}

void drive_card_init(drive_card_t *c, const drive_card_hooks_t *hooks, const vd_image_t *start) {
    memset(c, 0, sizeof(*c));
    c->hooks = *hooks;
    c->current = start;
    c->loaded.ctx = c;
    c->loaded.read_sector = read_sector;
    c->loaded.write_sector = write_sector;
    c->raw.doubt = RAW_NO_BLOCK;
}

void drive_card_insert(drive_card_t *c, const char *path) {
    while (*path == '/') {
        path++;
    }
    const int n = snprintf(c->insert, sizeof(c->insert), "/%s", path);
    if (n < 0 || (size_t)n >= sizeof(c->insert)) {
        c->insert[0] = '\0';  // no such file
    }
}

// ---- Names ----

#define PETSCII_PI 0xFFu  // for '~', as in GAMENA~1.D64

static char upper(char ch) { return (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch; }

// PETSCII to the name on the card. Shifted letters are letters; what has no
// counterpart becomes '?', which matches any character.
static char from_petscii(uint8_t b) {
    if (b >= 0xC1 && b <= 0xDA) {
        return (char)(b - 0x80);
    }
    if (b == PETSCII_PI) {
        return '~';
    }
    return b < 0x20 || b > 0x7E ? '?' : upper((char)b);
}

// Goes up one folder; the root stays the root.
static void path_up(char *path) {
    char *slash = strrchr(path, '/');
    if (slash) {
        *slash = '\0';
    }
}

static bool path_add(char *path, const char *part, size_t n) {
    const size_t len = strlen(path);
    if (len + 1 + n + 1 > DRIVE_CARD_PATH_MAX) {
        return false;
    }
    path[len] = '/';
    memcpy(&path[len + 1], part, n);
    path[len + 1 + n] = '\0';
    return true;
}

static bool is_pattern(const char *s, size_t n) {
    return memchr(s, '*', n) || memchr(s, '?', n);
}

// Works out path[] (and pattern[]) from the folder and the name. False: a
// pattern in the middle, or too long: there is no such file.
static bool resolve(drive_card_t *c, const char *name) {
    char text[DOS_NAME_MAX];
    size_t n = 0;
    while (name[n] && n < sizeof(text) - 1) {
        text[n] = from_petscii((uint8_t)name[n]);
        n++;
    }
    text[n] = '\0';
    strcpy(c->path, text[0] == '/' ? "" : c->folder);
    c->pattern[0] = '\0';
    const char *p = text;
    while (*p) {
        const size_t len = strcspn(p, "/");
        const bool last = p[len] == '\0';
        if (len == 0 || (len == 1 && p[0] == '.')) {
            // "//" and "."
        } else if ((len == 2 && p[0] == '.' && p[1] == '.') || (len == 1 && p[0] == '_')) {
            path_up(c->path);  // '_' is the left arrow
        } else if (is_pattern(p, len)) {
            if (!last) {
                return false;
            }
            memcpy(c->pattern, p, len);
            c->pattern[len] = '\0';
        } else if (!path_add(c->path, p, len)) {
            return false;
        }
        p += len + (last ? 0 : 1);
    }
    return true;
}

// What follows "$/", as a name for resolve(). SD2IEC and CMD drives put a
// colon before the pattern: "$/:G*", "$/GAMES/:G*".
static void list_name(char *name) {
    char *colon = strchr(name, ':');
    if (colon == name) {
        memmove(name, name + 1, strlen(name));
    } else if (colon) {
        *colon = '/';
    }
}

// d64_match() without regard to case; the pattern is in upper case already.
static bool name_matches(const char *pattern, const char *name) {
    for (;; pattern++, name++) {
        if (*pattern == '*') {
            return true;
        }
        if (*pattern == '\0' || *name == '\0') {
            return *pattern == *name;
        }
        if (*pattern != '?' && *pattern != upper(*name)) {
            return false;
        }
    }
}

// ---- The disks of a set ----

static bool is_digit(char ch) { return ch >= '0' && ch <= '9'; }
static bool is_letter(char ch) { return upper(ch) >= 'A' && upper(ch) <= 'Z'; }

// The letter of a side or a disk at s[i]: "SIDE B", "DISK1A", and "GAMEB" at
// the end of the name.
static bool is_side(const char *s, size_t i) {
    return upper(s[i]) >= 'A' && upper(s[i]) <= 'H' && !is_letter(s[i + 1]) &&
           (i == 0 || !is_letter(s[i - 1]) || (s[i + 1] == '.' && !strchr(&s[i + 2], '.')));
}

// The number at *s, and *s behind it.
static uint32_t number(const char **s) {
    uint32_t n = 0;
    for (; is_digit(**s); (*s)++) {
        n = n < 100000000u ? 10u * n + (uint32_t)(**s - '0') : n;
    }
    return n;
}

// False if a and b are not disks of the same set; else *order is below 0, 0 or
// above 0 as a comes before b, is the same name, or comes after it.
static bool set_order(const char *a, const char *b, int *order) {
    const char *p = a, *q = b;
    *order = 0;
    for (;;) {
        int d = 0;
        if (is_digit(*p) && is_digit(*q)) {
            const char *const p0 = p, *const q0 = q;
            const uint32_t m = number(&p), n = number(&q);
            d = m != n ? (m < n ? -1 : 1) : (int)(p - p0) - (int)(q - q0);  // 1, then 01
        } else {
            if (upper(*p) != upper(*q)) {
                if (!*p || !*q || !is_side(a, (size_t)(p - a)) || !is_side(b, (size_t)(q - b))) {
                    return false;
                }
                d = upper(*p) < upper(*q) ? -1 : 1;
            } else if (!*p) {
                return true;
            }
            p++;
            q++;
        }
        if (!*order) {
            *order = d;
        }
    }
}

static bool same_name(const char *a, const char *b) {
    while (*a && upper(*a) == upper(*b)) {
        a++;
        b++;
    }
    return *a == *b;
}

// The folder of the disk in the drive, to look for the next one. It is read
// twice: first for the disk's full name (from[]), as CD: may have had the
// short one, which f_stat() gives back as it is. And once more for each disk
// that skip() leaves out.
static FRESULT next_start(drive_card_t *c) {
    strcpy(c->path, c->wanted);
    path_up(c->path);
    c->next[0] = c->lowest[0] = '\0';
    c->others = 0;
    return c64media_dir_open(&c->dir, c->path[0] ? c->path : "/", false);
}

static void next_entry(drive_card_t *c, const char *name) {
    int order;
    if (strlen(name) >= sizeof(c->next) || !set_order(c->from, name, &order)) {
        return;
    }
    if (!order && c->current) {
        return;  // it is in the drive
    }
    if (!set_order(c->at, name, &order)) {
        return;
    }
    c->others++;
    int o;
    if (order < 0 && (!c->next[0] || (set_order(name, c->next, &o) && o < 0))) {
        strcpy(c->next, name);
    }
    if (order > 0 && (!c->lowest[0] || (set_order(name, c->lowest, &o) && o < 0))) {
        strcpy(c->lowest, name);
    }
}

// ---- The listing of a folder ----

static void put(drive_card_t *c, uint8_t b) { c->list[c->list_len++] = b; }

static void put_text(drive_card_t *c, const char *s) {
    while (*s) {
        put(c, (uint8_t)*s++);
    }
}

// A BASIC line, as in dos.c: any link, the number, the text, a 0.
static void put_line(drive_card_t *c, unsigned number) {
    put(c, 0x01);
    put(c, 0x01);
    put(c, (uint8_t)number);
    put(c, (uint8_t)(number >> 8));
}

// A name in PETSCII and quotes, at most `max` characters, padded to 16.
// from_petscii() gives the same name back, or a '?' that matches: so it works
// after CD:, also as BASIC's LIST shows it. One that is too long is shown by
// its short name, GAMENA~1.D64, as on SD2IEC, or else cut off with a '*'.
static void put_name(drive_card_t *c, const char *name, const char *alt, unsigned max, bool pad_inside) {
    const bool cut = strlen(name) > max;
    const bool star = cut && !alt[0];
    if (cut && !star) {
        name = alt;
    }
    unsigned n = 0;
    put(c, '"');
    for (; name[n] && n < max - star; n++) {
        const char ch = upper(name[n]);
        put(c, ch == '~' ? PETSCII_PI : ch < 0x20 || ch > 0x7E ? '?' : (uint8_t)ch);
    }
    if (star) {
        put(c, '*');
        n++;
    }
    if (!pad_inside) {
        put(c, '"');
    }
    for (; n < 16; n++) {
        put(c, ' ');
    }
    if (pad_inside) {
        put(c, '"');
    }
}

static void list_start(drive_card_t *c) {
    const char *slash = strrchr(c->path, '/');
    c->list_len = c->left_out = 0;
    put(c, 0x01);  // loaded at $0401
    put(c, 0x04);
    put_line(c, 0);
    put(c, 0x12);  // reverse on
    put_name(c, slash ? slash + 1 : "SD CARD", "", 16, true);
    put_text(c, " SD 2A");
    put(c, 0);
}

// `size` in bytes; a folder has the type DIR, an image PRG, as on SD2IEC.
static void list_entry(drive_card_t *c, const c64media_entry_t *e, const char *alt) {
    // The longest line has 4 + 3 + 39 + 6 bytes, the last one 4 + 16 + 3.
    if (c->list_len + 52u + 23u > DRIVE_CARD_LIST_MAX) {
        c->left_out++;
        return;
    }
    const unsigned blocks = e->kind == C64MEDIA_DIR ? 0 : (unsigned)((e->size + 253u) / 254u);
    const unsigned shown = blocks < 65535u ? blocks : 65535u;
    put_line(c, shown);
    put_text(c, shown < 10 ? "   " : shown < 100 ? "  " : shown < 1000 ? " " : "");
    put_name(c, e->name, alt, DRIVE_CARD_NAME_MAX, false);
    put_text(c, e->kind == C64MEDIA_DIR ? " DIR " : " PRG ");
    put(c, 0);
}

// Nothing can be written, so no blocks are free.
static void list_end(drive_card_t *c) {
    put_line(c, c->left_out);
    put_text(c, c->left_out ? "MORE NOT LISTED." : "BLOCKS FREE.");
    put(c, 0);
    put(c, 0);  // end of the program
    put(c, 0);
}

// ---- Steps ----

static void answer(drive_card_t *c, dos_answer_t *a) {
    c->raw.on = c->raw.on && c->current == &c->loaded;
    a->img = c->current;
    a->disk = c->image;
    a->list = c->list;
    a->list_len = c->list_len;
}

// The end of a request, with the DOS status.
static int finish(drive_card_t *c, int status, dos_answer_t *a) {
    if (c->state == DRIVE_CARD_WRITE) {
        c->same = false;  // a part of a change is on the card, nobody knows which
    }
    c64media_image_close(&c->file);
    if (c->state == DRIVE_CARD_SCAN_DIR || c->state == DRIVE_CARD_LIST ||
        c->state == DRIVE_CARD_NEXT) {
        c64media_dir_close(&c->dir);
    }
    c->state = DRIVE_CARD_IDLE;
    c->waiting = false;
    answer(c, a);
    return status;
}

// The same when somebody else has the card: nothing of FatFs is touched.
static int finish_without_card(drive_card_t *c, dos_answer_t *a) {
    c->file.open = false;
    c->same = c->same && c->state != DRIVE_CARD_WRITE;
    c->state = DRIVE_CARD_IDLE;
    c->waiting = false;
    answer(c, a);
    return DOS_NOT_READY;
}

// The status for a FatFs result. A disk error drops the card, so that the
// next CD: starts it again.
static int file_error(drive_card_t *c, FRESULT r) {
    switch (r) {
    case FR_NO_FILE:
    case FR_NO_PATH:
    case FR_INVALID_NAME:
        return DOS_NOT_FOUND;
    default:
        break;
    }
    const bool in = c->hooks.card_in(c->hooks.ctx);
    c->hooks.card_failed(c->hooks.ctx);
    return in ? DOS_READ_ERROR : DOS_NOT_READY;
}

// The end of the folder: BUSY with path[] set to the next disk, or to read it
// again, or the status.
static int next_end(drive_card_t *c, bool named) {
    c64media_dir_close(&c->dir);
    c->state = DRIVE_CARD_IDLE;
    if (named) {
        const FRESULT r = c64media_dir_open(&c->dir, c->path[0] ? c->path : "/", false);
        c->state = DRIVE_CARD_NEXT;
        return r == FR_OK ? DRIVE_CARD_BUSY : file_error(c, r);
    }
    if (c->skipped >= c->others) {  // once around
        return c->skip_status ? c->skip_status : DOS_NOT_FOUND;
    }
    const char *name = c->next[0] ? c->next : c->lowest;
    if (!name[0] || !path_add(c->path, name, strlen(name))) {
        return DOS_NOT_FOUND;
    }
    c->state = DRIVE_CARD_OPEN;
    return DRIVE_CARD_BUSY;
}

static int image_error(drive_card_t *c, c64img_status_t s) {
    if (c->file.fres != FR_OK) {
        return file_error(c, c->file.fres);
    }
    return s == C64IMG_ERR_NOT_FOUND ? DOS_NOT_FOUND : DOS_DIR_ERROR;
}

// The next disk of the set cannot be used: on to the one after it, so that one
// bad image does not keep the user from the later disks. BUSY, or `status`.
static int skip(drive_card_t *c, int status) {
    if (c->op != DOS_REQ_SWAP || (c->state != DRIVE_CARD_OPEN && c->state != DRIVE_CARD_COPY) ||
        (status != DOS_DIR_ERROR && status != DOS_READ_ERROR)) {
        return status;
    }
    if (c->hooks.log) {
        char line[DRIVE_CARD_PATH_MAX + 40];
        snprintf(line, sizeof(line), "drive swap skips status=%d disk=%s", status, c->path);
        c->hooks.log(c->hooks.ctx, line);
    }
    c64media_image_close(&c->file);
    if (c->from[0]) {
        strcpy(c->at, strrchr(c->path, '/') + 1);
        c->skipped++;
    }  // else it was wanted[], and the search begins there
    c->skip_status = status;
    c->state = DRIVE_CARD_START;  // a read error has dropped the card
    return DRIVE_CARD_BUSY;
}

// ---- Writing ----

// Opens the image's file to write into it, if that is allowed. Only for reading,
// so that FatFs never touches its directory entry.
static int image_open(drive_card_t *c) {
    if (c->current != &c->loaded) {
        return DOS_WRITE_PROTECT;
    }
    FRESULT r = f_stat(c->image, &c->dir.info);
    if (r == FR_OK && !(c->dir.info.fattrib & AM_DIR)) {
        if ((c->dir.info.fattrib & AM_RDO) || (disk_status(0) & STA_PROTECT)) {
            return DOS_WRITE_PROTECT;
        }
        r = f_open(&c->file.fil, c->image, FA_READ);
        c->file.open = r == FR_OK;
    }
    if (r == FR_NO_FILE || r == FR_NO_PATH || (r == FR_OK && (!c->file.open || f_size(&c->file.fil) != c->file_size))) {
        return DOS_ID_MISMATCH;
    }
    if (r != FR_OK) {
        return file_error(c, r);
    }
    // One byte per sector, 0 or 1 for a good one. Not if a write to the block that
    // it shares with the last sector has failed: raw_repair() writes it again.
    if (c->file_size > c->size && !(c->raw.on && c->raw.doubt == c->size / 512u)) {
        uint8_t errors[64];
        UINT got;
        r = f_lseek(&c->file.fil, c->size);
        do {
            if (r == FR_OK) {
                r = f_read(&c->file.fil, errors, sizeof(errors), &got);
            }
            if (r != FR_OK) {
                return file_error(c, r);
            }
            for (UINT i = 0; i < got; i++) {
                if (errors[i] > 1) {
                    return DOS_WRITE_PROTECT;
                }
            }
        } while (got == sizeof(errors));
    }
    return DRIVE_CARD_BUSY;
}

static int write_open(drive_card_t *c) {
    if (c->raw.on) {
        return DOS_WRITE_PROTECT;  // the disk is the emulation's
    }
    const int r = image_open(c);
    if (r != DRIVE_CARD_BUSY) {
        return r;
    }
    c->pos = 0;
    c->state = c->same && c->same_as == c->generation ? DRIVE_CARD_PLAN : DRIVE_CARD_COMPARE;
    return DRIVE_CARD_BUSY;
}

// The next sectors of the file with data[]. The free ones may differ: a file
// whose SAVE did not come to its end was there. But not those of a file or the
// directory that only a wrong BAM has as free: V would write over what a PC
// has changed there. Until disk_plan(), change.data has the sectors in use.
static int compare(drive_card_t *c) {
    const uint8_t *bam = &c->data[d64_offset(D64_DIR_TRACK, 0)];
    uint8_t *b = c->change.block[0].b;
    if (c->pos == 0) {
        const disk_image_t img = {c->data, c->size / 256u};
        (void)disk_used(&img, c->change.data);
    }
    for (const unsigned end = c->pos + DRIVE_CARD_CHUNK / 256u; c->pos < end; c->pos++) {
        if (256u * c->pos == c->size) {
            c->same = true;
            c->same_as = c->generation;
            c->state = DRIVE_CARD_PLAN;
            break;
        }
        UINT got;
        FRESULT r = f_lseek(&c->file.fil, 256u * c->pos);
        if (r == FR_OK) {
            r = f_read(&c->file.fil, b, 256, &got);
        }
        if (r != FR_OK) {
            return file_error(c, r);
        }
        unsigned track = 1, sector = c->pos;
        while (sector >= d64_sectors(track)) {
            sector -= d64_sectors(track++);
        }
        const bool used = !d64_bam_free(bam, track, sector) || d64_in_set(c->change.data, (int)c->pos);
        if (got != 256 || (used && memcmp(b, &c->data[256u * c->pos], 256))) {
            return DOS_ID_MISMATCH;
        }
    }
    return DRIVE_CARD_BUSY;
}

// FatFs finds a block of the image on the card and reads it; its number and contents
// are then in the FIL.
static int read_block(drive_card_t *c, unsigned block) {
#if FF_FS_TINY
#error "read_block() needs the sector buffer in each FIL"
#endif
    uint8_t byte;
    UINT got = 0;
    FRESULT r = f_lseek(&c->file.fil, 512u * block);
    if (r == FR_OK) {
        r = f_read(&c->file.fil, &byte, 1, &got);
    }
    return r == FR_OK && got == 1 ? DRIVE_CARD_BUSY : file_error(c, r != FR_OK ? r : FR_INT_ERR);
}

// The block that read_block() has read, with other contents for the two sectors that
// share it (NULL: as it is). `always`: also if they are the same.
static int put_block(drive_card_t *c, const uint8_t *const half[2], bool always) {
    FIL *f = &c->file.fil;
    uint8_t back[FF_MAX_SS];
    bool same = !always;
    for (unsigned i = 0; i < 2; i++) {
        if (half[i] && memcmp(&f->buf[256 * i], half[i], 256)) {
            memcpy(&f->buf[256 * i], half[i], 256);
            same = false;
        }
    }
    if (same) {
        return DRIVE_CARD_BUSY;
    }
    if (disk_write(0, f->buf, f->sect, 1) != RES_OK || disk_read(0, back, f->sect, 1) != RES_OK ||
        memcmp(back, f->buf, sizeof(back))) {
        const int status = file_error(c, FR_DISK_ERR);
        return status == DOS_READ_ERROR ? DOS_WRITE_ERROR : status;
    }
    return DRIVE_CARD_BUSY;
}

static int write_block(drive_card_t *c, unsigned block, const uint8_t *const half[2]) {
    const int r = read_block(c, block);
    return r == DRIVE_CARD_BUSY ? put_block(c, half, false) : r;
}

// The next blocks of c->change: first data[], then block[], one after the other.
static int write_change(drive_card_t *c) {
    const unsigned sectors = c->size / 256u;
    for (unsigned n = 0; n < DRIVE_CARD_WRITES;) {
        const uint8_t *half[2] = {NULL, NULL};
        unsigned block;
        if (c->pos < sectors) {
            if (!d64_in_set(c->change.data, (int)c->pos)) {
                c->pos++;
                continue;
            }
            block = c->pos / 2;
            for (; c->pos < sectors && c->pos / 2 == block; c->pos++) {
                if (d64_in_set(c->change.data, (int)c->pos)) {
                    half[c->pos % 2] = &c->data[256u * c->pos];
                }
            }
        } else if (c->pos - sectors < c->change.blocks) {
            const disk_block_t *b = &c->change.block[c->pos++ - sectors];
            const unsigned i = (unsigned)d64_index(b->track, b->sector);
            block = i / 2;
            half[i % 2] = b->b;
        } else {
            const disk_image_t img = {c->data, sectors};
            disk_apply(&img, &c->change);
            c->state = DRIVE_CARD_PLAN;
            break;
        }
        const int r = write_block(c, block, half);
        if (r != DRIVE_CARD_BUSY) {
            return r;
        }
        n++;
    }
    return DRIVE_CARD_BUSY;
}

// ---- The emulated 1541 (#408), core 0's part ----

// Of a sector and its place: these are combined with XOR, so that the hash of the
// image can follow each change. Not against an attacker.
static uint32_t sector_hash(unsigned index, const uint8_t *b) {
    uint32_t h = (index + 1u) * 0x9E3779B1u;
    for (unsigned i = 0; i < 256; i += 4) {
        uint32_t w;
        memcpy(&w, b + i, 4);
        h = (h ^ w) * 0x85EBCA6Bu;
        h ^= h >> 15;
    }
    return h;
}

// Of half a block; 0 for the one behind the last sector of an odd number.
static uint32_t half_hash(const drive_card_t *c, unsigned index, const uint8_t *b) {
    return index < c->size / 256u ? sector_hash(index, b) : 0;
}

void drive_card_raw(drive_card_t *c, bool on) { c->raw.wanted = on; }

unsigned drive_card_unsaved(const drive_card_t *c) {
    return disk_queue_any(&c->raw.queue) ? disk_queue_count(&c->raw.queue) : 0;
}

bool drive_card_busy(const drive_card_t *c) {
    return c->raw.status == DOS_OK && disk_queue_any(&c->raw.queue);
}

// An image for the emulation is in data[], and core 1 does not have it yet.
static int raw_begin(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    w->hash = 0;
    for (unsigned i = 0; i < c->size / 256u; i++) {
        w->hash ^= sector_hash(i, &c->data[256u * i]);
    }
    w->doubt = RAW_NO_BLOCK;
    w->known = true;
    w->same_as = c->generation;
    w->state = RAW_OPEN;
    c64media_image_close(&c->file);
    const int r = image_open(c);
    if (r != DRIVE_CARD_BUSY && r != DOS_WRITE_PROTECT) {
        c->current = NULL;  // as for an error in the copy
        c->image[0] = '\0';
        return r;
    }
    w->read_only = r == DOS_WRITE_PROTECT;
    return DOS_OK;
}

// put_block() for the block in doubt, with `rest` for all others. It stays in doubt
// until it is known to be on the card.
static int raw_put(drive_card_t *c, const uint8_t *const half[2], bool always) {
    drive_card_raw_t *w = &c->raw;
    uint32_t hash = w->rest;
    for (unsigned k = 0; k < 2; k++) {
        hash ^= half_hash(c, 2u * w->doubt + k, half[k] ? half[k] : &c->file.fil.buf[256 * k]);
    }
    const int r = put_block(c, half, always);
    if (r == DRIVE_CARD_BUSY) {
        w->hash = hash;
        w->doubt = RAW_NO_BLOCK;
    }
    return r;
}

// The next sector, from `b`.
static int raw_write_sector(drive_card_t *c, unsigned index, const uint8_t *b) {
    drive_card_raw_t *w = &c->raw;
    const uint8_t *half[2] = {NULL, NULL};
    half[index % 2] = b;
    // From the card, also if it is the block that was written last. If the card is
    // out, this fails, and the block is not in doubt: a PC's change to it is found.
    c->file.fil.sect = 0;
    const int r = read_block(c, index / 2);
    if (r != DRIVE_CARD_BUSY) {
        return r;
    }
    w->rest = w->hash;
    for (unsigned k = 0; k < 2; k++) {
        w->there[k] = half_hash(c, (index & ~1u) + k, &c->file.fil.buf[256 * k]);
        w->rest ^= w->there[k];
    }
    w->sent = sector_hash(index, b);
    w->doubt = (uint16_t)(index / 2);
    return raw_put(c, half, false);
}

// Where a block of the image is on the card, without reading it. f_lseek() to the
// end of a block follows the FAT from the file's first cluster to the one with that
// block, checks each step, and reads no data, as the next byte is at the start of a
// block. For that the last block counts as full: its cluster has room for it. Only
// after success is FIL.clust that cluster.
static int find_block(drive_card_t *c, unsigned block, LBA_t *at) {
    FIL *f = &c->file.fil;
    const FSIZE_t size = f->obj.objsize, end = 512u * (FSIZE_t)(block + 1u);
    FRESULT r = f_lseek(f, 0);
    if (r == FR_OK) {
        f->obj.objsize = (size + 511u) / 512u * 512u;
        r = f_lseek(f, end);
        f->obj.objsize = size;
    }
    const FATFS *fs = f->obj.fs;
    if (r != FR_OK || f_tell(f) != end || f->clust < 2 || f->clust >= fs->n_fatent) {
        return file_error(c, r != FR_OK ? r : FR_INT_ERR);
    }
    *at = fs->database + (LBA_t)fs->csize * (f->clust - 2u) + block % fs->csize;
    return DRIVE_CARD_BUSY;
}

// After a write that failed, before anything else: the block may have rubbish. Its
// sectors get what is in RAM, but for one that waits for its turn and still has
// what was there before the write, or what the write was to bring. Some cards
// cannot read such a block until it is written again: then both come from RAM.
static int raw_repair(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    FIL *f = &c->file.fil;
    const uint8_t *half[2] = {NULL, NULL};
    LBA_t at;
    const int r = find_block(c, w->doubt, &at);
    if (r != DRIVE_CARD_BUSY) {
        return r;
    }
    f->sect = at;
    const bool readable = disk_read(0, f->buf, at, 1) == RES_OK || disk_read(0, f->buf, at, 1) == RES_OK;
    if (!readable) {
        memset(f->buf, 0, sizeof(f->buf));  // what is behind the end of the file
    }
    for (unsigned k = 0; k < 2; k++) {
        const unsigned i = 2u * w->doubt + k;
        if (i >= c->size / 256u) {  // the first 256 bytes of the error table, if there is one
            half[k] = c->file_size > c->size ? &c->data[c->size] : NULL;
            continue;
        }
        const bool waits = disk_queue_has(&w->queue, i);
        const uint32_t h = half_hash(c, i, &f->buf[256 * k]);
        if (readable && waits && (h == w->there[k] || h == w->sent)) {
            continue;
        }
        uint8_t *b = c->change.block[k].b;
        if (!disk_queue_copy_now(&w->queue, i, &c->data[256u * i], b) || disk_queue_has(&w->queue, i) != waits) {
            return DRIVE_CARD_BUSY;  // being written: look again in the next step
        }
        half[k] = b;
    }
    return raw_put(c, half, !readable);
}

static int raw_compare(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    uint8_t *b = c->change.block[0].b;
    for (const unsigned end = c->pos + DRIVE_CARD_CHUNK / 256u; c->pos < end && 256u * c->pos < c->size; c->pos++) {
        if (c->pos / 2 == w->doubt) {
            continue;  // it may have anything, and may not be readable
        }
        UINT got = 0;
        FRESULT r = f_lseek(&c->file.fil, 256u * c->pos);
        if (r == FR_OK) {
            r = f_read(&c->file.fil, b, 256, &got);
        }
        if (r != FR_OK || got != 256) {
            return file_error(c, r != FR_OK ? r : FR_INT_ERR);
        }
        w->sum ^= sector_hash(c->pos, b);
    }
    if (256u * c->pos < c->size) {
        return DRIVE_CARD_BUSY;
    }
    if (w->sum != (w->doubt == RAW_NO_BLOCK ? w->hash : w->rest)) {
        return DOS_ID_MISMATCH;
    }
    w->known = true;
    w->same_as = w->generation;
    w->state = RAW_WRITE;
    return DRIVE_CARD_BUSY;
}

static int raw_step(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    if (w->state != RAW_OPEN && c->hooks.card_generation(c->hooks.ctx) != w->generation) {
        w->state = RAW_OPEN;  // the file is of a card that was taken out or started again
    }
    switch (w->state) {
    case RAW_OPEN: {
        if (c->hooks.mount(c->hooks.ctx) != FR_OK) {
            return DOS_NOT_READY;
        }
        w->generation = c->hooks.card_generation(c->hooks.ctx);
        const int r = image_open(c);
        if (r != DRIVE_CARD_BUSY) {
            return r;
        }
        c->pos = 0;
        w->sum = 0;
        w->state = w->known && w->same_as == w->generation ? RAW_WRITE : RAW_COMPARE;
        return DRIVE_CARD_BUSY;
    }

    case RAW_COMPARE:
        return raw_compare(c);

    case RAW_WRITE:
        break;
    }
    for (unsigned n = 0; n < DRIVE_CARD_SAVES; n++) {
        uint8_t *b = c->change.block[0].b;
        unsigned index;
        uint16_t stamp;
        if (c->hooks.may_write && !c->hooks.may_write(c->hooks.ctx)) {
            break;
        }
        if (w->doubt != RAW_NO_BLOCK) {
            const int r = raw_repair(c);
            if (r != DRIVE_CARD_BUSY) {
                return r;
            }
            continue;
        }
        if (!disk_queue_next(&w->queue, &index, &stamp)) {
            break;
        }
        if (!disk_queue_copy(&w->queue, index, stamp, &c->data[256u * index], b)) {
            continue;
        }
        const int r = raw_write_sector(c, index, b);
        if (r != DRIVE_CARD_BUSY) {
            return r;
        }
        disk_queue_done(&w->queue, stamp);
        w->saved++;
        w->fails = 0;
        w->refused = false;
        if (w->status != DOS_OK) {
            w->status = DOS_OK;  // and the disk can be written again
            if (c->hooks.log) {
                c->hooks.log(c->hooks.ctx, "drive 1541: the card takes the disk again");
            }
        }
    }
    return DRIVE_CARD_BUSY;
}

static void raw_log(const drive_card_t *c, const char *what, int status) {
    if (c->hooks.log) {
        char line[120];
        const int n = snprintf(line, sizeof(line), "drive 1541: %u sectors are not on the card, %s status=%d",
                               drive_card_unsaved(c), what, status);
        if (c->raw.refused && c->raw.doubt != RAW_NO_BLOCK && n > 0 && (size_t)n < sizeof(line)) {
            unsigned track = 1, sector = 2u * c->raw.doubt;
            while (sector >= d64_sectors(track)) {
                sector -= d64_sectors(track++);
            }
            snprintf(&line[n], sizeof(line) - (size_t)n, ", %u/%u and the next may be damaged", track, sector);
        }
        c->hooks.log(c->hooks.ctx, line);
    }
}

static int raw_failed(drive_card_t *c, int status) {
    drive_card_raw_t *w = &c->raw;
    const bool news = w->status != status;
    w->status = (uint8_t)status;
    w->state = RAW_OPEN;
    w->known = false;
    w->out = false;
    w->fails += w->fails < 6;
    w->failed_ms = c->hooks.now_ms(c->hooks.ctx);
    w->failed_as = c->hooks.card_generation(c->hooks.ctx);
    if (news) {
        raw_log(c, "the disk is write protected:", status);
    }
    return status;
}

// Whether to try again after a failure: with a card that may be another one at
// once, with the same one only if a second look can give something else.
static bool raw_retry(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    const uint32_t now = c->hooks.now_ms(c->hooks.ctx);
    if (!c->hooks.card_in(c->hooks.ctx)) {
        w->out = true;
        w->failed_ms = now;
        return false;
    }
    if (w->out) {
        w->fails = 0;
        return now - w->failed_ms >= DRIVE_CARD_SETTLE_MS;
    }
    if (c->hooks.card_generation(c->hooks.ctx) != w->failed_as) {
        return true;
    }
    return w->status != DOS_ID_MISMATCH && w->status != DOS_WRITE_PROTECT &&
           now - w->failed_ms >= DRIVE_CARD_RETRY_MS << (w->fails ? w->fails - 1 : 0);
}

int drive_card_save(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    if (!w->on || !disk_queue_any(&w->queue)) {
        return DOS_OK;
    }
    if (c->state != DRIVE_CARD_IDLE) {
        return DRIVE_CARD_BUSY;  // a request has the file
    }
    if (w->status != DOS_OK && w->state == RAW_OPEN && !raw_retry(c)) {
        return w->status;
    }
    if (!c64sd_lock_try()) {
        const uint32_t now = c->hooks.now_ms(c->hooks.ctx);
        if (!c->waiting) {
            c->waiting = true;
            c->since_ms = now;
        }
        if (now - c->since_ms < DRIVE_CARD_LOCK_MS) {
            return DRIVE_CARD_BUSY;
        }
        c->waiting = false;
        c->file.open = false;  // nothing of FatFs is touched
        return raw_failed(c, DOS_NOT_READY);
    }
    c->waiting = false;
    int r = raw_step(c);
    if (r != DRIVE_CARD_BUSY) {
        c64media_image_close(&c->file);
        r = raw_failed(c, r);
    }
    c64sd_unlock();
    return r == DRIVE_CARD_BUSY && !disk_queue_any(&w->queue) ? DOS_OK : r;
}

// A new request: the file is closed for it, and it waits if it is for another disk.
static void raw_request(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    w->state = RAW_OPEN;
    w->gate = w->on && c->op != DOS_REQ_LIST && c->op != DOS_REQ_WRITE && disk_queue_any(&w->queue);
    if (w->gate) {
        c->state = DRIVE_CARD_IDLE;
        w->failed_as = c->hooks.card_generation(c->hooks.ctx) - 1u;  // try at once
        w->out = false;
    }
}

// DOS_OK: the request can go on.
static int raw_gate(drive_card_t *c) {
    drive_card_raw_t *w = &c->raw;
    const int s = drive_card_save(c);
    if (s == DRIVE_CARD_BUSY) {
        return s;
    }
    w->gate = false;
    if (s != DOS_OK && !w->refused) {
        w->refused = true;
        raw_log(c, "the next request drops them:", s);
        return s;
    }
    if (s != DOS_OK) {
        raw_log(c, "given up for a new disk:", s);
    }
    c->file.open = false;
    w->state = RAW_OPEN;
    c->state = DRIVE_CARD_START;
    return DOS_OK;
}

// ---- The steps of a request ----

static int step(drive_card_t *c) {
    if (c->state != DRIVE_CARD_START && c->hooks.card_generation(c->hooks.ctx) != c->generation) {
        return DOS_NOT_READY;  // taken out, or another card, since the last step
    }
    switch (c->state) {
    case DRIVE_CARD_START: {
        if (c->hooks.mount(c->hooks.ctx) != FR_OK) {
            return DOS_NOT_READY;
        }
        const uint32_t g = c->hooks.card_generation(c->hooks.ctx);
        if (g != c->generation) {  // another card: from its root
            c->generation = g;
            c->folder[0] = '\0';
        }
        if (c->op == DOS_REQ_WRITE) {
            return write_open(c);
        }
        if (c->op == DOS_REQ_RELOAD) {
            strcpy(c->path, c->wanted);
            c->state = DRIVE_CARD_OPEN;
            return DRIVE_CARD_BUSY;
        }
        if (c->op == DOS_REQ_SWAP) {
            if (!c->wanted[0]) {
                return DOS_NOT_FOUND;  // no disk from the card yet
            }
            if (!c->current && !c->skip_status) {
                strcpy(c->path, c->wanted);
                c->state = DRIVE_CARD_OPEN;
                return DRIVE_CARD_BUSY;
            }
            const FRESULT n = next_start(c);
            if (n != FR_OK) {
                return file_error(c, n);
            }
            c->state = DRIVE_CARD_NEXT;
            return DRIVE_CARD_BUSY;
        }
        if (c->op == DOS_REQ_INSERT) {
            strcpy(c->path, c->insert);
            c->state = DRIVE_CARD_OPEN;
            return c->path[0] ? DRIVE_CARD_BUSY : DOS_NOT_FOUND;
        }
        if (!resolve(c, c->path)) {
            return DOS_NOT_FOUND;
        }
        if (!c->pattern[0] && c->op == DOS_REQ_CD) {
            c->state = DRIVE_CARD_OPEN;
            return DRIVE_CARD_BUSY;
        }
        const FRESULT r = c64media_dir_open(&c->dir, c->path[0] ? c->path : "/", false);
        if (r != FR_OK) {
            return file_error(c, r);
        }
        if (c->op == DOS_REQ_LIST) {
            list_start(c);
            c->state = DRIVE_CARD_LIST;
        } else {
            c->state = DRIVE_CARD_SCAN_DIR;
        }
        return DRIVE_CARD_BUSY;
    }

    case DRIVE_CARD_LIST:
        for (unsigned i = 0; i < DRIVE_CARD_SCAN; i++) {
            c64media_entry_t e;
            FRESULT r;
            if (!c64media_dir_next(&c->dir, &e, &r)) {
                if (r != FR_OK) {
                    return file_error(c, r);
                }
                list_end(c);
                return DOS_OK;
            }
            if ((e.kind == C64MEDIA_DIR || e.kind == C64MEDIA_D64) &&
                (!c->pattern[0] || name_matches(c->pattern, e.name))) {
                list_entry(c, &e, c->dir.info.altname);
            }
        }
        return DRIVE_CARD_BUSY;

    case DRIVE_CARD_SCAN_DIR:
        for (unsigned i = 0; i < DRIVE_CARD_SCAN; i++) {
            c64media_entry_t e;
            FRESULT r;
            if (!c64media_dir_next(&c->dir, &e, &r)) {
                return r == FR_OK ? DOS_NOT_FOUND : file_error(c, r);
            }
            if ((e.kind == C64MEDIA_DIR || e.kind == C64MEDIA_D64) && name_matches(c->pattern, e.name)) {
                if (!path_add(c->path, e.name, strlen(e.name))) {
                    return DOS_NOT_FOUND;
                }
                c64media_dir_close(&c->dir);
                c->state = DRIVE_CARD_OPEN;
                return DRIVE_CARD_BUSY;
            }
        }
        return DRIVE_CARD_BUSY;

    case DRIVE_CARD_NEXT:
        for (unsigned i = 0; i < DRIVE_CARD_SCAN; i++) {
            c64media_entry_t e;
            FRESULT r;
            if (!c64media_dir_next(&c->dir, &e, &r)) {
                if (r != FR_OK) {
                    return file_error(c, r);
                }
                return next_end(c, false);
            }
            if (e.kind != C64MEDIA_D64) {
                continue;
            }
            if (c->from[0]) {
                next_entry(c, e.name);
            } else {
                const char *own = strrchr(c->wanted, '/') + 1;
                if ((same_name(own, e.name) || same_name(own, c->dir.info.altname)) && strlen(e.name) < sizeof(c->from)) {
                    strcpy(c->from, e.name);
                    strcpy(c->at, e.name);
                    return next_end(c, true);
                }
            }
        }
        return DRIVE_CARD_BUSY;

    case DRIVE_CARD_OPEN: {
        bool folder = c->path[0] == '\0';
        if (!folder) {
            const FRESULT r = f_stat(c->path, &c->dir.info);
            if (r != FR_OK) {
                return file_error(c, r);
            }
            folder = (c->dir.info.fattrib & AM_DIR) != 0;
        }
        if (folder && c->op == DOS_REQ_INSERT) {
            return DOS_NOT_FOUND;
        }
        if (folder) {
            strcpy(c->folder, c->path);
            return DOS_OK;
        }
        if (c64media_kind(c->path) != C64MEDIA_D64) {
            return DOS_TYPE_MISMATCH;
        }
        const c64img_status_t s = c64media_image_open(&c->file, c->path);
        if (s != C64IMG_OK) {
            return image_error(c, s);
        }
        if (c->file.d64.sectors > D64_MAX_SECTORS) {
            return DOS_DIR_ERROR;
        }
        const FRESULT r = f_lseek(&c->file.fil, 0);
        if (r != FR_OK) {
            return file_error(c, r);
        }
        // From here on the old image is gone (core 1 let go of it at CD:).
        c->current = NULL;
        strcpy(c->wanted, c->path);
        c->image[0] = '\0';
        c->size = c->file.d64.sectors * 256u;
        c->file_size = (uint32_t)f_size(&c->file.fil);
        c->same = false;
        c->raw.lost += drive_card_unsaved(c);  // given up, see raw_gate()
        disk_queue_reset(&c->raw.queue);
        c->raw.on = c->raw.wanted;
        c->raw.read_only = true;
        c->raw.status = DOS_OK;
        c->raw.refused = false;
        c->raw.fails = 0;
        c->copied = 0;
        c->state = DRIVE_CARD_COPY;
        return DRIVE_CARD_BUSY;
    }

    case DRIVE_CARD_COPY: {
        // For the emulation with the error table, if there is room for it.
        const uint32_t all = c->raw.on && c->file_size <= sizeof(c->data) ? c->file_size : c->size;
        const uint32_t left = all - c->copied;
        const UINT n = left < DRIVE_CARD_CHUNK ? left : DRIVE_CARD_CHUNK;
        UINT got = 0;
        const FRESULT r = f_read(&c->file.fil, &c->data[c->copied], n, &got);
        if (r != FR_OK) {
            return file_error(c, r);
        }
        if (got != n) {
            return DOS_READ_ERROR;
        }
        c->copied += n;
        if (c->copied < all) {
            return DRIVE_CARD_BUSY;
        }
        strcpy(c->image, c->path);
        c->current = &c->loaded;
        c->same = true;
        c->same_as = c->generation;
        return c->raw.on ? raw_begin(c) : DOS_OK;
    }

    case DRIVE_CARD_COMPARE:
        return compare(c);

    case DRIVE_CARD_PLAN: {
        const disk_image_t img = {c->data, c->size / 256u};
        const int r = disk_plan(&img, c->job, &c->change);
        if (r != DISK_MORE) {
            return r;
        }
        c->pos = 0;
        c->state = DRIVE_CARD_WRITE;
        return DRIVE_CARD_BUSY;
    }

    case DRIVE_CARD_WRITE:
        if (c->hooks.may_write && !c->hooks.may_write(c->hooks.ctx)) {
            return DRIVE_CARD_BUSY;
        }
        return write_change(c);

    default:
        return DOS_NOT_READY;
    }
}

int drive_card_mount(drive_card_t *c, const dos_request_t *r, bool first, dos_answer_t *a) {
    if (first) {
        // A file left open by a request that found the card busy: opened for
        // reading only, FatFs keeps nothing for it.
        c->file.open = false;
        c->state = DRIVE_CARD_START;
        c->waiting = false;
        memset(c->path, 0, DOS_NAME_MAX);
        strcpy(c->path, r->name);
        c->op = r->op;
        c->job = r->job;
        c->from[0] = '\0';
        c->skipped = 0;
        c->skip_status = 0;
        if (r->op == DOS_REQ_LIST) {
            list_name(c->path);
        }
        raw_request(c);
    }
    if (c->raw.gate) {
        const int s = raw_gate(c);
        if (s != DOS_OK) {
            if (s != DRIVE_CARD_BUSY) {
                answer(c, a);
            }
            return s;
        }
    }
    if (!c64sd_lock_try()) {  // the other core, or a PC, has the card
        const uint32_t now = c->hooks.now_ms(c->hooks.ctx);
        if (!c->waiting) {
            c->waiting = true;
            c->since_ms = now;
        }
        if (now - c->since_ms < DRIVE_CARD_LOCK_MS) {
            return DRIVE_CARD_BUSY;
        }
        return finish_without_card(c, a);
    }
    c->waiting = false;
    const int s = skip(c, step(c));
    const int result = s == DRIVE_CARD_BUSY ? s : finish(c, s, a);
    c64sd_unlock();
    return result;
}
