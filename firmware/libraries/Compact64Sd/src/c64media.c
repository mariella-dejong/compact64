// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Folders and images on the card; see c64media.h.

#include "c64media.h"

#include <string.h>

const char *c64media_kind_name(c64media_kind_t kind) {
    static const char *const names[] = {"dir", "prg", "d64", "t64", "tap", "other"};
    return (unsigned)kind <= C64MEDIA_OTHER ? names[kind] : "other";
}

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

c64media_kind_t c64media_kind(const char *name) {
    static const struct {
        const char *ext;
        c64media_kind_t kind;
    } kinds[] = {{"prg", C64MEDIA_PRG}, {"d64", C64MEDIA_D64}, {"t64", C64MEDIA_T64}, {"tap", C64MEDIA_TAP}};
    const char *dot = strrchr(name, '.');
    if (!dot || dot == name || strlen(dot) != 4) {
        return C64MEDIA_OTHER;
    }
    for (unsigned i = 0; i < sizeof(kinds) / sizeof(kinds[0]); i++) {
        if (lower(dot[1]) == kinds[i].ext[0] && lower(dot[2]) == kinds[i].ext[1] &&
            lower(dot[3]) == kinds[i].ext[2]) {
            return kinds[i].kind;
        }
    }
    return C64MEDIA_OTHER;
}

FRESULT c64media_dir_open(c64media_dir_t *d, const char *path, bool all) {
    d->all = all;
    return f_opendir(&d->dir, path);
}

bool c64media_dir_next(c64media_dir_t *d, c64media_entry_t *e, FRESULT *res) {
    for (;;) {
        const FRESULT r = f_readdir(&d->dir, &d->info);
        if (res) {
            *res = r;
        }
        if (r != FR_OK || d->info.fname[0] == '\0') {
            return false;
        }
        if ((d->info.fattrib & (AM_HID | AM_SYS)) || d->info.fname[0] == '.') {
            continue;  // hidden, system, and the dot files other systems leave
        }
        const bool dir = (d->info.fattrib & AM_DIR) != 0;
        const c64media_kind_t kind = dir ? C64MEDIA_DIR : c64media_kind(d->info.fname);
        if (kind == C64MEDIA_OTHER && !d->all) {
            continue;
        }
        e->name = d->info.fname;
        e->kind = kind;
        e->size = dir ? 0 : (uint32_t)d->info.fsize;
        return true;
    }
}

void c64media_dir_close(c64media_dir_t *d) {
    f_closedir(&d->dir);
}

static int32_t fil_read(void *ctx, uint32_t offset, void *buf, uint32_t len) {
    c64media_image_t *img = ctx;
    UINT got = 0;
    img->fres = f_lseek(&img->fil, offset);
    if (img->fres == FR_OK) {
        img->fres = f_read(&img->fil, buf, len, &got);
    }
    return img->fres == FR_OK ? (int32_t)got : -1;
}

c64img_status_t c64media_image_open(c64media_image_t *img, const char *path) {
    memset(img, 0, sizeof(*img));
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    img->kind = c64media_kind(base);
    if (img->kind == C64MEDIA_OTHER) {
        return C64IMG_ERR_ARGS;
    }
    img->fres = f_open(&img->fil, path, FA_READ);
    if (img->fres != FR_OK) {
        return img->fres == FR_NO_FILE || img->fres == FR_NO_PATH ? C64IMG_ERR_NOT_FOUND : C64IMG_ERR_IO;
    }
    img->open = true;
    if (f_size(&img->fil) > 0x7fffffffu) {
        c64media_image_close(img);
        return C64IMG_ERR_SIZE;
    }
    img->reader.read = fil_read;
    img->reader.ctx = img;
    img->reader.size = (uint32_t)f_size(&img->fil);
    c64img_status_t s = C64IMG_ERR_ARGS;
    switch (img->kind) {
    case C64MEDIA_PRG: {
        s = c64img_prg_parse(&img->reader, &img->prg);
        // The name for the listing: up to 16 characters before the extension,
        // letters in upper case (PETSCII upper case = ASCII upper case).
        size_t n = (size_t)(strrchr(base, '.') - base);
        n = n > 16 ? 16 : n;
        for (size_t i = 0; i < n; i++) {
            const char c = base[i];
            img->prg_name[i] = (c >= 'a' && c <= 'z') ? (char)(c - 32) : c;
        }
        img->prg_name[n] = '\0';
        break;
    }
    case C64MEDIA_D64:
        s = c64img_d64_open(&img->reader, &img->d64);
        break;
    case C64MEDIA_T64:
        s = c64img_t64_open(&img->reader, &img->t64);
        break;
    case C64MEDIA_TAP:
        s = c64img_tap_open(&img->reader, &img->tap);
        break;
    default:
        break;
    }
    if (s != C64IMG_OK) {
        c64media_image_close(img);
    }
    return s;
}

c64img_status_t c64media_image_list(c64media_image_t *img, c64img_file_fn fn, void *ctx, unsigned *count) {
    if (!img->open) {
        return C64IMG_ERR_ARGS;
    }
    switch (img->kind) {
    case C64MEDIA_PRG: {
        c64img_file_t f;
        memset(&f, 0, sizeof(f));
        f.name_len = (uint8_t)strlen(img->prg_name);
        memcpy(f.name, img->prg_name, f.name_len);
        f.type = C64IMG_PRG;
        f.closed = true;
        f.size = img->prg.size;
        f.blocks = (uint16_t)((f.size + 253) / 254);
        f.load = img->prg.load;
        f.has_load = true;
        if (count) {
            *count = 1;
        }
        if (fn) {
            fn(ctx, &f);
        }
        return C64IMG_OK;
    }
    case C64MEDIA_D64:
        return c64img_d64_list(&img->d64, fn, ctx, count);
    case C64MEDIA_T64:
        return c64img_t64_list(&img->t64, fn, ctx, count);
    case C64MEDIA_TAP:
        if (count) {
            *count = 0;
        }
        return C64IMG_OK;
    default:
        return C64IMG_ERR_ARGS;
    }
}

c64img_status_t c64media_image_read(c64media_image_t *img, const c64img_file_t *file, uint8_t *buf,
                                    uint32_t cap, uint32_t *len) {
    if (!img->open || !buf) {
        return C64IMG_ERR_ARGS;
    }
    switch (img->kind) {
    case C64MEDIA_PRG:
        if (img->reader.size > cap) {
            return C64IMG_ERR_TOO_LONG;
        }
        if (fil_read(img, 0, buf, img->reader.size) != (int32_t)img->reader.size) {
            return C64IMG_ERR_IO;
        }
        *len = img->reader.size;
        return C64IMG_OK;
    case C64MEDIA_D64:
        return c64img_d64_read(&img->d64, file, buf, cap, len);
    case C64MEDIA_T64:
        return c64img_t64_read(&img->t64, file, buf, cap, len);
    default:
        return C64IMG_ERR_ARGS;
    }
}

void c64media_image_close(c64media_image_t *img) {
    if (img->open) {
        f_close(&img->fil);
        img->open = false;
    }
}

FRESULT c64media_read_file(const char *path, void *buf, uint32_t cap, uint32_t *len) {
    FIL f;
    UINT got = 0;
    *len = 0;
    FRESULT r = f_open(&f, path, FA_READ);
    if (r != FR_OK) {
        return r;
    }
    if (f_size(&f) > cap) {
        f_close(&f);
        return FR_DENIED;
    }
    r = f_read(&f, buf, (UINT)f_size(&f), &got);
    f_close(&f);
    *len = got;
    return r;
}
