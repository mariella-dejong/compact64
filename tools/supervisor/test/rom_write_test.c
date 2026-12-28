// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of `roms write` (#52): the supervisor's side
// (firmware/supervisor/rom_write.c with u1401_load.c) against U1401's real
// side (Compact64Load and firmware/u1401/store.c), over a fake I2C link, with
// the files on a FAT RAM disk. The EEPROM is a function here; its library
// has its own test (tools/romstore/test), and the service start is tested in
// startup_test.c.

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <c64link.h>

#include "c64load.h"
#include "c64sd_disk.h"
#include "c64sd_lock.h"
#include "rom_write.h"
#include "store.h"

static int checks, failures;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// ---- The board ---------------------------------------------------------------------

static uint32_t now;
static uint8_t c64_ram[65536], stage[65536];
static c64load_t load;
static u1401_store_t store;
static rw_t w;

static struct {
    rw_service_t service;
    uint32_t start_ms, t_start;  // the service start takes this long
    unsigned starts, restarts, stores, transfers, card_failures;
    unsigned fail_from, fail_to; // these transfers fail
    int corrupt;                 // this transfer arrives with a wrong byte
    bool dead;                   // U1401's main loop hangs
    bool no_card;
    uint32_t store_ms;           // how long the EEPROM takes
    uint32_t t_store;
    uint8_t store_result;
    bool unchanged;
    uint8_t eeprom[RW_SIZE], present;
    char log[2048];
} b;

static uint8_t peek(void *ctx, uint16_t a) {
    (void)ctx;
    return c64_ram[a];
}

static void poke(void *ctx, uint16_t a, uint8_t v) {
    (void)ctx;
    c64_ram[a] = v;
}

static uint8_t do_store(uint8_t present, uint32_t crc32, bool *unchanged) {
    const uint8_t *const images = c64load_take(&load, RW_SIZE, crc32);
    if (!images) {
        return LINK_STORE_E_STAGE;
    }
    b.stores++;
    // A BEGIN meanwhile must not change the images.
    const uint8_t begin[7] = {C64LOAD_CMD_BEGIN, 9, 0, 0, 0, 1, 0};
    const uint32_t refused = load.stats.refused;
    c64load_block(&load, C64LOAD_REG_CMD, begin, sizeof(begin), now);
    CHECK(load.stats.refused == refused + 1 && load.state == C64LOAD_COMPLETE, "a BEGIN is refused meanwhile");
    CHECK(c64load_take(&load, RW_SIZE, crc32) == NULL, "taken twice");
    if (b.store_result == 0) {
        memcpy(b.eeprom, images, RW_SIZE);
        b.present = present;
    }
    *unchanged = b.unchanged;
    c64load_release(&load);
    CHECK(load.state == C64LOAD_IDLE, "the session ends");
    return b.store_result;
}

static void u1401_loop(void) {
    if (b.dead) {
        return;
    }
    if (store.asked && store.seq != store.done) {
        if (!b.t_store) {
            b.t_store = now;
        }
        if (now - b.t_store < b.store_ms) {
            return;
        }
        b.t_store = 0;
    }
    c64load_poll(&load, now);
    u1401_store_poll(&store, do_store);
}

static bool transfer_fails(void) {
    b.transfers++;
    return b.transfers >= b.fail_from && b.transfers <= b.fail_to;
}

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    CHECK(addr == LINK_ADDR_U1401, "address 0x%02x", addr);
    CHECK(b.service == RW_SERVICE_READY, "a write without U1401 in service");
    now += (uint32_t)(len / 40);
    if (transfer_fails()) {
        return -1;
    }
    uint8_t copy[LINK_BLOCK_MAX + 1];
    CHECK(len <= sizeof(copy), "a block of %u bytes", (unsigned)len);
    memcpy(copy, buf, len);
    if ((int)b.transfers == b.corrupt) {
        copy[len / 2] ^= 0x04;
    }
    if (copy[0] < LINK_REG_ROMS) {
        c64load_block(&load, copy[0], copy + 1, len - 1, now);
    } else if (copy[0] == LINK_REG_STORE) {
        (void)u1401_store_write(&store, copy + 1, len - 1);
    } else {
        CHECK(false, "a write to 0x%02x", copy[0]);
    }
    return 0;
}

