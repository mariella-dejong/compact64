// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the SD card driver (c64sd_card.c) against a card model
// (card_model.h), and of FatFs with the folder and image model
// (c64media.c) and the settings file, on FAT12, FAT16, FAT32 and exFAT
// volumes that the test formats itself, on a RAM disk and on the card model.

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "c64media.h"
#include "c64sd_card.h"
#include "c64sd_disk.h"
#include "c64sd_lock.h"
#include "c64set.h"
#include "card_model.h"
#include "check.h"
#include "fatfs/ff.h"
#include "images.h"

// ---- RAM disk -------------------------------------------------------------------

typedef struct {
    uint8_t *mem;
    uint32_t blocks;
    unsigned fail_reads;  // fail this many next reads
} ramdisk_t;

static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    ramdisk_t *d = ctx;
    if (d->fail_reads) {
        d->fail_reads--;
        return false;
    }
    if (lba + count > d->blocks) {
        return false;
    }
    memcpy(buf, d->mem + 512u * lba, 512u * count);
    return true;
}

static bool rd_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    ramdisk_t *d = ctx;
    if (lba + count > d->blocks) {
        return false;
    }
    memcpy(d->mem + 512u * lba, buf, 512u * count);
    return true;
}

static uint32_t rd_blocks(void *ctx) {
    return ((ramdisk_t *)ctx)->blocks;
}

// ---- Driver against the card model -------------------------------------------------

static void test_crc(void) {
    const uint8_t cmd0[5] = {0x40, 0, 0, 0, 0};
    const uint8_t cmd8[5] = {0x48, 0, 0, 0x01, 0xaa};
    CHECK_EQ((c64sd_crc7(cmd0, 5) << 1) | 1, 0x95);  // the well-known CRC bytes of CMD0 and CMD8
    CHECK_EQ((c64sd_crc7(cmd8, 5) << 1) | 1, 0x87);
    CHECK_EQ(c64sd_crc16((const uint8_t *)"123456789", 9), 0x31c3);  // CRC-16/XMODEM check value
    uint8_t ff[512];
    memset(ff, 0xff, sizeof(ff));
    CHECK_EQ(c64sd_crc16(ff, 512), 0x7fa1);  // the CRC of an erased block, from the SD specification
}

