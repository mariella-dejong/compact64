// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the virtual drive with .d64 images from the SD card (#99),
// end to end: the C64's KERNAL on the serial bus (the model of
// drive_test.c, included here), iec.c, dos.c, d64.c, drive_card.c,
// launch_card.c, FatFs and the SD card driver, down to a model of the card
// behind SPI (tools/sd/test/card_model.h).
//
// The two cores: tick() calls the bus code every microsecond, as core 1
// does. core0() is the main loop of core 0: a pass every 1 ms, plus the
// time that the card needed in the last one, at the card's SPI clock. The
// handshake between the cores is a copy of the one in drive.cpp, which the
// system simulation runs itself (tools/system, media_drive_reset).

#define _POSIX_C_SOURCE 200809L  // pthread barriers
#include <pthread.h>

#define DRIVE_TEST_NO_MAIN
#include "drive_test.c"

#include "card_model.h"
#include "c64sd_lock.h"
#include "drive_card.h"
#include "launch_card.h"

#define LOOP_US 1000u  // a pass of core 0's main loop without card work
#define WATCHDOG_MS 500u  // HW_WATCHDOG_MS

static card_model_t slot, cards[2];
static bool in_slot;
static launch_card_t lcard;
static drive_card_t dc;
static const vd_image_t *first_disk = &image;  // as the demo disk

// ---- Core 0 ----

static uint32_t core0_next, step_max_us, steps;
static uint64_t fed_ns, gap_max_ns;
static bool serving;
// handshakes() of drive.cpp: a CD: is with core 0, and it is from before a reset.
static bool mount_posted, mount_stale;
static char mount_name[DOS_NAME_MAX];
static unsigned pull_after;  // take the card out after so many steps with data copied (0: never)
static uint32_t cd_us;       // time of the last CD:, from the request to the answer
static uint32_t cd_t0;

static void service(void) {
    const uint64_t gap = slot.ns - fed_ns;
    gap_max_ns = gap > gap_max_ns ? gap : gap_max_ns;
    fed_ns = slot.ns;
}

static bool slot_in(void) { return in_slot; }

static FRESULT h_mount(void *ctx) {
    (void)ctx;
    return launch_card_mount(&lcard);
}

static void h_failed(void *ctx) {
    (void)ctx;
    launch_card_drop(&lcard);
}

static uint32_t h_generation(void *ctx) {
    (void)ctx;
    return lcard.generation;
}

static bool h_in(void *ctx) {
    (void)ctx;
    return in_slot;
}

static uint32_t h_now(void *ctx) {
    (void)ctx;
    return now / 1000u;
}

static void take_out(void) {
    cards[0].kind = cards[1].kind = MODEL_SDHC;
    slot.kind = MODEL_NONE;
    in_slot = false;
}

// Card i into the slot: it knows nothing of what the last card was told.
static void insert(unsigned i) {
    const uint64_t ns = slot.ns;
    const uint32_t hz = slot.hz;
    slot = cards[i];
    slot.ns = ns;
    slot.hz = hz;
    in_slot = true;
}

static void reset_in_cd(void) { mount_stale = mount_posted; }

static void core0(void) {
    if ((int32_t)(now - core0_next) < 0) {
        return;
    }
    const uint64_t ns0 = slot.ns;
    service();
    launch_card_poll(&lcard, now / 1000u);
    if (dos.mount_pending && !mount_posted) {
        memcpy(mount_name, dos.mount_name, sizeof(mount_name));
        mount_posted = true;
    }
    if (mount_posted) {
        const vd_image_t *img = NULL;
        if (!serving) {
            cd_t0 = now;
        }
        const int r = drive_card_mount(&dc, mount_name, !serving, &img);
        steps++;
        serving = r == DRIVE_CARD_BUSY;
        if (!serving) {
            cd_us = now - cd_t0;
            if (!(mount_stale && dos.mount_pending)) {
                dos_mount_done(&dos, img, (unsigned)r);
            }
            mount_posted = mount_stale = false;
        } else if (pull_after && dc.state == DRIVE_CARD_COPY && dc.copied >= pull_after * DRIVE_CARD_CHUNK) {
            pull_after = 0;
            take_out();
        }
    }
    service();
    const uint32_t us = (uint32_t)((slot.ns - ns0) / 1000u);
    step_max_us = us > step_max_us ? us : step_max_us;
    core0_next = now + us + LOOP_US;
}

