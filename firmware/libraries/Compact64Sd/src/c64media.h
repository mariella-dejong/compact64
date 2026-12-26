// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The card as the selection UI (#97) and the virtual drive (#99) see it
// (#96): folders and images, and an image as a list of files. On top of
// FatFs (fatfs/ff.h, mounted by the caller) and the parsers of c64img.h.
//
// Kinds go by the extension, in any case: .prg, .d64, .t64, .tap. Opening
// an image checks its content too, so a renamed or damaged file is an
// error, with the reason from c64img_status_t.

#ifndef C64MEDIA_H
#define C64MEDIA_H

#include <stdbool.h>
#include <stdint.h>

#include "c64img.h"
#include "fatfs/ff.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    C64MEDIA_DIR = 0,
    C64MEDIA_PRG,
    C64MEDIA_D64,
    C64MEDIA_T64,
    C64MEDIA_TAP,
    C64MEDIA_OTHER,
} c64media_kind_t;

// "dir", "prg", "d64", "t64", "tap", "other".
const char *c64media_kind_name(c64media_kind_t kind);

// The kind of a file by its name's extension.
c64media_kind_t c64media_kind(const char *name);

typedef struct {
    DIR dir;
    FILINFO info;
    bool all;  // also list files of other kinds
} c64media_dir_t;

typedef struct {
    const char *name;  // UTF-8, valid until the next c64media_dir_next()
    c64media_kind_t kind;
    uint32_t size;
} c64media_entry_t;

// Lists a folder: subfolders and images, without hidden and system
// entries, and without files of other kinds unless all is true. In the
// order of the directory (sorting is the UI's).
FRESULT c64media_dir_open(c64media_dir_t *d, const char *path, bool all);
// False at the end, or on an error (then *res, if not NULL, is not FR_OK).
bool c64media_dir_next(c64media_dir_t *d, c64media_entry_t *e, FRESULT *res);
void c64media_dir_close(c64media_dir_t *d);

typedef struct {
    FIL fil;
    FRESULT fres;           // the file system's result of the last access
    c64img_reader_t reader;
    c64media_kind_t kind;
    char prg_name[17];      // .prg: the file name as the entry's name
    c64img_prg_t prg;
    c64img_d64_t d64;
    c64img_t64_t t64;
    c64img_tap_t tap;
    bool open;
} c64media_image_t;

// Opens and checks an image. C64IMG_ERR_IO with img->fres for a file
// system error, C64IMG_ERR_ARGS for a folder or an unknown kind.
c64img_status_t c64media_image_open(c64media_image_t *img, const char *path);

// The files of an image: a .prg is one file named after it; a .tap has no
// files (it plays as a whole, #101).
c64img_status_t c64media_image_list(c64media_image_t *img, c64img_file_fn fn, void *ctx, unsigned *count);

// Reads a file of an image as a .prg (load address first). For a .prg the
// file is the whole image.
c64img_status_t c64media_image_read(c64media_image_t *img, const c64img_file_t *file, uint8_t *buf,
                                    uint32_t cap, uint32_t *len);

void c64media_image_close(c64media_image_t *img);

// Reads a whole small file, for example the settings (c64set.h). FR_DENIED
// if it is larger than cap.
FRESULT c64media_read_file(const char *path, void *buf, uint32_t cap, uint32_t *len);

#ifdef __cplusplus
}
#endif

#endif