static void test_init(model_kind_t kind, uint32_t blocks, c64sd_type_t want) {
    card_model_t m;
    c64sd_bus_t bus;
    c64sd_card_t card;
    model_init(&m, &bus, kind, blocks);
    CHECK_EQ(c64sd_init(&card, &bus, C64SD_FAST_HZ), C64SD_OK);
    CHECK_EQ(card.type, want);
    CHECK_EQ(card.blocks, blocks);
    CHECK_EQ(card.clock_hz, 25000000);
    CHECK_EQ(m.violations, 0);
    if (m.violations) {
        printf("  model: %s\n", m.first_violation);
    }
    CHECK(m.crc_on);
    // Single and multiple blocks, and back.
    uint8_t out[512 * 9], in[512 * 9];
    fill(out, sizeof(out), kind);
    CHECK_EQ(c64sd_write(&card, 100, out, 9), C64SD_OK);
    CHECK(!memcmp(m.mem + 512 * 100, out, sizeof(out)));
    memset(in, 0, sizeof(in));
    CHECK_EQ(c64sd_read(&card, 100, in, 9), C64SD_OK);
    CHECK(!memcmp(in, out, sizeof(in)));
    CHECK_EQ(c64sd_read(&card, 104, in, 1), C64SD_OK);
    CHECK(!memcmp(in, out + 4 * 512, 512));
    // The last block, and past it.
    CHECK_EQ(c64sd_read(&card, blocks - 1, in, 1), C64SD_OK);
    CHECK_EQ(c64sd_read(&card, blocks - 1, in, 2), C64SD_ERR_RANGE);
    CHECK_EQ(c64sd_read(&card, blocks, in, 1), C64SD_ERR_RANGE);
    // A multi-block read that ends at the last block: a card that read
    // ahead answers CMD12 with OUT_OF_RANGE after a few data bytes, and
    // the blocks are still good (SD specification 4.3.3).
    m.read_ahead = true;
    CHECK_EQ(c64sd_write(&card, blocks - 3, out, 3), C64SD_OK);
    memset(in, 0, sizeof(in));
    CHECK_EQ(c64sd_read(&card, blocks - 3, in, 3), C64SD_OK);
    CHECK(!memcmp(in, out, 3 * 512));
    CHECK_EQ(c64sd_read(&card, 100, in, 9), C64SD_OK);
    CHECK(!memcmp(in, out, sizeof(in)));
    m.read_ahead = false;
    // A block with a bad CRC is read again; twice bad is an error.
    m.corrupt_reads = 1;
    CHECK_EQ(c64sd_read(&card, 100, in, 9), C64SD_OK);
    CHECK(!memcmp(in, out, sizeof(in)));
    CHECK_EQ(card.crc_errors, 1);
    m.corrupt_reads = 1;
    CHECK_EQ(c64sd_read(&card, 101, in, 1), C64SD_OK);
    m.corrupt_reads = 2;
    CHECK_EQ(c64sd_read(&card, 101, in, 1), C64SD_ERR_CRC);
    m.corrupt_reads = 0;
    m.error_token = true;
    CHECK_EQ(c64sd_read(&card, 101, in, 1), C64SD_ERR_DATA);
    m.error_token = false;
    // Multi-block writes: one CMD25 for 9 blocks; one block alone is a CMD24.
    const unsigned c24 = m.cmd24, c25 = m.cmd25;
    fill(out, sizeof(out), kind + 7);
    CHECK_EQ(c64sd_write(&card, 200, out, 9), C64SD_OK);
    CHECK_EQ(m.cmd25, c25 + 1);
    CHECK_EQ(m.cmd24, c24);
    CHECK(!memcmp(m.mem + 512 * 200, out, sizeof(out)));
    CHECK_EQ(c64sd_write(&card, 300, out, 1), C64SD_OK);
    CHECK_EQ(m.cmd24, c24 + 1);
    // A block the card rejects (CRC) is written again on its own, and the
    // rest goes on with a new CMD25.
    fill(out, sizeof(out), kind + 9);
    m.corrupt_writes = 1;
    m.blocks_written = 0;
    CHECK_EQ(c64sd_write(&card, 400, out, 9), C64SD_OK);
    CHECK(!memcmp(m.mem + 512 * 400, out, sizeof(out)));
    CHECK_EQ(m.blocks_written, 9);
    CHECK_EQ(m.cmd25, c25 + 3);  // before and after the rejected block
    // Rejected twice: an error. A write error: an error.
    m.corrupt_writes = 2;
    CHECK_EQ(c64sd_write(&card, 400, out, 3), C64SD_ERR_CRC);
    m.corrupt_writes = 0;
    m.write_error = true;
    CHECK_EQ(c64sd_write(&card, 400, out, 3), C64SD_ERR_DATA);
    CHECK_EQ(c64sd_write(&card, 400, out, 1), C64SD_ERR_DATA);
    m.write_error = false;
    // The end of the card.
    CHECK_EQ(c64sd_write(&card, blocks - 2, out, 2), C64SD_OK);
    CHECK_EQ(c64sd_write(&card, blocks - 2, out, 3), C64SD_ERR_RANGE);
    CHECK(!memcmp(m.mem + 512 * (blocks - 2), out, 1024));
    // Everything still reads back after the errors.
    CHECK_EQ(c64sd_read(&card, 200, in, 9), C64SD_OK);
    fill(out, sizeof(out), kind + 7);
    CHECK(!memcmp(in, out, sizeof(in)));
    // A card that stays busy after a write.
    m.stuck_busy = true;
    CHECK_EQ(c64sd_write(&card, 5, out, 1), C64SD_ERR_TIMEOUT);
    m.stuck_busy = false;
    // Removed: nothing works until it is initialised again.
    c64sd_eject(&card);
    CHECK_EQ(c64sd_read(&card, 0, in, 1), C64SD_ERR_NOT_READY);
    CHECK_EQ(m.violations, 0);
    free(m.mem);
}