// ---- The cards ----

static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    const card_model_t *m = ctx;
    if (lba + count > m->blocks) {
        return false;
    }
    memcpy(buf, m->mem + 512u * lba, 512u * count);
    return true;
}

static bool rd_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    const card_model_t *m = ctx;
    if (lba + count > m->blocks) {
        return false;
    }
    memcpy(m->mem + 512u * lba, buf, 512u * count);
    return true;
}

static uint32_t rd_blocks(void *ctx) { return ((const card_model_t *)ctx)->blocks; }

static void put(const char *path, const void *data, unsigned len) {
    FIL f;
    UINT n = 0;
    CHECK(f_open(&f, path, FA_CREATE_ALWAYS | FA_WRITE) == FR_OK && f_write(&f, data, len, &n) == FR_OK && n == len &&
              f_close(&f) == FR_OK,
          "write %s", path);
}

static uint8_t big[C64IMG_D64_MAX_SECTORS * 257u + 256u];
static uint8_t far_file[2000];  // on tracks 36 and up

// The disk of format() and add_file() with more tracks, and a file on them.
static unsigned make_long_disk(unsigned sectors) {
    memset(big, 0, sizeof(big));
    uint8_t *e = dir_slot();
    e[2] = 0x82;
    e[3] = 36;
    pad_name(&e[5], "FAR");
    e[30] = 8;
    memcpy(big, disk, sizeof(disk));
    fill(far_file, sizeof(far_file), 0x4000, 9);
    unsigned t = 36, s = 0;
    for (unsigned pos = 0; pos < sizeof(far_file);) {
        uint8_t *b = &big[d64_offset(t, s)];
        const unsigned n = sizeof(far_file) - pos > 254 ? 254 : (unsigned)sizeof(far_file) - pos;
        memcpy(&b[2], far_file + pos, n);
        pos += n;
        s += 3;  // over tracks 36 to 38
        if (s >= 17) {
            s = 0;
            t++;
        }
        const bool last = pos == sizeof(far_file);
        b[0] = last ? 0 : (uint8_t)t;
        b[1] = last ? (uint8_t)(n + 1) : (uint8_t)s;
    }
    return sectors * 256u;
}

#define LONG_NAME "A game with a name that does not fit into the command.d64"