static int link_write_read(void *ctx, uint8_t addr, const uint8_t *out, size_t outlen, uint8_t *in, size_t inlen) {
    (void)ctx;
    (void)addr;
    CHECK(outlen == 1, "a read of one register");
    if (transfer_fails()) {
        return -1;
    }
    for (size_t i = 0; i < inlen; i++) {
        in[i] = out[0] < LINK_REG_ROMS ? c64load_read(&load, out[0], (uint32_t)i)
                                       : u1401_store_read(&store, (uint32_t)i);
    }
    if ((int)b.transfers == b.corrupt) {
        in[1] ^= 0x04;
    }
    return 0;
}

static void link_wait(void *ctx, uint32_t ms) {
    (void)ctx;
    now += ms;
}

static const ul_link_t ulink = {link_write, link_write_read, NULL, UL_ADDR, link_wait};

static void power_on_u1401(void) {
    c64load_config_t c;
    c64load_default_config(&c);
    c.peek = peek;
    c.poke = poke;
    c.stage = stage;
    c64load_init(&load, &c);
    memset(&store, 0, sizeof(store));
    memset(stage, 0xA5, sizeof(stage));
    b.t_store = 0;
}

static FRESULT mount(void *ctx) {
    (void)ctx;
    return b.no_card ? FR_NOT_READY : FR_OK;
}

static void card_failed(void *ctx) {
    (void)ctx;
    b.card_failures++;
}

static void keepalive(void *ctx) {
    (void)ctx;
}

static void start_service(void *ctx) {
    (void)ctx;
    b.starts++;
    b.service = RW_SERVICE_WAIT;
    b.t_start = now;
}

static rw_service_t service(void *ctx) {
    (void)ctx;
    return b.service;
}

static void restart(void *ctx) {
    (void)ctx;
    b.restarts++;
    b.service = RW_SERVICE_GONE;
}

static void log_line(void *ctx, const char *line) {
    (void)ctx;
    CHECK(strlen(line) < 112, "a long line: %s", line);
    strncat(b.log, line, sizeof(b.log) - strlen(b.log) - 2);
    strcat(b.log, "\n");
}

static void setup(void) {
    memset(&b, 0, sizeof(b));
    b.service = RW_SERVICE_GONE;
    b.start_ms = 900;
    b.store_ms = 2700;
    b.corrupt = -1;
    memset(b.eeprom, 0xFF, sizeof(b.eeprom));
    const rw_config_t cfg = {.link = &ulink,
                             .mount = mount,
                             .card_failed = card_failed,
                             .keepalive = keepalive,
                             .start_service = start_service,
                             .service = service,
                             .restart = restart,
                             .log = log_line,
                             .lock_ms = 200};
    rw_init(&w, &cfg);
}

static void step(void) {
    now++;
    if (b.service == RW_SERVICE_WAIT && b.start_ms && now - b.t_start >= b.start_ms) {
        power_on_u1401();
        b.service = RW_SERVICE_READY;
    }
    if (b.service == RW_SERVICE_READY) {
        u1401_loop();
    }
    rw_step(&w, now);
}

static bool finish(uint32_t ms) {
    const uint32_t t0 = now;
    while (rw_busy(&w) && now - t0 < ms) {
        step();
    }
    return !rw_busy(&w);
}

// ---- The card ----------------------------------------------------------------------

typedef struct {
    uint8_t *mem;
    uint32_t blocks;
} ramdisk_t;

static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    const ramdisk_t *d = ctx;
    memcpy(buf, d->mem + 512u * lba, 512u * count);
    return lba + count <= d->blocks;
}