static void test_init_faults(void) {
    card_model_t m;
    c64sd_bus_t bus;
    c64sd_card_t card;
    model_init(&m, &bus, MODEL_NONE, 1024);
    CHECK_EQ(c64sd_init(&card, &bus, C64SD_FAST_HZ), C64SD_ERR_NO_CARD);
    free(m.mem);
    model_init(&m, &bus, MODEL_MMC, 1024);
    CHECK_EQ(c64sd_init(&card, &bus, C64SD_FAST_HZ), C64SD_ERR_UNSUPPORTED);
    free(m.mem);
    model_init(&m, &bus, MODEL_SDHC, 1024 * 16);
    m.never_ready = true;
    CHECK_EQ(c64sd_init(&card, &bus, C64SD_FAST_HZ), C64SD_ERR_TIMEOUT);
    CHECK(m.ns >= 1000000000ull);  // it tried for 1 s
    CHECK_EQ(c64sd_read(&card, 0, NULL, 1), C64SD_ERR_NOT_READY);
    free(m.mem);
    // A slower clock when asked for.
    model_init(&m, &bus, MODEL_SDHC, 1024 * 16);
    CHECK_EQ(c64sd_init(&card, &bus, 10000000), C64SD_OK);
    CHECK_EQ(card.clock_hz, 9375000);
    free(m.mem);
}

// ---- FatFs, the media model and the settings -----------------------------------------

typedef struct {
    char names[32][64];
    c64media_kind_t kinds[32];
    unsigned n;
} dirlist_t;

static void list_dir(const char *path, bool all, dirlist_t *l) {
    c64media_dir_t d;
    c64media_entry_t e;
    FRESULT res;
    l->n = 0;
    CHECK_EQ(c64media_dir_open(&d, path, all), FR_OK);
    while (c64media_dir_next(&d, &e, &res)) {
        if (l->n < 32) {
            snprintf(l->names[l->n], sizeof(l->names[0]), "%s", e.name);
            l->kinds[l->n++] = e.kind;
        }
    }
    CHECK_EQ(res, FR_OK);
    c64media_dir_close(&d);
}

static int has(const dirlist_t *l, const char *name, c64media_kind_t kind) {
    for (unsigned i = 0; i < l->n; i++) {
        if (!strcmp(l->names[i], name)) {
            return l->kinds[i] == kind;
        }
    }
    return 0;
}