static void make_cards(void) {
    static BYTE work[FF_MAX_SS * 8];
    static FATFS fs;
    c64sd_bus_t bus;
    for (unsigned i = 0; i < 2; i++) {
        const MKFS_PARM opt = {i ? FM_FAT : FM_FAT32, 0, 0, i ? 0 : 512, 0};
        model_init(&cards[i], &bus, MODEL_SDHC, i ? 16384 : 80000);
        c64sd_blockdev_t d = {&cards[i], NULL, rd_read, rd_write, rd_blocks, false};
        c64sd_disk_attach(&d);
        CHECK(f_mkfs("", &opt, work, sizeof(work)) == FR_OK && f_mount(&fs, "", 1) == FR_OK, "format card %u", i);
        make_disk();
        if (i) {
            format("CARD TWO", "02");
            add_file("SECOND", 0x82, two, sizeof(two));
            put("/one.d64", disk, sizeof(disk));
        } else {
            put("/One.d64", disk, sizeof(disk));
            put("/notes.txt", "text", 4);
            put("/short.d64", disk, sizeof(disk) - 1);
            put("/empty.d64", disk, 0);
            memset(big, 0, sizeof(big));
            put("/large.d64", big, sizeof(big));  // a sector more than the longest .d64
            put("/noBAM.d64", big, sizeof(disk));
            memcpy(big, disk, sizeof(disk));
            memset(&big[sizeof(disk)], 1, D64_SECTORS);
            put("/errors.d64", big, sizeof(disk) + D64_SECTORS);
            put("/forty.d64", big, make_long_disk(768));
            make_disk();
            put("/fortytwo.d64", big, make_long_disk(802));
            f_mkdir("/Games");
            f_mkdir("/Games/More");
            format("OTHER DISK", "65");
            add_file("OTHER", 0x82, hello, sizeof(hello));
            put("/Games/Other.d64", disk, sizeof(disk));
            put("/Games/Orbit.prg", hello, sizeof(hello));  // before any .d64 with O?B*
            format("LONG NAME", "66");
            add_file("DEEP", 0x82, game, sizeof(game));
            put("/Games/More/" LONG_NAME, disk, sizeof(disk));
            for (unsigned k = 0; k < 40; k++) {  // a folder that takes several steps
                char p[40];
                snprintf(p, sizeof(p), "/Games/More/x%02u.prg", k);
                put(p, tiny, sizeof(tiny));
            }
            put("/Games/More/zz.d64", disk, sizeof(disk));
            // A disk that fills its directory track and most of the rest.
            format("FULL", "67");
            static uint8_t large[40000];
            fill(large, sizeof(large), 0x1000, 11);
            add_file("LARGE", 0x82, large, sizeof(large));
            for (unsigned k = 0; k < 30; k++) {
                char n[17];
                snprintf(n, sizeof(n), "FILE %u", k);
                add_file(n, 0x82, two, sizeof(two));
            }
            put("/full.d64", disk, sizeof(disk));
        }
        f_unmount("");
        c64sd_disk_attach(NULL);
    }
}

// Drive on with the card (or none) in, and the first disk in the drive.
static void start(int card) {
    setup(8);
    tick_hook = NULL;
    c64sd_bus_t bus;
    f_unmount("");
    c64sd_disk_attach(NULL);
    model_init(&slot, &bus, MODEL_NONE, 1);
    free(slot.mem);
    slot.mem = NULL;
    in_slot = false;
    if (card >= 0) {
        insert((unsigned)card);
    }
    launch_card_init(&lcard, &bus, slot_in, service);
    const drive_card_hooks_t hooks = {NULL, h_mount, h_failed, h_generation, h_in, h_now};
    drive_card_init(&dc, &hooks, first_disk);
    dos.can_mount = true;
    serving = mount_posted = mount_stale = false;
    reset_hook = reset_in_cd;
    pull_after = 0;
    core0_next = now;
    step_max_us = steps = 0;
    fed_ns = slot.ns;
    gap_max_ns = 0;
    tick_hook = core0;
    cpu(100000);  // the card detect settles
}

static void cd(const char *name, const char *status) {
    char cmd[64];
    snprintf(cmd, sizeof(cmd), "CD:%s", name);
    CHECK(k_command(8, cmd) == K_OK, "PRINT#15,\"%s\"", cmd);
    char s[64];
    const int r = k_status(8, s, sizeof(s));
    CHECK(r == K_OK && !strcmp(s, status), "%s: status \"%s\", expected \"%s\"", cmd, s, status);
}

#define S_OK "00, OK,00,00\r"
#define S_READ "20,READ ERROR,00,00\r"
#define S_NOT_FOUND "62,FILE NOT FOUND,00,00\r"
#define S_TYPE "64,FILE TYPE MISMATCH,00,00\r"
#define S_DIR "71,DIR ERROR,00,00\r"
#define S_NOT_READY "74,DRIVE NOT READY,00,00\r"

static void load_ok(const char *name, const uint8_t *file, unsigned len, uint16_t at) {
    memset(mem, 0, sizeof(mem));
    const int r = k_load(8, name, true);
    CHECK(r == K_OK && loaded(file, len, at), "LOAD\"%s\",8,1: error %d, %04X-%04X", name, r, load_start, load_end);
}