static bool rd_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    const ramdisk_t *d = ctx;
    memcpy(d->mem + 512u * lba, buf, 512u * count);
    return lba + count <= d->blocks;
}

static uint32_t rd_blocks(void *ctx) {
    return ((ramdisk_t *)ctx)->blocks;
}

static FATFS fs;
static ramdisk_t rd;
static c64sd_blockdev_t dev;
static uint8_t image[RW_SIZE];

static void put(const char *path, const uint8_t *data, uint32_t len) {
    FIL f;
    UINT n;
    if (f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS) != FR_OK || f_write(&f, data, len, &n) != FR_OK || n != len ||
        f_close(&f) != FR_OK) {
        printf("cannot write %s\n", path);
        exit(EXIT_FAILURE);
    }
}

static void make_card(void) {
    static BYTE work[FF_MAX_SS * 8];
    rd.blocks = 16384;
    rd.mem = calloc(rd.blocks, 512);
    dev = (c64sd_blockdev_t){&rd, NULL, rd_read, rd_write, rd_blocks, false};
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    if (f_mkfs("", &opt, work, sizeof(work)) != FR_OK || f_mount(&fs, "", 1) != FR_OK) {
        printf("cannot make the RAM disk\n");
        exit(EXIT_FAILURE);
    }
    for (unsigned i = 0; i < RW_SIZE; i++) {
        image[i] = (uint8_t)(i * 7 + (i >> 8) + 3);
    }
    image[0x3FFC] = 0xE2;
    image[0x3FFD] = 0xFC;
    f_mkdir("/roms");
    put("/roms/BASIC.BIN", image, 0x2000);
    put("/roms/kernal.bin", image + 0x2000, 0x2000);
    put("/roms/char.bin", image + 0x4000, 0x1000);
    f_mkdir("/two");
    put("/two/basic.bin", image, 0x2000);
    put("/two/kernal.bin", image + 0x2000, 0x2000);
    f_mkdir("/empty");
    f_mkdir("/short");
    put("/short/basic.bin", image, 0x1FFF);
    f_mkdir("/prg");  // with a load address in front
    put("/prg/kernal.bin", image, 0x2002);
    f_mkdir("/blank");
    static uint8_t blank[0x1000];
    memset(blank, 0xFF, sizeof(blank));
    put("/blank/char.bin", blank, sizeof(blank));
    f_mkdir("/swapped");
    put("/swapped/basic.bin", image + 0x2000, 0x2000);
    uint8_t *const other = malloc(0x2000);
    memcpy(other, image, 0x2000);
    other[0x1FFD] = 0xA0;
    put("/swapped/kernal.bin", other, 0x2000);
    free(other);
}

// ---- Tests --------------------------------------------------------------------------

static void test_whole_set(void) {
    static const char *const folders[] = {"", "/roms", "/roms/", "/ROMS"};
    for (unsigned i = 0; i < 4; i++) {
        setup();
        memset(c64_ram, 0x5A, sizeof(c64_ram));
        CHECK(rw_begin(&w, folders[i], now), "begin \"%s\": %s", folders[i], w.result);
        CHECK(b.starts == 1 && b.transfers == 0, "the service start first");
        CHECK(!rw_begin(&w, "", now) && b.starts == 1, "one at a time");
        const uint32_t t0 = now;
        CHECK(finish(10000), "finishes: %s", rw_state_name(&w));
        CHECK(now - t0 < 6000, "took %lu ms", (unsigned long)(now - t0));
        CHECK(b.stores == 1 && b.present == LINK_ROMS_ALL && !memcmp(b.eeprom, image, RW_SIZE), "the images");
        CHECK(b.restarts == 1, "one normal restart: %u", b.restarts);
        CHECK(strstr(b.log, "done, written and read back"), "log: %s", b.log);
        unsigned touched = 0;
        for (unsigned a = 0; a < sizeof(c64_ram); a++) {
            touched += c64_ram[a] != 0x5A;
        }
        CHECK(touched == 0, "the C64's RAM is untouched: %u", touched);
        for (unsigned k = 0; k < 100; k++) {
            step();
        }
        CHECK(b.restarts == 1 && b.starts == 1, "and nothing after it");
    }
    setup();
    b.unchanged = true;
    CHECK(rw_begin(&w, "", now) && finish(10000) && strstr(w.result, "already had"), "unchanged: %s", w.result);
}