static void put(const char *path, const void *data, uint32_t len) {
    FIL f;
    UINT n;
    CHECK_EQ(f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
    CHECK_EQ(f_write(&f, data, len, &n), FR_OK);
    CHECK_EQ(n, len);
    CHECK_EQ(f_close(&f), FR_OK);
}

typedef struct {
    c64img_file_t files[16];
    unsigned n;
} files_t;

static bool add_file(void *ctx, const c64img_file_t *f) {
    files_t *l = ctx;
    if (l->n < 16) {
        l->files[l->n++] = *f;
    }
    return true;
}

// Fills a mounted volume with images and checks what the model makes of it.
static void exercise_volume(const char *label) {
    static uint8_t buf[70000];
    uint32_t len, size;
    CHECK_EQ(f_mkdir("/Games"), FR_OK);
    CHECK_EQ(f_mkdir("/Games/A folder with a long name, spaces & UTF-8 \xc3\xa9"), FR_OK);

    // A 64 KB .prg (the largest there is: load address 0, 65534 bytes after it).
    uint8_t *big = make_prg(0x0000, 65534, 3, &size);
    put("/Games/Biggest program possible.PRG", big, size);
    // A .d64 with a few files.
    d64b_t b;
    d64b_init(&b, 35, 0);
    uint8_t data[5000];
    fill(data, sizeof(data), 8);
    data[0] = 0x01;
    data[1] = 0x08;
    d64b_add(&b, "INTRO", 0x82, data, 5000);
    d64b_add(&b, "PART 2", 0x82, data, 300);
    put("/Games/A folder with a long name, spaces & UTF-8 \xc3\xa9/Disk one (side A).d64", b.data, b.size);
    // A .t64, a .tap, other files, a hidden file, and a file named .d64
    // that is not one.
    const t64_entry_t te[] = {{"TAPE PRG", 0x0801, 2000, 0, 0}};
    uint8_t *t64 = make_t64(te, 1, 2, &size);
    put("/tape.T64", t64, size);
    const uint8_t pulses[] = {0x30, 0x30, 0x42, 0x56};
    uint8_t *tap = make_tap(1, pulses, sizeof(pulses), sizeof(pulses), &size);
    put("/turbo.tap", tap, size);
    put("/readme.txt", "hello", 5);
    put("/fake.d64", "not a disk", 10);
    put("/._mac.d64", "resource fork", 13);
    put("/.hidden.prg", "\x01\x08\x00", 3);

    dirlist_t l;
    list_dir("/", false, &l);
    CHECK(has(&l, "Games", C64MEDIA_DIR));
    CHECK(has(&l, "tape.T64", C64MEDIA_T64));
    CHECK(has(&l, "turbo.tap", C64MEDIA_TAP));
    CHECK(has(&l, "fake.d64", C64MEDIA_D64));
    CHECK(!has(&l, "readme.txt", C64MEDIA_OTHER));
    CHECK_EQ(l.n, 4);  // not readme.txt, ._mac.d64, .hidden.prg
    list_dir("/", true, &l);
    CHECK(has(&l, "readme.txt", C64MEDIA_OTHER));
    CHECK_EQ(l.n, 5);
    list_dir("/Games", false, &l);
    CHECK_EQ(l.n, 2);
    CHECK(has(&l, "Biggest program possible.PRG", C64MEDIA_PRG));
    CHECK(has(&l, "A folder with a long name, spaces & UTF-8 \xc3\xa9", C64MEDIA_DIR));

    static c64media_image_t img;
    files_t fl;
    // The .prg: one file, named after it.
    CHECK_EQ(c64media_image_open(&img, "/Games/Biggest program possible.PRG"), C64IMG_OK);
    fl.n = 0;
    CHECK_EQ(c64media_image_list(&img, add_file, &fl, NULL), C64IMG_OK);
    CHECK_EQ(fl.n, 1);
    CHECK_EQ(fl.files[0].name_len, 16);
    CHECK(!memcmp(fl.files[0].name, "BIGGEST PROGRAM ", 16));
    CHECK_EQ(fl.files[0].load, 0);
    CHECK_EQ(c64media_image_read(&img, &fl.files[0], buf, sizeof(buf), &len), C64IMG_OK);
    CHECK_EQ(len, 65536);
    CHECK(!memcmp(buf, big, 65536));
    c64media_image_close(&img);
    // The .d64 in the folder with the long name.
    CHECK_EQ(c64media_image_open(&img, "/Games/A folder with a long name, spaces & UTF-8 \xc3\xa9/Disk one (side A).d64"),
             C64IMG_OK);
    fl.n = 0;
    CHECK_EQ(c64media_image_list(&img, add_file, &fl, NULL), C64IMG_OK);
    CHECK_EQ(fl.n, 2);
    CHECK_EQ(fl.files[0].size, 5000);
    CHECK_EQ(fl.files[0].load, 0x0801);
    CHECK_EQ(c64media_image_read(&img, &fl.files[0], buf, sizeof(buf), &len), C64IMG_OK);
    CHECK_EQ(len, 5000);
    CHECK(!memcmp(buf, data, 5000));
    c64media_image_close(&img);
    // The .t64.
    CHECK_EQ(c64media_image_open(&img, "/TAPE.t64"), C64IMG_OK);  // names are case-insensitive
    fl.n = 0;
    CHECK_EQ(c64media_image_list(&img, add_file, &fl, NULL), C64IMG_OK);
    CHECK_EQ(fl.n, 1);
    CHECK_EQ(c64media_image_read(&img, &fl.files[0], buf, sizeof(buf), &len), C64IMG_OK);
    CHECK_EQ(len, 2002);
    c64media_image_close(&img);
    // The .tap: no files; its pulses stream.
    CHECK_EQ(c64media_image_open(&img, "/turbo.tap"), C64IMG_OK);
    unsigned count = 9;
    CHECK_EQ(c64media_image_list(&img, NULL, NULL, &count), C64IMG_OK);
    CHECK_EQ(count, 0);
    c64img_tap_stream_t s;
    c64img_tap_stream(&img.tap, &s);
    CHECK_EQ(c64img_tap_next(&s), 0x30 * 8);
    c64media_image_close(&img);
    // Errors.
    CHECK_EQ(c64media_image_open(&img, "/fake.d64"), C64IMG_ERR_SIZE);
    CHECK_EQ(c64media_image_open(&img, "/missing.d64"), C64IMG_ERR_NOT_FOUND);
    CHECK_EQ(c64media_image_open(&img, "/nofolder/x.prg"), C64IMG_ERR_NOT_FOUND);
    CHECK_EQ(c64media_image_open(&img, "/readme.txt"), C64IMG_ERR_ARGS);

    // The settings: no file is PAL; then NTSC from the file.
    char text[C64SET_MAX_SIZE];
    c64set_video_source_t src;
    CHECK_EQ(c64media_read_file(C64SET_PATH, text, sizeof(text), &len), FR_NO_FILE);
    CHECK_EQ(c64set_video(NULL, 0, &src), C64SET_PAL);
    CHECK_EQ(src, C64SET_VIDEO_DEFAULT);
    put("/Compact64.INI", "# test\r\nvideo = NTSC\r\n", 22);
    CHECK_EQ(c64media_read_file(C64SET_PATH, text, sizeof(text), &len), FR_OK);
    CHECK_EQ(c64set_video(text, len, &src), C64SET_NTSC);
    CHECK_EQ(src, C64SET_VIDEO_SET);
    // A file too large to be settings.
    static char large[C64SET_MAX_SIZE + 1];
    memset(large, '#', sizeof(large));
    put(C64SET_PATH, large, sizeof(large));
    CHECK_EQ(c64media_read_file(C64SET_PATH, text, sizeof(text), &len), FR_DENIED);

    printf("%s: volume filled and checked\n", label);
    free(big);
    free(b.data);
    free(t64);
    free(tap);
}

static void test_ramdisk(BYTE fmt, uint32_t blocks, BYTE want_type, const char *label) {
    static BYTE work[FF_MAX_SS * 8];
    ramdisk_t rd = {calloc(blocks, 512), blocks, 0};
    c64sd_blockdev_t dev = {&rd, NULL, rd_read, rd_write, rd_blocks, false};
    FATFS fs;
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {fmt, 0, 0, 0, 0};
    CHECK_EQ(f_mkfs("", &opt, work, sizeof(work)), FR_OK);
    CHECK_EQ(f_mount(&fs, "", 1), FR_OK);
    CHECK_EQ(fs.fs_type, want_type);
    exercise_volume(label);
    CHECK_EQ(f_unmount(""), FR_OK);
    // Mount it again from the disk and read a file back.
    CHECK_EQ(f_mount(&fs, "", 1), FR_OK);
    dirlist_t l;
    list_dir("/Games", false, &l);
    CHECK_EQ(l.n, 2);
    // A read error shows up as an error, not as data.
    static c64media_image_t img;
    rd.fail_reads = 1000;
    CHECK(c64media_image_open(&img, "/tape.T64") != C64IMG_OK);
    rd.fail_reads = 0;
    CHECK_EQ(f_unmount(""), FR_OK);
    // No card.
    c64sd_disk_attach(NULL);
    CHECK_EQ(f_mount(&fs, "", 1), FR_NOT_READY);
    // FatFs keeps fs registered after a failed mount: unregister it before fs goes away.
    CHECK_EQ(f_unmount(""), FR_OK);
    free(rd.mem);
}

// ---- The SD card lock (c64sd_lock.h) ----------------------------------------------
// Two threads stand in for the two cores. The tests are built with
// C64SD_LOCK_TIMEOUT_MS 50.

#define LOCK_FILE_SIZE 20000u

typedef struct {
    const char *path;
    uint8_t seed;
    unsigned rounds, bad, timeouts;
} reader_t;

static void pattern(uint8_t *p, size_t n, uint8_t seed) {
    for (size_t i = 0; i < n; i++) {
        p[i] = (uint8_t)(seed + i * 7u + (i >> 9));
    }
}

static void *reader(void *arg) {
    reader_t *r = arg;
    static _Thread_local uint8_t want[LOCK_FILE_SIZE], got[LOCK_FILE_SIZE];
    pattern(want, sizeof(want), r->seed);
    for (unsigned i = 0; i < r->rounds; i++) {
        FIL f;
        UINT n = 0;
        FRESULT res = f_open(&f, r->path, FA_READ);
        if (res == FR_OK) {
            // Odd sizes, so that reads go through the file's sector buffer.
            for (UINT at = 0; res == FR_OK && at < sizeof(got); at += n) {
                UINT step = sizeof(got) - at < 777u ? sizeof(got) - at : 777u;
                res = f_read(&f, got + at, step, &n);
                if (n == 0) {
                    break;
                }
            }
            if (f_close(&f) != FR_OK) {
                r->bad++;
            }
        }
        if (res == FR_TIMEOUT) {
            r->timeouts++;
        } else if (res != FR_OK || memcmp(want, got, sizeof(got))) {
            r->bad++;
        }
        // And the directory, which goes through the volume's window.
        FILINFO fi;
        if (f_stat(r->path, &fi) != FR_OK || fi.fsize != LOCK_FILE_SIZE) {
            r->bad++;
        }
    }
    return NULL;
}

static volatile int holder_state;  // 1: holds the lock, 2: may let go

static void *holder(void *arg) {
    (void)arg;
    c64sd_lock();
    holder_state = 1;
    while (holder_state != 2) {
        const struct timespec t = {0, 1000000};
        nanosleep(&t, NULL);
    }
    c64sd_unlock();
    return NULL;
}

static double ms_since(const struct timespec *t0) {
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (double)(t.tv_sec - t0->tv_sec) * 1e3 + (double)(t.tv_nsec - t0->tv_nsec) / 1e6;
}

static void test_lock(void) {
    static BYTE work[FF_MAX_SS * 8];
    const uint32_t blocks = 64 * 2048;
    ramdisk_t rd = {calloc(blocks, 512), blocks, 0};
    c64sd_blockdev_t dev = {&rd, NULL, rd_read, rd_write, rd_blocks, false};
    FATFS fs;
    // Mounting is not covered by FatFs's own locking: hold the lock.
    c64sd_lock();
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT32, 0, 0, 0, 0};
    CHECK_EQ(f_mkfs("", &opt, work, sizeof(work)), FR_OK);
    CHECK_EQ(f_mount(&fs, "", 1), FR_OK);
    // Recursive: FatFs takes it again inside.
    static uint8_t data[LOCK_FILE_SIZE];
    const char *names[2] = {"/first file with a long name.prg", "/second.d64"};
    for (unsigned i = 0; i < 2; i++) {
        FIL f;
        UINT n;
        pattern(data, sizeof(data), (uint8_t)(i * 100u + 1u));
        CHECK_EQ(f_open(&f, names[i], FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
        CHECK_EQ(f_write(&f, data, sizeof(data), &n), FR_OK);
        CHECK_EQ(n, sizeof(data));
        CHECK_EQ(f_close(&f), FR_OK);
    }
    c64sd_unlock();
    // Two "cores" reading through one FatFs volume at the same time.
    reader_t r[2] = {{names[0], 1, 300, 0, 0}, {names[1], 101, 300, 0, 0}};
    pthread_t t[2];
    for (unsigned i = 0; i < 2; i++) {
        CHECK_EQ(pthread_create(&t[i], NULL, reader, &r[i]), 0);
    }
    for (unsigned i = 0; i < 2; i++) {
        pthread_join(t[i], NULL);
        CHECK_EQ(r[i].bad, 0);
        CHECK_EQ(r[i].timeouts, 0);
    }
    // The other "core" holds the lock: a try fails at once, and a FatFs
    // call gives up after C64SD_LOCK_TIMEOUT_MS with FR_TIMEOUT.
    pthread_t h;
    holder_state = 0;
    CHECK_EQ(pthread_create(&h, NULL, holder, NULL), 0);
    while (holder_state != 1) {
        const struct timespec ts = {0, 1000000};
        nanosleep(&ts, NULL);
    }
    CHECK(!c64sd_lock_try());
    struct timespec t0;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    FIL f;
    CHECK_EQ(f_open(&f, names[0], FA_READ), FR_TIMEOUT);
    const double waited = ms_since(&t0);
    CHECK(waited >= C64SD_LOCK_TIMEOUT_MS - 1 && waited < C64SD_LOCK_TIMEOUT_MS + 500);
    CHECK(!c64sd_lock_wait(10));
    holder_state = 2;
    pthread_join(h, NULL);
    // Free again.
    CHECK(c64sd_lock_try());
    CHECK(c64sd_lock_try());
    c64sd_unlock();
    c64sd_unlock();
    CHECK_EQ(f_open(&f, names[0], FA_READ), FR_OK);
    CHECK_EQ(f_close(&f), FR_OK);
    c64sd_lock();
    CHECK_EQ(f_unmount(""), FR_OK);
    c64sd_disk_attach(NULL);
    c64sd_unlock();
    printf("SD card lock: 2 x %u reads from two threads, try, timeout after %.0f ms\n", r[0].rounds, waited);
    free(rd.mem);
}

// The whole stack: FatFs on the driver on the card model.
static void test_card_volume(void) {
    static BYTE work[FF_MAX_SS * 8];
    card_model_t m;
    c64sd_bus_t bus;
    c64sd_card_t card;
    c64sd_blockdev_t dev;
    FATFS fs;
    model_init(&m, &bus, MODEL_SDHC, 128 * 1024);  // 64 MB
    CHECK_EQ(c64sd_init(&card, &bus, C64SD_FAST_HZ), C64SD_OK);
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT32, 0, 0, 0, 0};
    CHECK_EQ(f_mkfs("", &opt, work, sizeof(work)), FR_OK);
    CHECK_EQ(f_mount(&fs, "", 1), FR_OK);
    CHECK_EQ(fs.fs_type, FS_FAT32);
    exercise_volume("FAT32 on the card model");
    // How long the bus takes for a 64 KB file at 25 MHz (bus time only).
    static c64media_image_t img;
    static uint8_t buf[70000];
    c64img_file_t f;
    uint32_t len;
    memset(&f, 0, sizeof(f));
    const uint64_t t0 = m.ns;
    CHECK_EQ(c64media_image_open(&img, "/Games/Biggest program possible.PRG"), C64IMG_OK);
    CHECK_EQ(c64media_image_read(&img, &f, buf, sizeof(buf), &len), C64IMG_OK);
    c64media_image_close(&img);
    const double ms = (double)(m.ns - t0) / 1e6;
    printf("64 KB .prg through FatFs and the driver: %.1f ms of bus time at 25 MHz\n", ms);
    CHECK(ms < 100.0);
    CHECK_EQ(m.violations, 0);
    CHECK_EQ(f_unmount(""), FR_OK);
    c64sd_disk_attach(NULL);
    free(m.mem);
}

int main(void) {
    test_crc();
    test_init(MODEL_SDHC, 1024 * 64, C64SD_SDHC);
    test_init(MODEL_SDSC_V2, 512 * 64, C64SD_SDSC_V2);
    test_init(MODEL_SDSC_V1, 512 * 32, C64SD_SDSC_V1);
    test_init_faults();
    test_ramdisk(FM_FAT, 2 * 2048, FS_FAT12, "FAT12 (2 MB)");
    test_ramdisk(FM_FAT, 64 * 2048, FS_FAT16, "FAT16 (64 MB)");
    test_ramdisk(FM_FAT32, 64 * 2048, FS_FAT32, "FAT32 (64 MB)");
    test_ramdisk(FM_EXFAT, 64 * 2048, FS_EXFAT, "exFAT (64 MB)");
    test_card_volume();
    test_lock();
    return check_report("test_fat");
}
