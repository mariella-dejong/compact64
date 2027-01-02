// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of `firmware write` (firmware/supervisor/firmware_write.c, #343):
// images on a FAT RAM disk, written over SWD into the model of an RP2350
// (tools/swd/test/target.c) with the program's own code in its RAM.

#include <c64fwtag.h>
#include <c64versions.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64sd_disk.h"
#include "c64sd_lock.h"
#include "firmware_write.h"
#include "flash.h"
#include "target.h"

static int failures, checks;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __func__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

#define SIZE 85004u
#define TAG_AT (3u * SWF_SECTOR - 10u)  // across two sectors

// ---- The controller ----

static target_t t;
uint32_t *const model_ram = t.ram;
static uint8_t flash[SWF_FLASH_SIZE];
static bool started;
static const uint32_t program[8] = {1, 2, 3, 4, 5, 6, 7, 8};

const volatile uint32_t *hw_flash(uint32_t addr) { return (const volatile uint32_t *)(const void *)&flash[addr]; }
bool hw_flash_start(void) { return true; }
void hw_flash_erase(uint32_t addr) { memset(&flash[addr], 0xFF, SWF_SECTOR); }
void hw_flash_program(uint32_t addr, const uint32_t *data) { memcpy(&flash[addr], data, SWF_SECTOR); }
void hw_flash_program_word(uint32_t addr, uint32_t value) { memcpy(&flash[addr], &value, 4); }

static void core0(void) {
    if (!started) {
        started = true;
        (void)flash_setup();
    }
    flash_step();
}

// ---- The supervisor around it ----

static struct {
    fw_service_t service;
    unsigned starts, restarts, card_failures;
    fw_unit_t unit;
    int start_steps;     // of fw_step() until the service start is there, -1: never
    unsigned reads;      // mounts, one per read
    unsigned fail_from;  // from this one on: no card; 0: never
    char log[2000];
} b;
static fw_t w;
static uint32_t now;

static FRESULT mount(void *ctx) {
    (void)ctx;
    b.reads++;
    return b.fail_from && b.reads >= b.fail_from ? FR_NOT_READY : FR_OK;
}
static void card_failed(void *ctx) {
    (void)ctx;
    b.card_failures++;
}
static void keepalive(void *ctx) { (void)ctx; }
static void start_service(void *ctx, fw_unit_t unit) {
    (void)ctx;
    b.starts++;
    b.unit = unit;
    b.service = FW_SERVICE_WAIT;
}
static fw_service_t service(void *ctx) {
    (void)ctx;
    return b.service;
}
static void restart(void *ctx) {
    (void)ctx;
    b.restarts++;
    b.service = FW_SERVICE_GONE;
    t.present = false;
}
static void log_line(void *ctx, const char *line) {
    (void)ctx;
    strncat(b.log, line, sizeof(b.log) - strlen(b.log) - 2);
    strcat(b.log, "\n");
}

static void setup(void) {
    CHECK(t.violations == 0, "%u violations, first: %s", t.violations, t.first_violation);
    memset(&b, 0, sizeof(b));
    memset(&t, 0, sizeof(t));
    memset(flash, 0x5A, sizeof(flash));
    t.restart_ms = 5;
    t.program = core0;
    b.service = FW_SERVICE_GONE;
    b.start_steps = 3;
    fw_config_t cfg = {.program = program, .program_words = 8, .mount = mount, .card_failed = card_failed,
                       .keepalive = keepalive, .start_service = start_service, .service = service,
                       .restart = restart, .log = log_line, .lock_ms = 200};
    for (unsigned i = 0; i < FW_UNITS; i++) {
        target_pins(&t, &cfg.pins[i]);
    }
    fw_init(&w, &cfg);
}

static void step(void) {
    now += 10;
    if (b.service == FW_SERVICE_WAIT && b.start_steps >= 0 && b.start_steps-- == 0) {
        b.service = FW_SERVICE_READY;
        t.present = true;
        started = false;
        target_reset(&t);
    }
    fw_step(&w, now);
}