static void test_part_missing(void) {
    setup();
    CHECK(rw_begin(&w, "/roms", now) && finish(10000), "all three first");
    CHECK(rw_begin(&w, "/two", now) && finish(10000), "two images: %s", w.result);
    CHECK(b.present == (LINK_ROMS_BASIC | LINK_ROMS_KERNAL), "present %u", b.present);
    CHECK(!memcmp(b.eeprom, image, 0x4000), "BASIC and KERNAL");
    unsigned rest = 0;
    for (unsigned i = 0x4000; i < RW_SIZE; i++) {
        rest += b.eeprom[i] != 0;
    }
    CHECK(rest == 0, "zeros for the ROM ID in place of the missing one, nothing of an older command");
    CHECK(strstr(b.log, "character ROM has no file"), "log: %s", b.log);
}

// The card's lock is recursive, so only another thread sees whether it is free.
static void *try_lock(void *arg) {
    *(bool *)arg = c64sd_lock_try();
    if (*(bool *)arg) {
        c64sd_unlock();
    }
    return NULL;
}

static bool lock_is_free(void) {
    pthread_t t;
    bool got = false;
    pthread_create(&t, NULL, try_lock, &got);
    pthread_join(t, NULL);
    return got;
}

static void *begin_elsewhere(void *arg) {
    *(bool *)arg = rw_begin(&w, "", now);
    return NULL;
}

static void test_card_lock(void) {
    setup();
    CHECK(rw_begin(&w, "", now) && lock_is_free(), "free after the files were read");
    CHECK(finish(10000), "finishes");
    CHECK(!rw_begin(&w, "/short", now) && lock_is_free(), "free after a bad file");
    b.no_card = true;
    CHECK(!rw_begin(&w, "", now) && lock_is_free(), "free after no card");
    setup();
    c64sd_lock();
    pthread_t t;
    bool began = true;
    pthread_create(&t, NULL, begin_elsewhere, &began);
    pthread_join(t, NULL);
    c64sd_unlock();
    CHECK(!began && b.starts == 0 && strstr(w.result, "busy"), "the drive has the card: %s", w.result);
}

static void test_bad_files(void) {
    static const struct {
        const char *folder, *text;
    } bad[] = {{"/empty", "no basic.bin"},     {"/nowhere", "no basic.bin"},    {"/short", "8191 bytes, not 8192"},
               {"/prg", "8194 bytes, not"},    {"/blank", "same byte"},         {"/swapped", "no KERNAL"}};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        setup();
        CHECK(!rw_begin(&w, bad[i].folder, now) && strstr(w.result, bad[i].text), "%s: %s", bad[i].folder, w.result);
        CHECK(!rw_busy(&w) && b.starts == 0 && b.restarts == 0, "%s: the C64 goes on", bad[i].folder);
    }
    setup();
    char path[RW_PATH_MAX + 20];
    memset(path, 'a', sizeof(path) - 1);
    path[0] = '/';
    path[sizeof(path) - 1] = '\0';
    CHECK(!rw_begin(&w, path, now) && b.starts == 0, "a path that is too long");
    setup();
    b.no_card = true;
    CHECK(!rw_begin(&w, "", now) && b.starts == 0 && b.card_failures == 1, "no card: %s", w.result);
    b.no_card = false;
    CHECK(rw_begin(&w, "", now) && finish(10000) && b.stores == 1, "the lock is free again: %s", w.result);
}

