// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// .d64 images from the SD card for the virtual drive, see drive_card.h.

#include "drive_card.h"

#include <string.h>

#include "c64sd_lock.h"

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

void drive_card_init(drive_card_t *c, const drive_card_hooks_t *hooks, const vd_image_t *start) {
    memset(c, 0, sizeof(*c));
    c->hooks = *hooks;
    c->current = start;
    c->loaded.ctx = c;
    c->loaded.read_sector = read_sector;
}

// ---- Names ----

static char upper(char ch) { return (ch >= 'a' && ch <= 'z') ? (char)(ch - 32) : ch; }

// PETSCII to the name on the card. Shifted letters are letters; what has no
// counterpart becomes '?', which matches any character.
static char from_petscii(uint8_t b) {
    if (b >= 0xC1 && b <= 0xDA) {
        return (char)(b - 0x80);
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

// ---- Steps ----

// The end of a CD:, with the DOS status.
static int finish(drive_card_t *c, int status, const vd_image_t **img) {
    c64media_image_close(&c->file);
    if (c->state == DRIVE_CARD_SCAN_DIR) {
        c64media_dir_close(&c->dir);
    }
    c->state = DRIVE_CARD_IDLE;
    c->waiting = false;
    *img = c->current;
    return status;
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

static int image_error(drive_card_t *c, c64img_status_t s) {
    if (c->file.fres != FR_OK) {
        return file_error(c, c->file.fres);
    }
    return s == C64IMG_ERR_NOT_FOUND ? DOS_NOT_FOUND : DOS_DIR_ERROR;
}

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
        if (!resolve(c, c->path)) {
            return DOS_NOT_FOUND;
        }
        if (!c->pattern[0]) {
            c->state = DRIVE_CARD_OPEN;
            return DRIVE_CARD_BUSY;
        }
        const FRESULT r = c64media_dir_open(&c->dir, c->path[0] ? c->path : "/", false);
        if (r != FR_OK) {
            return file_error(c, r);
        }
        c->state = DRIVE_CARD_SCAN_DIR;
        return DRIVE_CARD_BUSY;
    }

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

    case DRIVE_CARD_OPEN: {
        bool folder = c->path[0] == '\0';
        if (!folder) {
            const FRESULT r = f_stat(c->path, &c->dir.info);
            if (r != FR_OK) {
                return file_error(c, r);
            }
            folder = (c->dir.info.fattrib & AM_DIR) != 0;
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
        c->image[0] = '\0';
        c->size = c->file.d64.sectors * 256u;
        c->copied = 0;
        c->state = DRIVE_CARD_COPY;
        return DRIVE_CARD_BUSY;
    }

    case DRIVE_CARD_COPY: {
        const uint32_t left = c->size - c->copied;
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
        if (c->copied < c->size) {
            return DRIVE_CARD_BUSY;
        }
        strcpy(c->image, c->path);
        c->current = &c->loaded;
        return DOS_OK;
    }

    default:
        return DOS_NOT_READY;
    }
}

int drive_card_mount(drive_card_t *c, const char *name, bool first, const vd_image_t **img) {
    if (first) {
        // A file left open by a CD: that found the card busy: opened for
        // reading only, FatFs keeps nothing for it.
        c->file.open = false;
        c->state = DRIVE_CARD_START;
        c->waiting = false;
        memset(c->path, 0, DOS_NAME_MAX);
        strncpy(c->path, name, DOS_NAME_MAX - 1);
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
        *img = c->current;
        return DOS_NOT_READY;
    }
    c->waiting = false;
    const int r = step(c);
    const int result = r == DRIVE_CARD_BUSY ? r : finish(c, r, img);
    c64sd_unlock();
    return result;
}