static bool finish(void) {
    for (unsigned i = 0; i < 3000 && fw_busy(&w); i++) {
        step();
    }
    return !fw_busy(&w);
}

// ---- The card ----

static uint8_t *disk;
#define DISK_BLOCKS 16384u
static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    (void)ctx;
    memcpy(buf, disk + 512u * lba, 512u * count);
    return true;
}
static bool rd_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    (void)ctx;
    memcpy(disk + 512u * lba, buf, 512u * count);
    return true;
}
static uint32_t rd_blocks(void *ctx) {
    (void)ctx;
    return DISK_BLOCKS;
}

static FATFS fs;
static uint8_t image[SIZE];

static void put(const char *path, const void *data, uint32_t len) {
    FIL f;
    UINT n;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_write(&f, data, len, &n) != FR_OK || n != len ||
        f_close(&f) != FR_OK) {
        printf("cannot write %s\n", path);
        exit(EXIT_FAILURE);
    }
}

static void put_tagged_at(const char *path, const char *tag, uint32_t at) {
    static uint8_t copy[SIZE];
    memcpy(copy, image, SIZE);
    memset(copy + at, 0, C64FWTAG_MAX);
    memcpy(copy + at, tag, strlen(tag));
    put(path, copy, SIZE);
}
static void put_tagged(const char *path, const char *tag) {
    put_tagged_at(path, tag, TAG_AT);
}

#define V(major, minor) C64FWTAG_STR(major) "." C64FWTAG_STR(minor) ";"
#define U1401_OLD C64FWTAG_START "u1401:" V(U1401_VERSION_MAJOR, U1401_VERSION_MINOR)  // as before #386
#define CIA_OLD(unit) C64FWTAG_START unit ":" V(CIA_VERSION_MAJOR, CIA_VERSION_MINOR)
#define BOARD_300 "board,300000000L;"
#define U1401_TAG U1401_OLD BOARD_300
#define CIA_TAG(unit) CIA_OLD(unit) BOARD_300

static void make_card(void) {
    static BYTE work[FF_MAX_SS * 8];
    static c64sd_blockdev_t dev;
    disk = calloc(DISK_BLOCKS, 512);
    dev = (c64sd_blockdev_t){NULL, NULL, rd_read, rd_write, rd_blocks, false};
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    if (f_mkfs("", &opt, work, sizeof(work)) != FR_OK || f_mount(&fs, "", 1) != FR_OK) {
        printf("cannot make the RAM disk\n");
        exit(EXIT_FAILURE);
    }
    srand(343);
    for (unsigned i = 0; i < SIZE; i++) {
        image[i] = (uint8_t)(rand() >> 7);
    }
    const uint32_t head[2] = {0x20082000u, 0x10000147u}, block = 0xFFFFDED3u;
    memcpy(image, head, 8);
    memcpy(image + 0x124, &block, 4);
    f_mkdir("/firmware");
    f_mkdir("/bad");
    put_tagged("/firmware/u1401.bin", U1401_TAG);
    put_tagged("/firmware/cia1.bin", CIA_TAG("cia1"));
    put_tagged("/firmware/cia2.bin", CIA_TAG("cia2"));
    put("/bad/notag.bin", image, SIZE);
    put_tagged("/bad/old.bin", C64FWTAG_START "u1401:0.1;" BOARD_300);
    put_tagged("/bad/newer.bin", C64FWTAG_START "u1401:0.99;" BOARD_300);
    put_tagged("/bad/major.bin", C64FWTAG_START "u1401:9.99;" BOARD_300);
    put_tagged("/bad/cut.bin", C64FWTAG_START "u1401:0.99");
    // What it was built for (#386).
    put_tagged("/bad/u_bench.bin", U1401_OLD "bench,300000000L;");
    put_tagged("/bad/u_none.bin", U1401_OLD);
    put_tagged("/bad/u_150.bin", U1401_OLD "board,150000000L;");
    put_tagged("/bad/c_old.bin", C64FWTAG_START "cia1:0.1;");
    put_tagged("/bad/c_none.bin", CIA_OLD("cia1"));
    put_tagged("/bad/c_cut.bin", CIA_OLD("cia1") "board,300000000L");
    put_tagged("/bad/c_bench.bin", CIA_OLD("cia1") "bench,300000000L;");
    put_tagged("/bad/c_150.bin", CIA_OLD("cia1") "board,150000000L;");
    put_tagged("/bad/c_299.bin", CIA_OLD("cia1") "board,299999999L;");
    put_tagged("/bad/c_330.bin", CIA_OLD("cia1") "board,330000000;");
    put("/bad/short.bin", image, 4000);
    image[0x124] ^= 1;
    put_tagged("/bad/noblock.bin", U1401_TAG);
    image[0x124] ^= 1;
    image[7] = 0x20;
    put_tagged("/bad/ram.bin", U1401_TAG);
    image[7] = 0x10;
}