// The first line of LOAD"$": the disk in the drive.
static void disk_is(const char *name) {
    static char lines[60][40];
    char want[40];
    snprintf(want, sizeof(want), "\"%s", name);
    const int r = k_load(8, "$", false);
    const int n = listing(lines, 60);
    CHECK(r == K_OK && n > 1 && strstr(lines[0], want), "LOAD\"$\": error %d, \"%s\", expected %s", r, n ? lines[0] : "",
          name);
}

// ---- Tests ----

static void t_images(void) {
    start(0);
    disk_is("TEST DISK");
    cd("ONE.D64", S_OK);
    CHECK(dc.current == &dc.loaded && !strcmp(dc.image, "/ONE.D64"), "the image in RAM: %s", dc.image);
    CHECK(!memcmp(dc.data, first_disk->ctx, D64_SIZE), "all 683 sectors");
    printf("    CD: takes %u ms, %u steps, the longest %u us\n", cd_us / 1000u, steps, step_max_us);
    disk_is("TEST DISK");
    load_ok("HELLO", hello, sizeof(hello), 0x0801);
    load_ok("GAME", game, sizeof(game), 0xC000);
    load_ok("EXACT", exact, sizeof(exact), 0x2000);
    load_ok("TWO", two, sizeof(two), 0x3000);
    CHECK(k_load(8, "NOPE", true) == K_NOT_FOUND, "a file that is not there");

    // Another image, with a file larger than the screen and 31 entries.
    cd("FULL.D64", S_OK);
    static char lines[60][40];
    CHECK(k_load(8, "$", false) == K_OK && listing(lines, 60) == 33, "31 files, the header and BLOCKS FREE");
    static uint8_t large[40000];
    fill(large, sizeof(large), 0x1000, 11);
    load_ok("LARGE", large, sizeof(large), 0x1000);
    load_ok("FILE 29", two, sizeof(two), 0x3000);
    CHECK(k_load(8, "HELLO", true) == K_NOT_FOUND, "no file of the old image");

    // LOAD"*" straight after CD: waits for the new image.
    CHECK(k_command(8, "CD:ONE.D64") == K_OK, "CD: again");
    const int r = k_load(8, "*", true);
    CHECK(r == K_OK && loaded(hello, sizeof(hello), 0x0801), "LOAD\"*\" after CD:: error %d", r);
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
    CHECK(slot.violations == 0, "the card: %s", slot.first_violation);
    CHECK(step_max_us < 10000, "a step of core 0 takes %u us", step_max_us);
}

static void t_sizes(void) {
    start(0);
    cd("ERRORS.D64", S_OK);
    CHECK(dc.size == D64_SIZE, "the error table stays on the card: %u", dc.size);
    load_ok("GAME", game, sizeof(game), 0xC000);
    cd("FORTY.D64", S_OK);
    load_ok("FAR", far_file, sizeof(far_file), 0x4000);
    load_ok("GAME", game, sizeof(game), 0xC000);
    cd("FORTYTWO.D64", S_OK);
    CHECK(dc.size == D64_MAX_SECTORS * 256u, "42 tracks: %u", dc.size);
    load_ok("FAR", far_file, sizeof(far_file), 0x4000);
    printf("    42 tracks take %u ms\n", cd_us / 1000u);
}