// What is staged is not what the supervisor asked for.
static void test_stage(void) {
    for (unsigned i = 0; i < 4; i++) {
        setup();
        power_on_u1401();
        b.service = RW_SERVICE_READY;
        ul_send_t s;
        const uint32_t len = i == 1 ? RW_SIZE - 256 : i == 2 ? RW_SIZE + 256 : RW_SIZE;
        static uint8_t data[RW_SIZE + 256];
        memcpy(data, image, RW_SIZE);
        CHECK(ul_send_start(&s, &ulink, 1, 0, data, len) == UL_OK, "BEGIN");
        while (ul_send_step(&s) == UL_PENDING) {
        }
        CHECK(load.state == C64LOAD_COMPLETE, "complete");
        bool unchanged = false;
        const uint8_t r = do_store(LINK_ROMS_ALL, i == 3 ? s.crc32 ^ 1u : s.crc32, &unchanged);
        CHECK(i == 0 ? r == 0 && b.stores == 1 : r == LINK_STORE_E_STAGE && b.stores == 0, "case %u: %u", i, r);
        CHECK(!load.busy, "case %u: free again", i);
    }
}

// One transfer after the other fails, or arrives with a wrong byte. The
// EEPROM then has either the right images or was not touched, and the C64
// starts again.
static void test_link_errors(void) {
    setup();
    CHECK(rw_begin(&w, "", now) && finish(10000), "to count the transfers");
    const unsigned n = b.transfers;
    unsigned good = 0;
    for (unsigned mode = 0; mode < 2; mode++) {
        for (unsigned i = 1; i <= n; i++) {
            setup();
            if (mode == 0) {
                b.fail_from = b.fail_to = i;
            } else {
                b.corrupt = (int)i;
            }
            CHECK(rw_begin(&w, "", now) && finish(30000), "mode %u transfer %u: ends", mode, i);
            CHECK(b.restarts == 1, "mode %u transfer %u: %u restarts", mode, i, b.restarts);
            const bool done = !strncmp(w.result, "done", 4);
            good += done;
            CHECK(b.stores <= 1 && done == (b.stores == 1), "mode %u transfer %u: %s, %u stores", mode, i, w.result,
                  b.stores);
            CHECK(!b.stores || !memcmp(b.eeprom, image, RW_SIZE), "mode %u transfer %u: wrong images", mode, i);
        }
    }
    CHECK(good > n, "most are repaired: %u of %u", good, 2 * n);
}

static void test_failures(void) {
    setup();
    b.start_ms = 0;  // never ready
    CHECK(rw_begin(&w, "", now) && finish(RW_START_MS + 100) && strstr(w.result, "took too long"), "%s", w.result);
    CHECK(b.restarts == 1 && b.transfers == 0, "a restart, nothing sent");

    setup();
    CHECK(rw_begin(&w, "", now), "begin");
    step();
    b.service = RW_SERVICE_GONE;  // a fault in the start-up
    CHECK(finish(10) && strstr(w.result, "did not start"), "%s", w.result);
    CHECK(b.restarts == 0, "the fault stays: no restart");

    // Another restart at any point.
    for (uint32_t at = 850; at < 5000; at += 50) {
        setup();
        CHECK(rw_begin(&w, "", now), "begin");
        const uint32_t t0 = now;
        while (rw_busy(&w) && now - t0 < at) {
            step();
        }
        if (!rw_busy(&w)) {
            break;
        }
        const unsigned before = b.transfers;
        b.service = RW_SERVICE_GONE;
        CHECK(finish(10) && b.restarts == 0 && b.transfers == before, "stopped at %lu ms: %s", (unsigned long)at,
              w.result);
    }

    setup();
    b.dead = true;
    CHECK(rw_begin(&w, "", now) && finish(60000) && strstr(w.result, "did not finish"), "hangs: %s", w.result);
    CHECK(b.restarts == 1, "a restart");

    static const struct {
        uint8_t error;
        const char *text;
    } e[] = {{1, "does not answer"}, {2, "stuck"}, {7, "did not keep"}, {99, "unknown error"}};
    for (unsigned i = 0; i < 4; i++) {
        setup();
        b.store_result = e[i].error;
        CHECK(rw_begin(&w, "", now) && finish(10000) && strstr(w.result, e[i].text), "error %u: %s", e[i].error,
              w.result);
        CHECK(b.restarts == 1 && !strncmp(w.result, "failed", 6), "error %u: a restart", e[i].error);
    }
}