static bool in_flash(const char *path) {
    static uint8_t file[SIZE];
    FIL f;
    UINT n = 0;
    return f_open(&f, path, FA_READ) == FR_OK && f_read(&f, file, SIZE, &n) == FR_OK && f_close(&f) == FR_OK &&
           n == SIZE && !memcmp(flash, file, SIZE);
}

static bool blank(uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (flash[i] != 0xFF) {
            return false;
        }
    }
    return true;
}

// ---- Tests ----

static void test_write(void) {
    for (unsigned i = 0; i < FW_UNITS; i++) {
        setup();
        char path[40];
        snprintf(path, sizeof(path), "/firmware/%s.bin", fw_unit_name((fw_unit_t)i));
        CHECK(fw_begin(&w, (fw_unit_t)i, i == 1 ? path : "", now), "begin: %s", w.result);
        CHECK(b.starts == 1 && b.unit == (fw_unit_t)i && flash[0] == 0x5A, "the service start first");
        CHECK(!fw_begin(&w, (fw_unit_t)i, "", now) && b.starts == 1, "one at a time");
        CHECK(finish() && b.restarts == 1, "finishes, then one restart: %s", w.result);
        CHECK(!strncmp(w.result, "done, 85004 bytes", 17) && w.written == SIZE, "%s", w.result);
        CHECK(in_flash(path) && !t.host_drives, "%s is in the flash", path);
    }
}