static void t_folders(void) {
    start(0);
    cd("GAMES", S_OK);
    CHECK(!strcmp(dc.folder, "/GAMES"), "folder %s", dc.folder);
    disk_is("TEST DISK");  // the disk stays
    cd("ONE.D64", S_NOT_FOUND);
    cd("OTHER.D64", S_OK);
    load_ok("OTHER", hello, sizeof(hello), 0x0801);
    cd("MORE", S_OK);
    load_ok("OTHER", hello, sizeof(hello), 0x0801);  // also after a folder change with an image from the card
    cd("..", S_OK);
    CHECK(!strcmp(dc.folder, "/GAMES"), "folder %s", dc.folder);
    cd("\x5F", S_OK);  // the left arrow
    CHECK(!strcmp(dc.folder, ""), "folder %s", dc.folder);
    cd("..", S_OK);  // the root stays the root
    cd("GAMES/MORE/../OTHER.D64", S_OK);
    CHECK(!strcmp(dc.image, "/GAMES/OTHER.D64") && !strcmp(dc.folder, ""), "image %s, folder %s", dc.image, dc.folder);
    cd("GAMES/MORE", S_OK);
    cd("/ONE.D64", S_OK);
    disk_is("TEST DISK");
    CHECK(!strcmp(dc.folder, "/GAMES/MORE"), "folder %s", dc.folder);
    cd("/", S_OK);
    CHECK(!strcmp(dc.folder, ""), "folder %s", dc.folder);
    cd("NOWHERE/ONE.D64", S_NOT_FOUND);
    // CD/ is the same, and shifted letters are letters.
    CHECK(k_command(8, "CD/GAMES") == K_OK, "CD/GAMES");
    expect_status(8, S_OK);
    cd("\xCF\xD4\xC8\xC5\xD2.D64", S_OK);
    disk_is("OTHER DISK");
}

static void t_patterns(void) {
    start(0);
    cd("G*", S_OK);  // a folder
    CHECK(!strcmp(dc.folder, "/Games"), "folder %s", dc.folder);
    cd("O*", S_OK);  // the .d64, not Orbit.prg
    disk_is("OTHER DISK");
    cd("M?RE/ZZ.D64", S_NOT_FOUND);  // a pattern only in the last part
    disk_is("OTHER DISK");
    cd("MORE/A GAME*", S_OK);  // a name too long for the command
    CHECK(!strcmp(dc.image, "/GAMES/MORE/" LONG_NAME) || strstr(dc.image, LONG_NAME), "image %s", dc.image);
    load_ok("DEEP", game, sizeof(game), 0xC000);
    cd("MORE/Z*", S_OK);  // behind the 40 other files
    cd("MORE/Q*", S_NOT_FOUND);
    disk_is("LONG NAME");
}

// Errors before the copy: a clear status, and the old disk stays.
static void t_errors(void) {
    start(0);
    cd("GAMES/OTHER.D64", S_OK);
    static const struct {
        const char *name, *status;
    } bad[] = {
        {"NONE.D64", S_NOT_FOUND}, {"NOTES.TXT", S_TYPE}, {"GAMES/ORBIT.PRG", S_TYPE}, {"SHORT.D64", S_DIR},
        {"EMPTY.D64", S_DIR},      {"LARGE.D64", S_DIR},  {"NOBAM.D64", S_DIR},
    };
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        cd(bad[i].name, bad[i].status);
        load_ok("OTHER", hello, sizeof(hello), 0x0801);
    }
}

static void t_no_card(void) {
    start(-1);
    disk_is("TEST DISK");  // the first disk, as the demo disk on the board
    cd("ONE.D64", S_NOT_READY);
    disk_is("TEST DISK");
    // The card goes in: the next CD: works.
    insert(0);
    cpu(100000);
    cd("GAMES", S_OK);
    cd("OTHER.D64", S_OK);
    disk_is("OTHER DISK");
    // Out again: the image in RAM goes on; CD: says so.
    take_out();
    cpu(100000);
    load_ok("OTHER", hello, sizeof(hello), 0x0801);
    cd("ONE.D64", S_NOT_READY);
    load_ok("OTHER", hello, sizeof(hello), 0x0801);
    // Another card starts at its root.
    insert(1);
    cpu(100000);
    cd("ONE.D64", S_OK);
    disk_is("CARD TWO");
    load_ok("SECOND", two, sizeof(two), 0x3000);
}