// U1401's register by itself.
static uint8_t request(uint8_t seq, uint8_t present, uint8_t key, uint8_t spoil, size_t len) {
    uint8_t q[9] = {key, seq, present, 1, 2, 3, 4};
    for (unsigned i = 0; i < 7; i++) {
        q[7] = (uint8_t)(q[7] - q[i]);
    }
    q[7] ^= spoil;
    return u1401_store_write(&store, q, len);
}

static unsigned calls;
static uint8_t count_store(uint8_t present, uint32_t crc32, bool *unchanged) {
    CHECK(present == 5 && crc32 == 0x04030201u, "arguments %u %08lx", present, (unsigned long)crc32);
    CHECK(u1401_store_read(&store, 0) == LINK_STORE_WORKING, "working meanwhile");
    CHECK(request((uint8_t)(store.seq + 1), 5, LINK_STORE_REQUEST, 0, 8) == LINK_ERR_VALUE, "busy");
    calls++;
    *unchanged = calls == 2;
    return calls == 3 ? 7 : 0;
}

static void test_register(void) {
    memset(&store, 0, sizeof(store));
    CHECK(u1401_store_read(&store, 0) == LINK_STORE_IDLE, "idle");
    u1401_store_poll(&store, count_store);
    CHECK(calls == 0, "nothing without a request");
    CHECK(request(0, 5, 0xE4, 0, 8) && request(0, 5, LINK_STORE_REQUEST, 1, 8) &&
              request(0, 5, LINK_STORE_REQUEST, 0, 7) && request(0, 5, LINK_STORE_REQUEST, 0, 9) &&
              request(0, 0, LINK_STORE_REQUEST, 0, 8) && request(0, 8, LINK_STORE_REQUEST, 0, 8) && !store.asked,
          "refused");
    static const uint8_t state[3] = {LINK_STORE_DONE, LINK_STORE_DONE, LINK_STORE_FAILED};
    for (unsigned i = 0; i < 3; i++) {
        const uint8_t seq = (uint8_t)(i * 0xFF);  // 0, 255, 254
        CHECK(request(seq, 5, LINK_STORE_REQUEST, 0, 8) == 0, "request %u", i);
        u1401_store_poll(&store, count_store);
        u1401_store_poll(&store, count_store);
        CHECK(request(seq, 5, LINK_STORE_REQUEST, 0, 8) == 0, "a repeat");
        u1401_store_poll(&store, count_store);
        CHECK(calls == i + 1, "once each: %u", calls);
        uint8_t sum = 0;
        for (unsigned k = 0; k < LINK_STORE_READ_LEN; k++) {
            sum = (uint8_t)(sum + u1401_store_read(&store, k));
        }
        CHECK(sum == 0 && u1401_store_read(&store, 0) == state[i] && u1401_store_read(&store, 1) == seq &&
                  u1401_store_read(&store, 2) == (i == 2 ? 7 : 0) && u1401_store_read(&store, 3) == (i == 1),
              "answer %u", i);
    }
    CHECK(u1401_store_read(&store, LINK_STORE_READ_LEN) == 0xFF, "past the end");
}

int main(void) {
    make_card();
    test_whole_set();
    test_part_missing();
    test_stage();
    test_bad_files();
    test_card_lock();
    test_link_errors();
    test_failures();
    test_register();
    free(rd.mem);
    printf("rom_write: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