// Board and clock (#386): refused before anything is switched off or erased.
static void test_target(void) {
    static const struct {
        const char *path, *why;  // NULL: accepted
        fw_unit_t unit;
    } c[] = {{"/bad/u_bench.bin", "this is a bench build", FW_U1401},
             {"/bad/u_none.bin", "this firmware does not say", FW_U1401},
             {"/bad/u_150.bin", "this firmware was built for 150 MHz, u1401 needs at least 300", FW_U1401},
             {"/bad/c_old.bin", "version 0.1 does", FW_CIA1},
             {"/bad/c_none.bin", "this firmware does not say", FW_CIA1},
             {"/bad/c_cut.bin", "this firmware does not say", FW_CIA1},
             {"/bad/c_bench.bin", "this is a bench build", FW_CIA1},
             {"/bad/c_150.bin", "this firmware was built for 150 MHz, cia1 needs at least 300", FW_CIA1},
             {"/bad/c_299.bin", "this firmware was built for 299 MHz", FW_CIA1},
             {"/bad/c_330.bin", NULL, FW_CIA1}};
    for (unsigned i = 0; i < sizeof(c) / sizeof(c[0]); i++) {
        setup();
        const bool begun = fw_begin(&w, c[i].unit, c[i].path, now);
        if (c[i].why) {
            CHECK(!begun && !strncmp(w.result, c[i].why, strlen(c[i].why)), "%s: %s", c[i].path, w.result);
            CHECK(b.starts == 0 && !fw_busy(&w) && flash[0] == 0x5A, "%s: nothing was started", c[i].path);
        } else {
            CHECK(begun && finish() && in_flash(c[i].path), "%s: %s", c[i].path, w.result);
        }
    }
    // The tag at every place around the border of two reads, and at the end
    // of the file: found whole, never as one without the board.
    for (uint32_t at = 2 * SWF_SECTOR - C64FWTAG_MAX - 2; at <= 2 * SWF_SECTOR + 2; at++) {
        setup();
        put_tagged_at("/bad/border.bin", CIA_TAG("cia1"), at);
        CHECK(fw_begin(&w, FW_CIA1, "/bad/border.bin", now), "tag at %u: %s", (unsigned)at, w.result);
        setup();
        put_tagged_at("/bad/border.bin", CIA_OLD("cia1") "bench,300000000L;", at);
        CHECK(!fw_begin(&w, FW_CIA1, "/bad/border.bin", now) && strstr(w.result, "bench"), "tag at %u: %s",
              (unsigned)at, w.result);
    }
    setup();
    put_tagged_at("/bad/border.bin", CIA_TAG("cia1"), SIZE - C64FWTAG_MAX);
    CHECK(fw_begin(&w, FW_CIA1, "/bad/border.bin", now), "tag at the end: %s", w.result);
}

// The other core has the card.
static atomic_int holding;  // 1: it has the lock, 2: let go
static void *hold_card(void *arg) {
    CHECK(c64sd_lock_wait(1000), "the lock is free");
    holding = 1;
    while (holding != 2) {
    }
    c64sd_unlock();
    return arg;
}

static void test_refused(void) {
    static const struct {
        const char *path, *why;
    } bad[] = {{"/bad/none.bin", "no such file"},      {"/none/x.bin", "no such file"},
               {"/bad/notag.bin", "no Compact 64"},    {"/bad/cut.bin", "no Compact 64"},
               {"/bad/old.bin", "version 0.1 does"},   {"/bad/major.bin", "version 9.99 does"},
               {"/bad/short.bin", "the file has 4000"}, {"/bad/noblock.bin", "no RP2350 image"},
               {"/bad/ram.bin", "no RP2350 image"},    {"/firmware/cia1.bin", "this firmware is for cia1, not u1401"}};
    setup();
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        CHECK(!fw_begin(&w, FW_U1401, bad[i].path, now) && !strncmp(w.result, bad[i].why, strlen(bad[i].why)),
              "%s: %s", bad[i].path, w.result);
    }
    CHECK(!fw_begin(&w, FW_CIA1, "/firmware/cia2.bin", now), "cia2 is not cia1");
    char longp[400];
    memset(longp, 'x', sizeof(longp));
    longp[399] = 0;
    CHECK(!fw_begin(&w, FW_U1401, longp, now) && !strcmp(w.result, "the path is too long"), "%s", w.result);
    pthread_t other;
    pthread_create(&other, NULL, hold_card, NULL);
    while (holding != 1) {
    }
    CHECK(!fw_begin(&w, FW_U1401, "", now) && !strcmp(w.result, "the SD card is busy"), "%s", w.result);
    holding = 2;
    pthread_join(other, NULL);
    b.fail_from = b.reads + 1;
    CHECK(!fw_begin(&w, FW_U1401, "", now) && b.card_failures == 1, "no card: %s", w.result);
    CHECK(b.starts == 0 && !fw_busy(&w), "nothing was started");
    b.fail_from = 0;
    CHECK(fw_begin(&w, FW_U1401, "/bad/newer.bin", now), "a newer minor version is fine: %s", w.result);
    fw_unit_t u;
    CHECK(fw_parse_unit("cia2 x", 4, &u) && u == FW_CIA2 && !fw_parse_unit("cia", 3, &u) && !fw_parse_unit("u14011", 6, &u),
          "the names");
}