// The card pulled out while the image is copied, at several places.
static void t_pulled(void) {
    static const unsigned at[] = {1, 2, 20, 42};
    for (unsigned i = 0; i < sizeof(at) / sizeof(at[0]); i++) {
        start(0);
        cd("GAMES/OTHER.D64", S_OK);
        pull_after = at[i];
        cd("ONE.D64", S_NOT_READY);
        CHECK(pull_after == 0, "the card was pulled out");
        CHECK(dc.current == NULL && dc.image[0] == '\0', "no disk");
        CHECK(k_load(8, "$", false) == K_NOT_FOUND, "LOAD\"$\" without a disk");
        expect_status(8, S_NOT_READY);
        CHECK(k_load(8, "OTHER", true) == K_NOT_FOUND, "LOAD without a disk");
        insert(0);
        cpu(100000);
        // A file opened while the CD: is pending fails too, and nothing hangs.
        pull_after = at[i];
        CHECK(k_command(8, "CD:ONE.D64") == K_OK, "CD: again");
        CHECK(k_load(8, "*", true) == K_NOT_FOUND, "LOAD\"*\" while the card is pulled out");
        // The card back in: all is well again.
        insert(0);
        cpu(100000);
        cd("ONE.D64", S_OK);
        load_ok("GAME", game, sizeof(game), 0xC000);
        CHECK(!hung, "a wait hung");
    }
}

// Read errors with the card in: one bad CRC is read again; a card that only
// gives error tokens is a read error, and the next CD: starts it again.
static void t_read_errors(void) {
    start(0);
    cd("/", S_OK);  // starts the card
    slot.corrupt_reads = 1;
    cd("ONE.D64", S_OK);
    CHECK(lcard.card.crc_errors == 1, "one CRC error: %u", lcard.card.crc_errors);
    load_ok("GAME", game, sizeof(game), 0xC000);
    slot.error_token = true;
    cd("GAMES/OTHER.D64", S_READ);
    disk_is("TEST DISK");  // it failed before the copy
    slot.error_token = false;
    cd("GAMES/OTHER.D64", S_OK);
    disk_is("OTHER DISK");
}

// A card that takes 0.9 s to start: the service hook (the watchdog and the
// state machine) runs all the way, and the C64 waits. The model of the C64
// gives up after 200 ms, so the test looks at the status only afterwards.
static void t_slow_card(void) {
    start(0);
    slot.ready_after = 2200;
    CHECK(k_command(8, "CD:ONE.D64") == K_OK, "CD:");
    const int r = k_load(9, "$", false);
    CHECK(r == K_NOT_PRESENT && dos.mount_pending, "the bus goes on: error %d", r);
    cpu(2000000);
    expect_status(8, S_OK);
    CHECK(step_max_us > 600000 && step_max_us < 1200000, "the card starts in %u us", step_max_us);
    CHECK(gap_max_ns < 50000000ull, "the service hook waits at most %u us", (unsigned)(gap_max_ns / 1000u));
    // A card that never starts.
    start(0);
    slot.never_ready = true;
    CHECK(k_command(8, "CD:ONE.D64") == K_OK, "CD:");
    cpu(3000000);
    expect_status(8, S_NOT_READY);
    CHECK(gap_max_ns < 50000000ull, "the service hook waits at most %u us", (unsigned)(gap_max_ns / 1000u));
    disk_is("TEST DISK");
}

// With bad lines while core 0 copies, and the C64's shortest bits.
static void t_sd_badlines(void) {
    start(0);
    badlines = true;
    c64_tv = C64_TV_MIN;
    cd("GAMES/OTHER.D64", S_OK);
    load_ok("OTHER", hello, sizeof(hello), 0x0801);
    cd("ONE.D64", S_OK);
    load_ok("GAME", game, sizeof(game), 0xC000);
}

static void op_cd(void) {
    char s[64];
    (void)k_command(8, "CD:ONE.D64");
    (void)k_status(8, s, sizeof(s));
}
static void op_scan(void) {
    char s[64];
    (void)k_command(8, "CD:GAMES/MORE/Z*");  // behind 40 other files
    (void)k_status(8, s, sizeof(s));
}

