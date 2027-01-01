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
static dos_request_t mount_request;
static unsigned pull_after;  // take the card out after so many steps with data copied (0: never)
static const char *bad_disk;  // reads of this image give read errors
static char skips[200];      // the images that a swap left out, with their status
static uint32_t cd_us;       // time of the last CD:, from the request to the answer
static uint32_t cd_t0;

static void service(void) {
    const uint64_t gap = slot.ns - fed_ns;
    gap_max_ns = gap > gap_max_ns ? gap : gap_max_ns;
    fed_ns = slot.ns;
}

static bool slot_in(void) { return in_slot && slot.kind != MODEL_NONE; }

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
    return slot_in();
}

static uint32_t h_now(void *ctx) {
    (void)ctx;
    return now / 1000u;
}

static void h_log(void *ctx, const char *line) {
    (void)ctx;
    unsigned status;
    char path[100];
    CHECK(sscanf(line, "drive swap skips status=%u disk=%99[^\n]", &status, path) == 2, "the event line '%s'", line);
    const size_t n = strlen(skips);
    snprintf(&skips[n], sizeof(skips) - n, "%u %s;", status, strrchr(path, '/') + 1);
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

// drive_swap(), and its part in handshakes() of drive.cpp.
static unsigned swap_seq, swap_taken;
static uint32_t swap_at, swap_took;  // when core 1 took the last one
static bool swap_disk(void) {
    if (swap_seq != swap_taken) {
        return false;
    }
    swap_seq++;
    swap_at = now;
    return true;
}
// drive_insert(), the same way.
static unsigned insert_seq, insert_taken;
static void insert_disk(const char *path) {
    drive_card_insert(&dc, path);
    insert_seq++;
}
static void handshakes(void) {
    if (insert_seq != insert_taken && iec_idle(&iec, now, 0) && dos_insert(&dos)) {
        insert_taken = insert_seq;
    }
    if (swap_seq != swap_taken && !mount_posted && iec_idle(&iec, now, 0) && dos_swap(&dos, iec_idle(&iec, now, 1000000))) {
        swap_taken = swap_seq;
        swap_took = now;
    }
    if (!mount_posted) {  // in the same pass: a reset cannot come in between
        mount_posted = dos_request(&dos, &mount_request);
    }
}

static void reset_in_cd(void) {
    mount_stale = mount_posted;
    swap_taken = swap_seq;
}

static uint32_t press_at;  // press the swap key then; 0: no
static void core0(void) {
    if (press_at && now >= press_at) {
        press_at = 0;
        CHECK(swap_disk(), "a press of the swap key");
    }
    handshakes();
    if ((int32_t)(now - core0_next) < 0) {
        return;
    }
    const uint64_t ns0 = slot.ns;
    service();
    launch_card_poll(&lcard, now / 1000u);
    if (mount_posted) {
        dos_answer_t a = {0};
        if (!serving) {
            cd_t0 = now;
        }
        const bool bad = bad_disk && !strcmp(dc.path, bad_disk) &&
                         (dc.state == DRIVE_CARD_OPEN || dc.state == DRIVE_CARD_COPY);
        slot.error_token = slot.error_token || bad;
        const int r = drive_card_mount(&dc, &mount_request, !serving, &a);
        slot.error_token = slot.error_token && !bad;
        steps++;
        serving = r == DRIVE_CARD_BUSY;
        if (!serving) {
            cd_us = now - cd_t0;
            dos_answer(&dos, &mount_request, mount_stale, (unsigned)r, &a);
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
            f_mkdir("/Names");
            put("/Names/under_score~x.d64", disk, sizeof(disk));
            put("/Names/Na\xC3\xAFve.d64", disk, sizeof(disk));
            f_mkdir("/Names/A folder with a name that is far too long");
            // Games on several disks, among others, not in order.
            f_mkdir("/Sets");
            static const char *const sets[] = {
                "Quest (Disk 10).d64", "Quest (Disk 2).d64", "Zork.d64",           "QUEST (DISK 1).D64",
                "Quest (Disk 2 of.d64", "Duo side B.d64",    "Duo Side A.d64",     "Duo Side C.prg",
                "Flip1b.d64",          "Flip2a.d64",         "Flip1a.d64",         "GAMEB.D64",
                "GAMEA.D64",           "GAMEZ.D64",          "Bad 1.d64",          "Bad 2.d64",
                "Six 1.d64",           "Six 2.d64",          "Six 3.d64",          "Six 4.d64",
                "Six 5.d64",           "Six 6.d64",
            };
            for (unsigned k = 0; k < sizeof(sets) / sizeof(sets[0]); k++) {
                char id[3], p[60];
                snprintf(id, sizeof(id), "%02u", k);
                format(sets[k][0] == 'D' ? sets[k] : "SWAP", id);
                add_file("HELLO", 0x82, hello, sizeof(hello));
                add_file(k == 1 ? "PART TWO" : k == 3 ? "PART ONE" : "PART", 0x82, k == 1 ? exact : game,
                         k == 1 ? sizeof(exact) : sizeof(game));
                snprintf(p, sizeof(p), "/Sets/%s", sets[k]);
                put(p, disk, strstr("Bad 2.d64 Six 2.d64 Six 3.d64 Six 6.d64", sets[k]) ? 1000 : sizeof(disk));
            }
            f_mkdir("/Many");
            for (unsigned k = 0; k < 300; k++) {
                char p[60];
                snprintf(p, sizeof(p), "/Many/a folder with the number %03u", k);
                f_mkdir(p);
            }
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
    const drive_card_hooks_t hooks = {NULL, h_mount, h_failed, h_generation, h_in, h_now, h_log, NULL};
    drive_card_init(&dc, &hooks, first_disk);
    dos.can_mount = true;
    serving = mount_posted = mount_stale = false;
    swap_seq = swap_taken = insert_seq = insert_taken = press_at = 0;
    reset_hook = reset_in_cd;
    pull_after = 0;
    bad_disk = NULL;
    skips[0] = '\0';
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

static void op_cd_none(void) { cpu(1000000); }

// "$/": a folder of the card. want[] has the lines without the header and
// without BLOCKS FREE.
static char card_lines[400][56];
static int card_dir(const char *name) {
    const int r = k_load(8, name, false);
    CHECK(r == K_OK, "LOAD\"%s\": error %d", name, r);
    int n = 0;
    for (unsigned a = load_start; r == K_OK && n < 400 && (mem[a] || mem[a + 1]); n++) {
        int k = snprintf(card_lines[n], sizeof(card_lines[n]), "%u ", mem[a + 2] | mem[a + 3] << 8);
        for (a += 4; mem[a]; a++) {
            if (k < (int)sizeof(card_lines[n]) - 1) {
                card_lines[n][k++] = (char)mem[a];
            }
        }
        card_lines[n][k] = '\0';
        a++;
    }
    return n;
}

static void card_dir_is(const char *name, const char *header, const char *const *want, int count) {
    const int n = card_dir(name);
    char first[40];
    snprintf(first, sizeof(first), "0 \x12\"%-16s\" SD 2A", header);
    CHECK(n == count + 2 && !strcmp(card_lines[0], first) && !strcmp(card_lines[n - 1], "0 BLOCKS FREE."),
          "%s: %d lines, \"%s\"", name, n, card_lines[0]);
    for (int i = 0; i < count && i + 1 < n; i++) {
        CHECK(!strcmp(card_lines[i + 1], want[i]), "%s: \"%s\", expected \"%s\"", name, card_lines[i + 1], want[i]);
    }
    expect_status(8, S_OK);
}

static void t_card_listing(void) {
    static const char *const root[] = {
        "689  \"ONE.D64\"          PRG ",   "689  \"SHORT.D64\"        PRG ", "0    \"EMPTY.D64\"        PRG ",
        "813  \"LARGE.D64\"        PRG ", "689  \"NOBAM.D64\"        PRG ", "692  \"ERRORS.D64\"       PRG ",
        "775  \"FORTY.D64\"        PRG ", "809  \"FORTYTWO.D64\"     PRG ", "0    \"GAMES\"            DIR ",
        "689  \"FULL.D64\"         PRG ", "0    \"NAMES\"            DIR ", "0    \"SETS\"             DIR ",
        "0    \"MANY\"             DIR ",
    };
    static const char *const games[] = {"0    \"MORE\"             DIR ", "689  \"OTHER.D64\"        PRG "};
    static const char *const names[] = {
        "689  \"UNDER_SCORE\xFFX.D64\" PRG ",
        "689  \"NA??VE.D64\"       PRG ",
        "0    \"AFOLDE\xFF" "1\"         DIR ",
    };
    start(0);
    card_dir_is("$/", "SD CARD", root, 13);
    disk_is("TEST DISK");  // the disk stays, and "$" is the disk's
    card_dir_is("$/GAMES", "GAMES", games, 2);
    CHECK(!strcmp(dc.folder, ""), "the folder stays: %s", dc.folder);
    card_dir_is("$/GAMES/O*", "GAMES", games + 1, 1);
    card_dir_is("$/GAMES/:O*", "GAMES", games + 1, 1);  // as on SD2IEC
    card_dir_is("$/:G*", "SD CARD", root + 8, 1);
    card_dir_is("$/:", "SD CARD", root, 13);
    card_dir_is("$/Q*", "SD CARD", NULL, 0);
    cd("GAMES", S_OK);
    card_dir_is("$/", "GAMES", games, 2);
    card_dir_is("$/..", "SD CARD", root, 13);
    card_dir_is("$//NAMES", "NAMES", names, 3);
    // Every name in a listing works after CD:.
    cd("/NAMES", S_OK);
    cd("UNDER_SCORE\xFFX.D64", S_OK);
    CHECK(!strcmp(dc.image, "/NAMES/UNDER_SCORE~X.D64"), "image %s", dc.image);
    cd("NA??VE.D64", S_OK);
    cd("AFOLDE\xFF" "1", S_OK);
    CHECK(!strcmp(dc.folder, "/NAMES/AFOLDE~1"), "folder %s", dc.folder);
    card_dir_is("$/", "AFOLDE\xFF" "1", NULL, 0);
    cd("/GAMES/MORE", S_OK);
    const int more = card_dir("$/");  // no .prg; the long name by its short one
    CHECK(more == 4 && strstr(card_lines[1], "\"AGAMEW\xFF" "1.D64\"") && strstr(card_lines[2], "\"ZZ.D64\""),
          "%d lines, \"%s\"", more, card_lines[1]);
    cd("AGAMEW\xFF" "1.D64", S_OK);
    disk_is("LONG NAME");
    // No such folder, and a file.
    CHECK(k_load(8, "$/NOWHERE", false) == K_NOT_FOUND, "a folder that is not there");
    expect_status(8, S_NOT_FOUND);
    CHECK(k_load(8, "$//ONE.D64", false) == K_NOT_FOUND, "a file");
    expect_status(8, S_NOT_FOUND);
    disk_is("LONG NAME");
    // More than fits: the last line says how many are missing.
    steps = step_max_us = 0;
    const int many = card_dir("$//MANY");
    CHECK(many > 150 && many < 300 && atoi(card_lines[many - 1]) == 300 - (many - 2) &&
              strstr(card_lines[many - 1], "MORE NOT LISTED."),
          "%d lines, the last \"%s\"", many, card_lines[many - 1]);
    CHECK(dc.list_len <= DRIVE_CARD_LIST_MAX, "%u bytes", dc.list_len);
    printf("    300 folders take %u ms, %d of them fit, %u steps, the longest %u us\n", cd_us / 1000u, many - 2, steps,
           step_max_us);
    CHECK(step_max_us < 10000, "a step of core 0 takes %u us", step_max_us);
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
}

// A listing next to files, CD: and other listings, and the card's errors.
static void t_card_listing_busy(void) {
    uint8_t part[8];
    start(0);
    // A file stays open and goes on after it.
    CHECK(openi(8, 2, "GAME", 4) == K_OK, "OPEN 2,8,2,\"GAME\"");
    for (unsigned round = 0; round < 2; round++) {
        talk(8);
        tksa(0x62);
        for (unsigned i = 0; i < sizeof(part); i++) {
            part[i] = acptr();
        }
        untlk();
        CHECK(!memcmp(part, game + 8 * round, 8), "GET# %s the listing", round ? "after" : "before");
        CHECK(card_dir("$/") == 15, "a listing with a file open");
    }
    // OPEN alone, then the status: it waits for the card.
    CHECK(openi(8, 3, "$/GAMES", 7) == K_OK && dos.list_pending, "OPEN 3,8,3,\"$/GAMES\"");
    expect_status(8, S_OK);
    CHECK(!dos.list_pending && dos.ch[3].kind == DOS_CH_DIR, "the listing is there");
    // A second one ends the first, also while it is made; CD: ends both.
    CHECK(openi(8, 4, "$/", 2) == K_OK && dos.ch[3].kind == DOS_CH_CLOSED, "one listing at a time");
    CHECK(card_dir("$//GAMES") == 4, "the second one, asked for while the first is made");
    CHECK(openi(8, 4, "$/", 2) == K_OK && k_command(8, "CD:GAMES/OTHER.D64") == K_OK, "CD: while a listing is made");
    expect_status(8, S_OK);
    CHECK(dos.ch[4].kind == DOS_CH_CLOSED, "CD: closes it");
    disk_is("OTHER DISK");
    CHECK(k_command(8, "CD:GAMES") == K_OK && card_dir("$/") == 4 && strstr(card_lines[0], "GAMES"), "a listing after CD:");
    // The card out, then back in.
    take_out();
    cpu(100000);
    CHECK(k_load(8, "$/", false) == K_NOT_FOUND, "no card");
    expect_status(8, S_NOT_READY);
    disk_is("OTHER DISK");
    insert(0);
    cpu(100000);
    CHECK(card_dir("$/") == 15, "the root of the card that is in now");
    slot.error_token = true;
    CHECK(k_load(8, "$/", false) == K_NOT_FOUND, "a read error");
    expect_status(8, S_READ);
    slot.error_token = false;
    // A card that takes 0.9 s to start: the C64 waits without a timeout.
    start(0);
    slot.ready_after = 2200;
    CHECK(openi(8, 0, "$/", 2) == K_OK, "OPEN");
    CHECK(k_load(9, "$", false) == K_NOT_PRESENT && dos.list_pending, "the bus goes on");
    cpu(2000000);
    CHECK(card_dir("$/") == 15, "the listing of a slow card");
    CHECK(gap_max_ns < 50000000ull, "the service hook waits at most %u us", (unsigned)(gap_max_ns / 1000u));
    badlines = true;
    c64_tv = C64_TV_MIN;
    CHECK(card_dir("$/") == 15, "with bad lines");
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
}

static void swapped(const char *image) {
    for (unsigned i = 0; i < 3000 && (swap_seq != swap_taken || dos.mount_pending); i++) {
        cpu(1000);
    }
    CHECK(swap_seq == swap_taken && !dos.mount_pending, "the swap ends");
    CHECK(!strcmp(dc.image, image) && dc.current && dos.img == dc.current, "swapped to \"%s\", expected \"%s\"", dc.image,
          image);
}
static void swap_to(const char *image) {
    CHECK(swap_disk(), "a press");
    swapped(image);
}

// The next disk of a set: which one it is.
static void t_swap_sets(void) {
    start(0);
    // No disk from the card yet: the one in the drive stays.
    swap_to("");
    disk_is("TEST DISK");
    cd("SETS/QUEST (DISK 1).D64", S_OK);
    swap_to("/SETS/Quest (Disk 2).d64");
    CHECK(!strcmp(dc.folder, ""), "the folder stays");
    swap_to("/SETS/Quest (Disk 10).d64");  // by the number, not the text
    swap_to("/SETS/QUEST (DISK 1).D64");   // and the first one again
    cd("/SETS/DUO SIDE A.D64", S_OK);
    swap_to("/SETS/Duo side B.d64");
    swap_to("/SETS/Duo Side A.d64");  // C is a .prg
    cd("/SETS/FLIP1A.D64", S_OK);
    swap_to("/SETS/Flip1b.d64");
    swap_to("/SETS/Flip2a.d64");
    swap_to("/SETS/Flip1a.d64");
    cd("/SETS/GAMEA.D64", S_OK);
    swap_to("/SETS/GAMEB.D64");
    swap_to("/SETS/GAMEA.D64");  // Z is no side
    cd("/SETS/QUEST(\xFF" "1.D64", S_OK);  // the short name of disk 10
    swap_to("/SETS/QUEST (DISK 1).D64");
    // A disk without others, and a damaged one: the old disk stays, and the
    // status is not touched.
    cd("/SETS/ZORK.D64", S_OK);
    swap_to("/SETS/ZORK.D64");
    cd("/SETS/BAD 1.D64", S_OK);
    swap_to("/SETS/BAD 1.D64");
    expect_status(8, S_OK);
    load_ok("PART", game, sizeof(game), 0xC000);
    cd("/ONE.D64", S_OK);  // in the root
    swap_to("/ONE.D64");
    disk_is("TEST DISK");
    CHECK(step_max_us < 20000, "a step of core 0 takes %u us", step_max_us);
}

static void skipped(const char *want) {
    CHECK(!strcmp(skips, want), "left out: '%s', expected '%s'", skips, want);
    skips[0] = '\0';
}

// Damaged images in a set: left out, with the next good one in the drive.
static void t_swap_damaged(void) {
    start(0);
    cd("SETS/SIX 1.D64", S_OK);
    swap_to("/SETS/Six 4.d64");
    skipped("71 Six 2.d64;71 Six 3.d64;");
    expect_status(8, S_OK);
    load_ok("PART", game, sizeof(game), 0xC000);
    swap_to("/SETS/Six 5.d64");
    skipped("");
    swap_to("/SETS/Six 1.d64");  // over the end of the set
    skipped("71 Six 6.d64;");
    // No other one is good: once around, and the disk stays with its files.
    cd("SETS/BAD 1.D64", S_OK);
    CHECK(openi(8, 2, "PART", 4) == K_OK && swap_disk(), "OPEN 2 and a press");
    swapped("/SETS/BAD 1.D64");
    skipped("71 Bad 2.d64;");
    talk(8);
    tksa(0x62);
    CHECK(acptr() == game[0], "the file goes on");
    untlk();
    clsei(8, 2);
    swap_to("/SETS/BAD 1.D64");
    skipped("71 Bad 2.d64;");

    // An image that the card cannot read: 20 when it is opened ...
    bad_disk = "/SETS/Six 5.d64";
    cd("SETS/SIX 4.D64", S_OK);
    swap_to("/SETS/Six 1.d64");
    skipped("20 Six 5.d64;71 Six 6.d64;");
    // ... or in the middle of the copy, when the old disk is gone already.
    bad_disk = NULL;
    cd("SETS/SIX 4.D64", S_OK);
    CHECK(swap_disk(), "a press");
    for (unsigned i = 0; i < 1000 && !(dc.state == DRIVE_CARD_COPY && dc.copied > 20000); i++) {
        cpu(1000);
    }
    bad_disk = "/SETS/Six 5.d64";
    swapped("/SETS/Six 1.d64");
    skipped("20 Six 5.d64;71 Six 6.d64;");
    // The same with a set of two: the disk from before comes back.
    bad_disk = NULL;
    cd("SETS/DUO SIDE A.D64", S_OK);
    CHECK(swap_disk(), "a press");
    for (unsigned i = 0; i < 1000 && !(dc.state == DRIVE_CARD_COPY && dc.copied > 20000); i++) {
        cpu(1000);
    }
    bad_disk = "/SETS/Duo side B.d64";
    swapped("/SETS/Duo Side A.d64");
    skipped("20 Duo side B.d64;");
    // No disk after a CD: that failed so: a press tries that one, then goes on.
    bad_disk = NULL;
    CHECK(k_command(8, "CD:SETS/SIX 4.D64") == K_OK, "CD:");
    for (unsigned i = 0; i < 1000 && !(dc.state == DRIVE_CARD_COPY && dc.copied > 20000); i++) {
        cpu(1000);
    }
    bad_disk = "/SETS/SIX 4.D64";
    expect_status(8, S_READ);
    CHECK(!dos.img, "no disk");
    swap_to("/SETS/Six 5.d64");
    skipped("20 SIX 4.D64;");
    // The card out while a damaged one is left out: no endless search.
    bad_disk = NULL;
    cd("SETS/SIX 1.D64", S_OK);
    CHECK(swap_disk(), "a press");
    for (unsigned i = 0; i < 1000 && !dc.skipped; i++) {
        cpu(1000);
    }
    take_out();
    swapped("/SETS/SIX 1.D64");
    skipped("71 Six 2.d64;");
    CHECK(!hung && !mount_posted && step_max_us < 300000, "a step of core 0 takes %u us", step_max_us);
}

// What a program sees: it loads from disk 1, waits for disk 2, loads from it.
static void t_swap_program(void) {
    start(0);
    cd("SETS/QUEST (DISK 1).D64", S_OK);
    load_ok("PART ONE", game, sizeof(game), 0xC000);
    CHECK(k_load(8, "PART TWO", true) == K_NOT_FOUND, "disk 2 is not in");
    expect_status(8, S_NOT_FOUND);
    // At the prompt: the FILE NOT FOUND has left no UNTALK on the bus.
    CHECK(k_load(8, "PART TWO", true) == K_NOT_FOUND, "disk 2 is still not in");
    swap_to("/SETS/Quest (Disk 2).d64");
    printf("    a swap takes %u ms\n", (now - swap_took) / 1000u);
    expect_status(8, S_NOT_FOUND);  // of the last access, as on a real drive
    static char lines[60][40];
    CHECK(k_load(8, "$", false) == K_OK && listing(lines, 60) == 4 && strstr(lines[0], "01 2A"), "the new ID: %s", lines[0]);
    load_ok("PART TWO", exact, sizeof(exact), 0x2000);
    // LOAD"*" is the first file again, not the last one of the old disk.
    swap_to("/SETS/Quest (Disk 10).d64");
    load_ok("*", hello, sizeof(hello), 0x0801);
    // The program asks again and again, and the key comes at any moment of it.
    unsigned tries = 0;
    for (uint32_t at = 0; at < 120000; at += 7919) {
        cd("/SETS/QUEST (DISK 1).D64", S_OK);
        press_at = now + 1000 + at;
        int r;
        do {
            r = k_load(8, "PART TWO", true);
            tries++;
        } while (r == K_NOT_FOUND && tries < 1000);
        CHECK(r == K_OK && loaded(exact, sizeof(exact), 0x2000), "a key after %u us: error %d", at, r);
        expect_status(8, S_OK);
    }
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
}

// The key in the middle of a transfer: it waits, and nothing is torn.
static void t_swap_busy(void) {
    unsigned n = 0;
    for (uint32_t at = 1000; at < 6200000; at += 611953, n++) {
        start(0);
        cd("SETS/QUEST (DISK 1).D64", S_OK);
        press_at = now + at;
        load_ok("PART ONE", game, sizeof(game), 0xC000);
        swapped("/SETS/Quest (Disk 2).d64");
        load_ok("PART TWO", exact, sizeof(exact), 0x2000);
    }
    // A second press while the first one waits is refused, one during the
    // copy counts.
    start(0);
    cd("SETS/QUEST (DISK 1).D64", S_OK);
    CHECK(openi(8, 2, "PART ONE", 8) == K_OK, "OPEN 2");
    CHECK(swap_disk() && !swap_disk(), "two presses with a file open");
    cpu(100000);
    CHECK(swap_seq != swap_taken, "it waits");
    clsei(8, 2);
    cpu(10000);
    CHECK(swap_seq == swap_taken && dos.mount_pending && swap_disk(), "another press during the copy");
    swapped("/SETS/Quest (Disk 10).d64");

    // A file that stays open: GET# from it every 0.9 s keeps the disk; after
    // 1 s without any, the disk is changed, and the file ends with 29.
    start(0);
    cd("SETS/QUEST (DISK 1).D64", S_OK);
    CHECK(openi(8, 2, "PART ONE", 8) == K_OK, "OPEN 2");
    CHECK(swap_disk(), "a press");
    for (unsigned i = 0; i < 4; i++) {
        talk(8);
        tksa(0x62);
        const uint8_t b = acptr();
        untlk();
        CHECK(b == game[i], "GET# while a swap waits");
        cpu(900000);
    }
    CHECK(swap_seq != swap_taken, "it waits");
    swapped("/SETS/Quest (Disk 2).d64");
    for (unsigned i = 0; i < 2; i++) {
        st = 0;
        talk(8);
        tksa(0x62);
        (void)acptr();
        CHECK(st & 0x02, "GET# from a file of the old disk: ST %02x", st);
        untlk();
        expect_status(8, "29,DISK ID MISMATCH,00,00\r");
    }
    load_ok("PART TWO", exact, sizeof(exact), 0x2000);
    clsei(8, 2);
    CHECK(openi(8, 2, "HELLO", 5) == K_OK && dos.ch[2].kind == DOS_CH_FILE, "the channel can be used again");

    // No next disk: an open file goes on.
    start(0);
    cd("SETS/ZORK.D64", S_OK);
    CHECK(openi(8, 2, "PART", 4) == K_OK && swap_disk(), "OPEN 2 and a press");
    cpu(1100000);
    CHECK(swap_seq == swap_taken, "the swap is over");
    talk(8);
    tksa(0x62);
    CHECK(acptr() == game[0], "the file goes on");
    untlk();

    // CD: while a swap is under way: the program's disk wins, in any phase.
    for (uint32_t at = 0; at < 130000; at += 9973) {
        start(0);
        cd("SETS/QUEST (DISK 1).D64", S_OK);
        CHECK(swap_disk(), "a press");
        cpu(at + 1);
        cd("/GAMES/OTHER.D64", S_OK);
        disk_is("OTHER DISK");
        CHECK(k_command(8, "CD:/ONE.D64") == K_OK && swap_disk(), "CD:, then a press");
        load_ok("*", hello, sizeof(hello), 0x0801);
        swapped("/ONE.D64");
    }
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
}

// The card out, and a reset.
static void t_swap_card(void) {
    start(0);
    cd("SETS/QUEST (DISK 1).D64", S_OK);
    take_out();
    cpu(100000);
    swap_to("/SETS/QUEST (DISK 1).D64");  // no card: the disk stays
    load_ok("PART ONE", game, sizeof(game), 0xC000);
    insert(1);  // a card without that folder
    cpu(100000);
    swap_to("/SETS/QUEST (DISK 1).D64");
    insert(0);
    cpu(100000);
    lcard.removed = true;  // as the card detect says it
    swap_to("/SETS/Quest (Disk 2).d64");
    // Out in the middle of the copy: no disk. With the card back, the next
    // press puts in the one that failed.
    pull_after = 5;
    CHECK(swap_disk(), "a press");
    cpu(300000);
    CHECK(pull_after == 0 && !dos.img && !dos.mount_pending, "no disk");
    CHECK(k_load(8, "*", true) == K_NOT_FOUND, "LOAD without a disk");
    expect_status(8, S_NOT_READY);
    insert(0);
    cpu(100000);
    swap_to("/SETS/Quest (Disk 10).d64");
    // A reset while a swap waits for a file: the disk stays.
    CHECK(openi(8, 2, "HELLO", 5) == K_OK && swap_disk(), "a press with a file open");
    (void)reset_in(op_cd_none, 1000, 1000);
    cpu(1500000);
    CHECK(!strcmp(dc.image, "/SETS/Quest (Disk 10).d64") && swap_seq == swap_taken, "the swap is dropped: %s", dc.image);
    // A reset in the middle of a swap: it goes on, and the drive works.
    for (uint32_t at = 1; at < 130000; at += 9973) {
        start(0);
        cd("SETS/QUEST (DISK 1).D64", S_OK);
        CHECK(swap_disk(), "a press");
        cpu(5);
        (void)reset_in(op_cd_none, at, 1000);
        expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
        cpu(200000);
        disk_is("SWAP");
        CHECK(!strcmp(dc.image, "/SETS/Quest (Disk 2).d64"), "the disk: %s", dc.image);
        swap_to("/SETS/Quest (Disk 10).d64");
        CHECK(!hung && !mount_posted, "a wait hung");
    }
}

static void op_cd(void);
static void op_scan(void);
static void op_list(void);

#define S_VERSION "73,COMPACT 64 DOS V0.1,00,00\r"

// The launcher starts a program: a reset of the C64, then its disk.
static void launch(const char *path) {
    (void)reset_in(op_cd_none, 1000, 1000);
    insert_disk(path);
    cpu(5);
}

// The disk of a program that the launcher starts.
static void t_launch(void) {
    // The program's first access, at any time of the copy, waits for the disk.
    // No CD: has been sent, and the swap key works.
    for (uint32_t at = 1; at < 130000; at += 9973) {
        start(0);
        launch("/Sets/QUEST (DISK 1).D64");
        cpu(at);
        load_ok("PART ONE", game, sizeof(game), 0xC000);
        CHECK(!strcmp(dc.folder, ""), "the folder stays");
        swap_to("/Sets/Quest (Disk 2).d64");
        load_ok("PART TWO", exact, sizeof(exact), 0x2000);
    }
    start(0);
    launch("Names/Na\xC3\xAFve.d64");  // as `run` may have it: no slash, UTF-8
    expect_status(8, S_VERSION);          // as after any reset
    disk_is("FULL");
    CHECK(!strcmp(dc.image, "/Names/Na\xC3\xAFve.d64"), "the disk: %s", dc.image);

    // No image: the drive keeps what it has, and the program can use it.
    static const char *const bad[] = {"/short.d64", "/noBAM.d64", "/missing.d64", "/notes.txt", "/Games"};
    for (unsigned i = 0; i < sizeof(bad) / sizeof(bad[0]); i++) {
        start(0);
        cd("GAMES/OTHER.D64", S_OK);
        launch(bad[i]);
        expect_status(8, S_VERSION);
        disk_is("OTHER DISK");
        CHECK(!strcmp(dc.image, "/GAMES/OTHER.D64") && !strcmp(dc.folder, ""), "%s: %s", bad[i], dc.image);
    }
    static char longer[300];
    memset(longer, 'x', sizeof(longer) - 1);
    insert_disk(longer);
    cpu(100000);
    disk_is("OTHER DISK");
    take_out();  // after the program was read
    cpu(100000);
    launch("/One.d64");
    disk_is("OTHER DISK");
    // Out in the middle of the copy: no disk, and nothing hangs.
    insert(0);
    cpu(100000);
    pull_after = 5;
    launch("/One.d64");
    CHECK(k_load(8, "*", true) == K_NOT_FOUND && !pull_after && !dos.img, "LOAD without a disk");
    expect_status(8, S_NOT_READY);

    // The launch resets the C64 in the middle of a CD: or a listing: the
    // program gets its own disk, not that of the old CD:.
    void (*const ops[])(void) = {op_cd, op_scan, op_list};
    unsigned runs = 0, pending = 0;
    for (unsigned k = 0; k < 3; k++) {
        for (uint32_t after = 500; after < 300000; after += 7919) {
            start(0);
            core1_away = runs % 2;
            core0_late = 20000;
            if (!reset_in(ops[k], after, 1000)) {
                break;
            }
            runs++;
            pending += mount_posted;
            insert_disk("/Sets/QUEST (DISK 1).D64");
            cpu(150000);  // core 0 ends the old CD: first; the model of the C64 waits only 200 ms
            load_ok("HELLO", hello, sizeof(hello), 0x0801);
            CHECK(!strcmp(dc.image, "/Sets/QUEST (DISK 1).D64") && !hung && !mount_posted, "the disk: %s", dc.image);
        }
    }
    printf("    %u resets, %u with a request on core 0\n", runs, pending);
    CHECK(runs > 20 && pending > 5, "%u resets, %u in a request", runs, pending);
    // Another reset (the button) while the disk is copied: it goes in.
    for (uint32_t at = 1; at < 130000; at += 9973) {
        start(0);
        launch("/Sets/QUEST (DISK 1).D64");
        (void)reset_in(op_cd_none, at, 1000);
        cpu(200000);
        load_ok("HELLO", hello, sizeof(hello), 0x0801);
    }
    // ... and before core 1 has even taken it.
    start(0);
    dos.can_mount = false;  // so it refuses it
    insert_disk("/Sets/QUEST (DISK 1).D64");
    cpu(100);
    CHECK(insert_seq != insert_taken, "core 1 has not taken it");
    (void)reset_in(op_cd_none, 1, 1000);
    dos.can_mount = true;
    cpu(5);
    disk_is("SWAP");
    CHECK(!strcmp(dc.image, "/Sets/QUEST (DISK 1).D64"), "the disk: %s", dc.image);

    // A CD: of the program, or the swap key, at once: it comes after it.
    for (uint32_t at = 1; at < 130000; at += 9973) {
        start(0);
        launch("/Sets/QUEST (DISK 1).D64");
        cpu(at);
        cd("GAMES/OTHER.D64", S_OK);
        disk_is("OTHER DISK");
        start(0);
        launch("/Sets/QUEST (DISK 1).D64");
        cpu(at);
        swap_to("/Sets/Quest (Disk 2).d64");
    }
    // The drive is switched off: no answer. Once it is on, the disk is in.
    start(0);
    dos.device = 0;
    launch("/Sets/QUEST (DISK 1).D64");
    cpu(300000);
    CHECK(k_load(8, "$", false) == K_NOT_PRESENT, "switched off");
    dos.device = 9;
    CHECK(k_load(9, "PART ONE", true) == K_OK && !strcmp(dc.image, "/Sets/QUEST (DISK 1).D64"), "switched on: %s",
          dc.image);
    CHECK(iec.stats.frame_errors == 0 && !hung, "frame errors %u, hung %d", (unsigned)iec.stats.frame_errors, hung);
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

static void op_list(void) { (void)k_load(8, "$//MANY", false); }

// A reset in a listing of the card, and then another one, or a CD:.
static void t_reset_in_listing(void) {
    unsigned runs = 0, pending = 0;
    for (uint32_t after = 500;; after += after < 100000 ? 2999 : 999983) {
        start(0);
        core1_away = runs % 2;
        core0_late = 20000;
        if (!reset_in(op_list, after, 1000)) {
            break;
        }
        runs++;
        pending += mount_posted;
        expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
        if (runs % 3 == 0) {
            cd("GAMES/OTHER.D64", S_OK);
            disk_is("OTHER DISK");
        } else if (runs % 3 == 1) {
            disk_is("TEST DISK");
        }
        CHECK(card_dir("$//GAMES") == 4 && strstr(card_lines[0], "GAMES"), "another listing: %s", card_lines[0]);
        CHECK(resets == 1 && !hung && !mount_posted && iec.stats.frame_errors == 0, "%u resets, %u frame errors", resets,
              (unsigned)iec.stats.frame_errors);
    }
    printf("    %u resets, %u with the listing on core 0\n", runs, pending);
    CHECK(runs > 20 && pending > 5, "%u resets, %u in a listing", runs, pending);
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

#ifndef DRIVE_SD_TEST_NO_MAIN  // drive_save_test.c includes this file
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
        {"folders of the card", t_card_listing},
        {"folders of the card, busy", t_card_listing_busy},
        {"swap: the disks of a set", t_swap_sets},
        {"swap: damaged images", t_swap_damaged},
        {"swap: a program on two disks", t_swap_program},
        {"swap: transfers, open files, CD:", t_swap_busy},
        {"swap: the card out, resets", t_swap_card},
        {"the disk of a program from the launcher", t_launch},
        {"reset in a listing", t_reset_in_listing},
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
#endif