static void test_broken_off(void) {
    // No service start.
    setup();
    b.start_steps = -1;
    CHECK(fw_begin(&w, FW_U1401, "", now) && finish() && b.restarts == 1 && strstr(w.result, "too long"), "%s", w.result);
    setup();
    CHECK(fw_begin(&w, FW_U1401, "", now), "begin");
    b.service = FW_SERVICE_GONE;
    CHECK(finish() && b.restarts == 0 && strstr(w.result, "nothing written") && flash[0] == 0x5A, "%s", w.result);
    // Nobody answers on SWD.
    setup();
    CHECK(fw_begin(&w, FW_U1401, "", now), "begin");
    b.service = FW_SERVICE_READY;
    CHECK(finish() && b.restarts == 1 && strstr(w.result, "SWD error (no answer), nothing written"), "%s", w.result);
    // `restart` in the middle: the request stands, but has not run yet.
    setup();
    CHECK(fw_begin(&w, FW_U1401, "", now), "begin");
    while (fw_busy(&w) && w.written < SWF_SECTOR) {
        step();
    }
    b.service = FW_SERVICE_WAIT;
    b.start_steps = -1;
    step();
    CHECK(!fw_busy(&w) && b.restarts == 0 && strstr(w.result, "stopped by another start"), "%s", w.result);
    // The card is pulled, a rail fails, or another start is asked for, at
    // every sector: a chip that does not start, and a repeat that works.
    for (unsigned what = 0; what < 2; what++) {
        for (unsigned at = 1; at < 21; at += what ? 1 : 4) {
            setup();
            CHECK(fw_begin(&w, FW_CIA2, "", now), "begin");
            if (what == 0) {
                b.fail_from = b.reads + at;
            } else {
                while (fw_busy(&w) && w.written < at * SWF_SECTOR) {
                    step();
                }
                b.service = FW_SERVICE_GONE;
                t.present = false;
            }
            CHECK(finish() && b.restarts == (what ? 0 : 1) && strstr(w.result, "write again"), "%s", w.result);
            CHECK(blank(SWF_SECTOR) && !t.host_drives, "case %u, %u: does not start, pins released", what, at);
            b.fail_from = 0;
            b.start_steps = 2;
            CHECK(fw_begin(&w, FW_CIA2, "", now) && finish() && in_flash("/firmware/cia2.bin"), "repeat: %s", w.result);
        }
    }
}

// A real image: "u1401=u1401.ino.bin".
static void test_real(const char *arg) {
    static uint8_t data[SWF_FLASH_SIZE];
    fw_unit_t unit;
    const size_t len = strcspn(arg, "=");
    FILE *f = arg[len] && fw_parse_unit(arg, len, &unit) ? fopen(arg + len + 1, "rb") : NULL;
    CHECK(f, "%s: unit=file", arg);
    if (!f) {
        return;
    }
    const uint32_t n = (uint32_t)fread(data, 1, sizeof(data), f);
    fclose(f);
    put("/firmware/real.bin", data, n);
    setup();
    CHECK(fw_begin(&w, unit, "/firmware/real.bin", now) && finish(), "%s: %s", arg, w.result);
    CHECK(!strncmp(w.result, "done", 4) && !memcmp(flash, data, n), "%s: %s", arg, w.result);
    CHECK(!fw_begin(&w, (fw_unit_t)((unit + 1) % FW_UNITS), "/firmware/real.bin", now), "%s: for another one", arg);
    printf("%s", b.log);
}

int main(int argc, char **argv) {
    make_card();
    test_write();
    test_refused();
    test_target();
    test_broken_off();
    for (int i = 1; i < argc; i++) {
        test_real(argv[i]);
    }
    setup();
    printf("firmware_write: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