// A reset in a CD: (#99), at each point of the command, the look-up and the
// copy. Core 0 goes on with
// the old CD:, the C64 is soon back and wants another disk.
static void t_reset_in_cd(void) {
    void (*const ops[])(void) = {op_cd, op_scan};
    unsigned runs = 0, pending = 0;
    for (unsigned k = 0; k < 2; k++) {
        for (uint32_t after = 500;; after += 7919) {
            start(0);
            cd("GAMES/OTHER.D64", S_OK);
            core1_away = runs % 2;
            core0_late = 20000;
            if (!reset_in(ops[k], after, 1000)) {
                break;
            }
            runs++;
            CHECK(resets == 1 && dos.device == 8, "%u resets", resets);
            expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
            pending += mount_posted;
            if (runs % 3 == 0) {  // no new CD:, but time for the old one
                cpu(300000);
                static char lines[60][40];
                CHECK(k_load(8, "$", false) == K_OK && listing(lines, 60) > 1, "a disk after the old CD:, at %u us", after);
            }
            cd("FULL.D64", S_OK);
            disk_is("FULL");
            load_ok("FILE 3", two, sizeof(two), 0x3000);
            CHECK(resets == 1 && !hung && !mount_posted && iec.stats.frame_errors == 0, "%u resets, %u frame errors", resets,
                  (unsigned)iec.stats.frame_errors);
        }
    }
    printf("    %u resets, %u with the CD: on core 0\n", runs, pending);
    CHECK(runs > 20 && pending > 5, "%u resets, %u in a CD:", runs, pending);
}

// The card's lock held by someone else (a PC on USB) while the CD: waits for
// it, and the C64 is reset meanwhile.
static pthread_barrier_t held;
static void *hold_card(void *arg) {
    (void)arg;
    c64sd_lock();
    pthread_barrier_wait(&held);  // held from here ...
    pthread_barrier_wait(&held);  // ... to here
    c64sd_unlock();
    return NULL;
}

static void t_reset_card_busy(void) {
    static const unsigned held_ms[] = {100, 1000, 2500};  // the CD: gives up after DRIVE_CARD_LOCK_MS
    for (unsigned i = 0; i < 3; i++) {
        start(0);
        cd("GAMES/OTHER.D64", S_OK);
        pthread_t t;
        pthread_barrier_init(&held, NULL, 2);
        CHECK(pthread_create(&t, NULL, hold_card, NULL) == 0, "a thread");
        pthread_barrier_wait(&held);
        core1_away = true;
        core0_late = 20000;
        CHECK(reset_in(op_cd, 100000, 1000), "a reset while the CD: waits");
        CHECK(mount_posted && resets == 1, "the CD: waits for the card, %u resets", resets);
        expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
        cpu(1000u * held_ms[i]);
        pthread_barrier_wait(&held);
        pthread_join(t, NULL);
        pthread_barrier_destroy(&held);
        cd("FULL.D64", S_OK);
        disk_is("FULL");
        load_ok("FILE 3", two, sizeof(two), 0x3000);
        CHECK(!hung && !mount_posted, "a wait hung");
    }
}

int main(void) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"images from the card", t_images},
        {"error table, 40 and 42 tracks", t_sizes},
        {"folders", t_folders},
        {"patterns", t_patterns},
        {"bad images", t_errors},
        {"no card, other card", t_no_card},
        {"card pulled out during the copy", t_pulled},
        {"read errors", t_read_errors},
        {"slow and dead cards", t_slow_card},
        {"bad lines", t_sd_badlines},
        {"reset in a CD:", t_reset_in_cd},
        {"reset while the card is busy", t_reset_card_busy},
    };
    make_disk();
    make_cards();
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int f = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures == f) {
            printf("  ok\n");
        }
    }
    printf("drive_sd_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
