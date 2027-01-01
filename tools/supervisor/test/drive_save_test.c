// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of writing to the virtual drive's .d64 images (#99), in two parts:
//
// - From the C64: SAVE, files with PRINT# and the commands on the serial bus,
//   with the C64, the two cores and the card of drive_sd_test.c, which is
//   included here. Resets, cards pulled out, read-only disks.
// - Without the bus, as that is slow: many random changes to one image, with the
//   supply cut or the card gone at each write to the card; and damaged images.
//
// After each of them, disk_read_back() below looks at the image on the card. It
// is written for this test and shares nothing with the firmware: its own table of
// the tracks, and its own walk through the directory, the files and the BAM.

#define DRIVE_SD_TEST_NO_MAIN
#include "drive_sd_test.c"

#include <strings.h>

#include "fatfs/diskio.h"

static dos_writer_t writer;

// ---- The independent look at an image ----

#define MAX_FILES 200
typedef struct {
    char name[17];
    uint8_t type;      // the type byte of the directory
    uint16_t blocks;   // as the directory says
    unsigned sectors;  // as the chain is
    unsigned len;
    uint8_t *data;
} ffile_t;

typedef struct {
    char error[120];   // "" for a good disk
    ffile_t f[MAX_FILES];
    unsigned n;
    unsigned free_blocks, lost;  // lost: taken in the BAM, without a file
    char name[17], id[3];
} fdisk_t;

static void disk_free(fdisk_t *d) {
    for (unsigned i = 0; i < d->n; i++) {
        free(d->f[i].data);
    }
    d->n = 0;
}

static const uint8_t zone[36] = {0,  21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21, 21,
                                 19, 19, 19, 19, 19, 19, 19, 18, 18, 18, 18, 18, 18, 17, 17, 17, 17, 17};

static int place(unsigned t, unsigned s) {
    if (t < 1 || t > 35 || s >= zone[t]) {
        return -1;
    }
    int n = 0;
    while (--t) {
        n += zone[t];
    }
    return n + (int)s;
}

static void bad(fdisk_t *d, const char *fmt, ...) {
    if (!d->error[0]) {
        va_list a;
        va_start(a, fmt);
        vsnprintf(d->error, sizeof(d->error), fmt, a);
        va_end(a);
    }
}

static void disk_read_back(const uint8_t *img, fdisk_t *d) {
    static uint8_t owner[683], content[683 * 254];
    memset(owner, 0, sizeof(owner));
    memset(d, 0, sizeof(*d));
    const uint8_t *bam = &img[256 * place(18, 0)];
    owner[place(18, 0)] = 1;
    memcpy(d->name, &bam[0x90], 16);
    memcpy(d->id, &bam[0xA2], 2);
    unsigned t = 18, s = 1;
    while (t) {
        const int at = place(t, s);
        if (at < 0 || owner[at]) {
            bad(d, "the directory goes to %u/%u", t, s);
            return;
        }
        owner[at] = 1;
        const uint8_t *sect = &img[256 * at];
        for (const uint8_t *e = sect; e < sect + 256; e += 32) {
            if (!e[2]) {
                continue;
            }
            if (d->n == MAX_FILES) {
                bad(d, "more files than a directory has");
                return;
            }
            ffile_t *f = &d->f[d->n++];
            f->type = e[2];
            f->blocks = (uint16_t)(e[30] + 256 * e[31]);
            for (unsigned i = 0; i < 16 && e[5 + i] != 0xA0; i++) {
                f->name[i] = (char)e[5 + i];
            }
            if (!(e[2] & 0x80)) {
                bad(d, "\"%s\" is not closed", f->name);
                continue;
            }
            unsigned ft = e[3], fs = e[4];
            while (1) {
                const int p = place(ft, fs);
                if (p < 0 || owner[p]) {
                    bad(d, "\"%s\" goes to %u/%u, which %s", f->name, ft, fs, p < 0 ? "is not there" : "has an owner");
                    break;
                }
                owner[p] = 1;
                f->sectors++;
                const uint8_t *b = &img[256 * p];
                const unsigned k = b[0] ? 254 : b[1] ? b[1] - 1u : 0u;
                memcpy(&content[f->len], b + 2, k);
                f->len += k;
                if (!b[0]) {
                    break;
                }
                ft = b[0];
                fs = b[1];
            }
            f->data = malloc(f->len + 1);
            memcpy(f->data, content, f->len);
            for (unsigned i = 0; i + 1 < d->n; i++) {
                if (!strcmp(d->f[i].name, f->name)) {
                    bad(d, "two files \"%s\"", f->name);
                }
            }
        }
        t = sect[0];
        s = sect[1];
    }
    for (t = 1; t <= 35; t++) {
        unsigned count = 0;
        for (s = 0; s < 24; s++) {
            const bool is_free = bam[4 * t + 1 + s / 8] >> (s & 7) & 1;
            if (s >= zone[t]) {
                if (is_free) {
                    bad(d, "the BAM has a sector %u/%u", t, s);
                }
                continue;
            }
            const bool used = owner[place(t, s)];
            count += is_free;
            if (is_free && used) {
                bad(d, "%u/%u is used and free", t, s);
            }
            d->lost += !is_free && !used;
        }
        if (bam[4 * t] != count) {
            bad(d, "track %u has %u free sectors, the BAM says %u", t, count, bam[4 * t]);
        }
        d->free_blocks += t == 18 ? 0 : count;
    }
}

// The disk of make_disk() without its oddities: OPEN is closed, and the sector
// of the scratched file is free.
static void good_disk(void) {
    make_disk();
    sec(18, 1)[32 * 7 + 2] = 0x82;
    const uint8_t *gone = &sec(18, 1)[32 * 4];
    uint8_t *bam = sec(18, 0);
    bam[4 * gone[3]]++;
    bam[4 * gone[3] + 1 + gone[4] / 8] |= (uint8_t)(1u << gone[4] % 8);
}

// ---- Part 1: from the C64 ----

static uint8_t from_card[D64_MAX_SECTORS * 257u];
static unsigned card_file(const char *path) {  // without the driver's model in between
    static FATFS fs;
    c64sd_blockdev_t d = {in_slot ? &slot : &cards[0], NULL, rd_read, rd_write, rd_blocks, false};
    f_unmount("");
    c64sd_disk_attach(&d);
    FIL f;
    UINT n = 0;
    CHECK(f_mount(&fs, "", 1) == FR_OK && f_open(&f, path, FA_READ) == FR_OK &&
              f_read(&f, from_card, sizeof(from_card), &n) == FR_OK && f_close(&f) == FR_OK, "read %s", path);
    f_unmount("");
    c64sd_disk_attach(NULL);
    lcard.mounted = false;  // the firmware starts the card again
    lcard.generation++;
    return n;
}
static void change_card(const char *path, unsigned at, uint8_t value, bool read_only) {
    static FATFS fs;
    c64sd_blockdev_t d = {&slot, NULL, rd_read, rd_write, rd_blocks, false};
    f_unmount("");
    c64sd_disk_attach(&d);
    FIL f;
    UINT n = 0;
    CHECK(f_mount(&fs, "", 1) == FR_OK && f_open(&f, path, FA_READ | FA_WRITE) == FR_OK &&
              f_lseek(&f, at) == FR_OK && f_write(&f, &value, 1, &n) == FR_OK && f_close(&f) == FR_OK, "change %s", path);
    if (read_only) {  // the attribute, without f_chmod(), which the firmware's FatFs does not have
        char name[11];
        memcpy(name, "WORK    D64", 11);
        unsigned found = 0;
        for (uint32_t i = 0; i + 32 <= 512u * slot.blocks && !found; i += 32) {
            if (!memcmp(slot.mem + i, name, 11)) {
                slot.mem[i + 11] |= 1;
                found++;
            }
        }
        CHECK(found == 1, "the directory entry");
    }
    f_unmount("");
    c64sd_disk_attach(NULL);
    lcard.mounted = false;
    lcard.generation++;
}

static uint8_t clean_card[2][80000u * 512u];
static fdisk_t fd;

// A drive that can write, the card as it was made, and Work.d64 in it.
static void begin(void) {
    for (unsigned i = 0; i < 2; i++) {
        memcpy(cards[i].mem, clean_card[i], 512u * cards[i].blocks);
        cards[i].kind = MODEL_SDHC;
    }
    start(0);
    dos_set_writer(&dos, &writer);
    hang_us = 3000000;
    cd("WORK.D64", S_OK);
}

static const ffile_t *on_card(const char *name) {
    disk_free(&fd);
    card_file("/Work.d64");
    disk_read_back(from_card, &fd);
    CHECK(!fd.error[0], "the disk: %s", fd.error);
    for (unsigned i = 0; i < fd.n; i++) {
        if (!strcmp(fd.f[i].name, name)) {
            return &fd.f[i];
        }
    }
    return NULL;
}

static void is_on_card(const char *name, uint8_t type, const void *data, unsigned len) {
    const ffile_t *f = on_card(name);
    CHECK(f && f->type == type && f->len == len && !memcmp(f->data, data, len) && f->blocks == f->sectors,
          "%s on the card: %s, %u bytes of %u, %u blocks", name, f ? "there" : "missing", f ? f->len : 0, len,
          f ? f->blocks : 0);
}

static int save(const char *name, const uint8_t *prg, unsigned len) {
    const unsigned at = prg[0] | prg[1] << 8;
    memcpy(&mem[at], prg + 2, len - 2);
    return k_save(8, name, (uint16_t)at, (uint16_t)(at + len - 2));
}
#define SAVE_OK(name, prg) CHECK(save(name, prg, sizeof(prg)) == K_OK && !(st & 0x83), "SAVE\"%s\": ST $%02X", name, st)

static void send(unsigned sa, const void *data, unsigned len) {  // PRINT#, with CLRCHN at the end
    st = 0;
    listn(8);
    secnd((uint8_t)(0x60 | sa));
    for (unsigned i = 0; i < len; i++) {
        ciout(((const uint8_t *)data)[i]);
    }
    unlsn();
}
static void open_ch(unsigned sa, const char *name) { CHECK(openi(8, (uint8_t)sa, name, (unsigned)strlen(name)) == K_OK, "OPEN %s", name); }

static void w_save(void) {
    begin();
    static uint8_t a[2 + 1200], b[256], c[255], d[3], e[40000];
    fill(a, sizeof(a), 0x1000, 21);
    fill(b, sizeof(b), 0x2000, 22);
    fill(c, sizeof(c), 0x2000, 23);
    fill(d, sizeof(d), 0x2000, 24);
    fill(e, sizeof(e), 0x2000, 25);
    const uint32_t t0 = now;
    SAVE_OK("NEW", a);
    printf("    SAVE of %u bytes takes %u ms\n", (unsigned)sizeof(a), (now - t0) / 1000u);
    expect_status(8, S_OK);
    load_ok("NEW", a, sizeof(a), 0x1000);
    is_on_card("NEW", 0x82, a, sizeof(a));
    SAVE_OK("B256", b);
    SAVE_OK("B255", c);
    SAVE_OK("B3", d);
    SAVE_OK("EXACT2", exact);  // 254 bytes: one sector, full
    SAVE_OK("LARGE", e);
    expect_status(8, S_OK);
    is_on_card("B256", 0x82, b, sizeof(b));
    is_on_card("B255", 0x82, c, sizeof(c));
    is_on_card("B3", 0x82, d, sizeof(d));
    is_on_card("EXACT2", 0x82, exact, sizeof(exact));
    is_on_card("LARGE", 0x82, e, sizeof(e));
    is_on_card("GAME", 0x82, game, sizeof(game));
    CHECK(fd.lost == 0, "%u sectors lost", fd.lost);
    load_ok("LARGE", e, sizeof(e), 0x2000);

    // A file that is there, and the replacement.
    CHECK(save("NEW", c, sizeof(c)) == K_OK && st & 0x80, "SAVE over a file: ST $%02X", st);
    expect_status(8, "63,FILE EXISTS,00,00\r");
    is_on_card("NEW", 0x82, a, sizeof(a));
    SAVE_OK("@:NEW", c);
    expect_status(8, S_OK);
    is_on_card("NEW", 0x82, c, sizeof(c));
    SAVE_OK("@0:NEW", a);
    is_on_card("NEW", 0x82, a, sizeof(a));
    SAVE_OK("@:NOT THERE YET", d);
    is_on_card("NOT THERE YET", 0x82, d, sizeof(d));
    SAVE_OK("0:A NAME OF MORE THAN 16", d);
    is_on_card("A NAME OF MORE T", 0x82, d, sizeof(d));
    load_ok("A NAME OF MORE THAN 16", d, sizeof(d), 0x2000);
    CHECK(fd.lost == 0, "%u sectors lost", fd.lost);

    // After a reset, and as another drive would read the card.
    k_command(8, "UI");
    cd("ONE.D64", S_OK);
    cd("WORK.D64", S_OK);
    load_ok("LARGE", e, sizeof(e), 0x2000);
    CHECK(!hung && iec.stats.frame_errors == 0 && slot.violations == 0, "the bus and the card: %s", slot.first_violation);
}

static void refused(const char *name, const char *status) {
    CHECK(save(name, tiny, sizeof(tiny)) == K_OK && st & 0x80, "SAVE\"%s\": ST $%02X", name, st);
    char s[64];
    k_status(8, s, sizeof(s));
    CHECK(!strcmp(s, status), "SAVE\"%s\": \"%s\", expected \"%s\"", name, s, status);
}

static void w_errors(void) {
    begin();
    cd("ONE.D64", S_OK);  // has a file that was not closed
    CHECK(k_load(8, "OPEN", true) == K_NOT_FOUND, "a file without an end");
    expect_status(8, "60,WRITE FILE OPEN,00,00\r");
    open_ch(2, "OPEN,P,M");
    expect_status(8, S_OK);
    clsei(8, 2);
    cd("WORK.D64", S_OK);
    refused("N*", "33,SYNTAX ERROR,00,00\r");
    refused("WHAT?", "33,SYNTAX ERROR,00,00\r");
    refused("0:", "34,SYNTAX ERROR,00,00\r");
    refused("1:NEW", S_NOT_READY);
    refused("@:NOTES", S_TYPE);          // a SEQ file
    refused("@:LOCKED", "26,WRITE PROTECT ON,00,00\r");
    refused("HELLO,A", "63,FILE EXISTS,00,00\r");  // SAVE is always a new file
    // Files on channels: the one that is not open, and open twice.
    k_status(8, (char[64]){0}, 64);
    send(5, "X", 1);
    CHECK(st & 0x80, "PRINT# without a file: ST $%02X", st);
    expect_status(8, "61,FILE NOT OPEN,00,00\r");
    open_ch(2, "LOG,S,W");
    open_ch(3, "LOG,S,W");
    expect_status(8, "60,WRITE FILE OPEN,00,00\r");
    open_ch(3, "@:HELLO,P,W");
    CHECK(k_load(8, "HELLO", true) == K_NOT_FOUND, "a file that is being replaced");
    expect_status(8, "60,WRITE FILE OPEN,00,00\r");
    open_ch(4, "GAME,P,R");
    open_ch(5, "@:GAME,P,W");
    expect_status(8, "60,WRITE FILE OPEN,00,00\r");
    open_ch(6, "DATA,L,W");
    expect_status(8, S_TYPE);
    // Reading from a file that is written, and writing to one that is read.
    open_ch(4, "GAME,P,R");
    send(4, "X", 1);
    CHECK(st & 0x80, "PRINT# to a file for reading: ST $%02X", st);
    // Two files at a time, in turns; CLOSE 15 closes them all, as on a 1541.
    static uint8_t x[3000], y[3000];
    fill(x, sizeof(x), 1, 31);
    fill(y, sizeof(y), 2, 32);
    for (unsigned i = 0; i < 3000; i += 500) {
        send(2, x + i, 500);
        send(3, y + i, 500);
    }
    clsei(8, 15);
    expect_status(8, "61,FILE NOT OPEN,00,00\r");
    is_on_card("LOG", 0x81, x, sizeof(x));
    is_on_card("HELLO", 0x82, y, sizeof(y));
    CHECK(fd.lost == 0, "%u sectors lost", fd.lost);
    // Append, also over the end of a sector.
    open_ch(2, "LOG,S,A");
    expect_status(8, S_OK);
    send(2, y, 100);
    clsei(8, 2);
    open_ch(2, "0:LOG,A");
    send(2, y + 100, 2900);
    clsei(8, 2);
    expect_status(8, S_OK);
    static uint8_t both[6000];
    memcpy(both, x, 3000);
    memcpy(both + 3000, y, 3000);
    is_on_card("LOG", 0x81, both, sizeof(both));
    open_ch(2, "NONE,S,A");
    expect_status(8, S_NOT_FOUND);
    // Nothing written: a carriage return, as on a 1541.
    open_ch(2, "EMPTY,S,W");
    clsei(8, 2);
    is_on_card("EMPTY", 0x81, "\r", 1);
    // A second OPEN on the channel closes the first file.
    open_ch(2, "FIRST,U,W");
    send(2, "ABC", 3);
    open_ch(2, "SECOND,S,W");
    send(2, "DEF", 3);
    clsei(8, 2);
    is_on_card("FIRST", 0x83, "ABC", 3);
    is_on_card("SECOND", 0x81, "DEF", 3);
    CHECK(fd.lost == 0 && !hung, "%u sectors lost", fd.lost);
}

static void command_is(const char *cmd, const char *status) {
    CHECK(k_command(8, cmd) == K_OK, "PRINT#15,\"%s\"", cmd);
    char s[64];
    k_status(8, s, sizeof(s));
    CHECK(!strcmp(s, status), "%s: \"%s\", expected \"%s\"", cmd, s, status);
}

static void w_commands(void) {
    begin();
    command_is("S:HELLO", "01, FILES SCRATCHED,01,00\r");
    CHECK(!on_card("HELLO") && on_card("GAME"), "HELLO is gone, GAME is there");
    command_is("S:HELLO", "01, FILES SCRATCHED,00,00\r");
    command_is("S0:T*,0:ONE,EXACT,LOCKED", "01, FILES SCRATCHED,05,00\r");  // TINY TWO TOOLS ONE EXACT
    CHECK(!on_card("TWO") && on_card("LOCKED") && fd.n == 4, "%u files left", fd.n);
    CHECK(fd.lost == 0, "%u sectors lost", fd.lost);
    command_is("S:*=S", "30,SYNTAX ERROR,00,00\r");
    command_is("S", "34,SYNTAX ERROR,00,00\r");
    command_is("S:", "34,SYNTAX ERROR,00,00\r");
    command_is("S1:GAME", S_NOT_READY);
    command_is("S:NOTHING,NOTHING,NOTHING,NOTHING,NOTHING,GAME", "32,SYNTAX ERROR,00,00\r");
    command_is("R:GAME 2=GAME", S_OK);
    command_is("RENAME0:GAME 3=0:GAME 2", S_OK);
    is_on_card("GAME 3", 0x82, game, sizeof(game));
    command_is("R:NOTES=GAME 3", "63,FILE EXISTS,00,00\r");
    command_is("R:X=NONE", S_NOT_FOUND);
    command_is("R:X*=NOTES", "33,SYNTAX ERROR,00,00\r");
    command_is("R:X=N*", "33,SYNTAX ERROR,00,00\r");
    command_is("R:X", "30,SYNTAX ERROR,00,00\r");
    command_is("R:=NOTES", "34,SYNTAX ERROR,00,00\r");
    command_is("V", S_OK);
    command_is("C:COPY=NOTES", "31,SYNTAX ERROR,00,00\r");
    is_on_card("NOTES", 0x81, tiny, sizeof(tiny));
    command_is("N:", "34,SYNTAX ERROR,00,00\r");
    command_is("N:EMPTY,X", "30,SYNTAX ERROR,00,00\r");
    command_is("N0:FRESH,Z9", S_OK);
    CHECK(!on_card("NOTES") && fd.n == 0 && fd.free_blocks == 664 && !fd.lost && !strcmp(fd.id, "Z9"),
          "%u files, %u free, ID %s", fd.n, fd.free_blocks, fd.id);
    command_is("N:AGAIN", S_OK);
    (void)on_card("");
    CHECK(!strcmp(fd.id, "Z9") && !strncmp(fd.name, "AGAIN\xA0", 6), "name %s, ID %s", fd.name, fd.id);
    disk_is("AGAIN");

    // The sectors of a file as a 1541 lays them out on an empty disk.
    static uint8_t prg[22 * 254];
    fill(prg, sizeof(prg), 0x1000, 41);
    SAVE_OK("LAYOUT", prg);
    is_on_card("LAYOUT", 0x82, prg, sizeof(prg));
    static const uint8_t want[22] = {0, 10, 20, 8, 18, 6, 16, 4, 14, 2, 12, 1, 11, 3, 13, 5, 15, 7, 17, 9, 19, 7};
    const uint8_t *e = &from_card[256 * place(18, 1)];
    unsigned t = e[3], s = e[4];
    for (unsigned i = 0; i < 22; i++) {
        CHECK(t == (i < 21 ? 17u : 16u) && s == want[i], "block %u is at %u/%u", i, t, s);
        const uint8_t *b = &from_card[256 * place(t, s)];
        t = b[0];
        s = b[1];
    }
    // ... and the directory: 1, 4, 7, 10, 13, 16, 2, 5 ...; all 144 entries.
    static const uint8_t dirs[] = {1, 4, 7, 10, 13, 16, 2, 5, 8, 11, 14, 17, 3, 6, 9, 12, 15, 18};
    for (unsigned i = 1; i < 144; i++) {
        char n[17];
        snprintf(n, sizeof(n), "F%u", i);
        open_ch(2, strcat(n, ",S,W"));
        clsei(8, 2);
    }
    expect_status(8, S_OK);
    CHECK(on_card("F143") && fd.n == 144 && !fd.lost, "%u files", fd.n);
    s = 1;
    for (unsigned i = 0; i < 18; i++) {
        CHECK(s == dirs[i], "directory sector %u is 18/%u", i, s);
        s = from_card[256 * place(18, s) + 1];
    }
    refused("ONE MORE", "72,DISK FULL,00,00\r");
    command_is("S:F143", "01, FILES SCRATCHED,01,00\r");
    SAVE_OK("ONE MORE", tiny);
    CHECK(on_card("ONE MORE") && fd.n == 144, "%u files", fd.n);
    CHECK(!hung, "a wait hung");
}

static void w_full(void) {
    begin();
    command_is("N:FULL,FF", S_OK);
    static uint8_t all[50000];
    fill(all, sizeof(all), 0x1000, 51);
    for (unsigned i = 0; i < 3; i++) {
        char n[5] = "ALL0";
        n[3] = (char)('0' + i);
        SAVE_OK(n, all);
    }
    // 664 - 3 * 197 = 73 blocks are left.
    CHECK(save("TOO LONG", all, 73 * 254 + 1) == K_OK && st & 0x83, "the C64 notices at the next byte: ST $%02X", st);
    expect_status(8, "72,DISK FULL,00,00\r");
    CHECK(!on_card("TOO LONG") && fd.free_blocks == 73 && !fd.lost, "%u blocks free, %u lost", fd.free_blocks, fd.lost);
    CHECK(save("IT FITS", all, 73 * 254) == K_OK && !(st & 0x80), "ST $%02X", st);
    is_on_card("IT FITS", 0x82, all, 73 * 254);
    CHECK(fd.free_blocks == 0, "%u free", fd.free_blocks);
    refused("ONE MORE", "72,DISK FULL,00,00\r");
    command_is("S:ALL1", "01, FILES SCRATCHED,01,00\r");
    SAVE_OK("AGAIN", all);
    is_on_card("AGAIN", 0x82, all, sizeof(all));
    is_on_card("ALL2", 0x82, all, sizeof(all));
}

// Disks that must not change: none of their bytes may.
static void stays(const char *why, const char *status) {
    static uint8_t before[80000u * 512u];
    memcpy(before, slot.mem, sizeof(before));
    refused("NEW", status);
    command_is("S:*", status);
    command_is("N:GONE,XX", status);
    CHECK(!memcmp(before, slot.mem, sizeof(before)), "%s: the card has changed", why);
}

static void w_protected(void) {
    begin();
    cd("ERRORS.D64", S_OK);  // an error table without errors
    SAVE_OK("NEW", hello);
    load_ok("NEW", hello, sizeof(hello), 0x0801);
    card_file("/errors.d64");
    unsigned marks = 0;
    for (unsigned i = 0; i < 683; i++) {
        marks += from_card[D64_SIZE + i] == 1;
    }
    disk_free(&fd);
    disk_read_back(from_card, &fd);
    CHECK(marks == 683 && !fd.error[0] && fd.n == 11, "%u marks, %u files, %s", marks, fd.n, fd.error);
    change_card("/errors.d64", D64_SIZE + 400, 5, false);
    cd("ERRORS.D64", S_OK);
    stays("a bad sector", "26,WRITE PROTECT ON,00,00\r");

    begin();
    change_card("/Work.d64", 0, 0, true);
    cd("WORK.D64", S_OK);
    stays("a file that is read-only", "26,WRITE PROTECT ON,00,00\r");

    begin();
    slot.read_only = true;
    lcard.mounted = false;
    cd("WORK.D64", S_OK);
    stays("a card that is read-only", "26,WRITE PROTECT ON,00,00\r");
    slot.read_only = false;

    start(0);
    dos_set_writer(&dos, &writer);
    stays("the demo disk", "26,WRITE PROTECT ON,00,00\r");

    // 40 tracks: the files on the tracks behind 35 stay as they are.
    begin();
    cd("FORTY.D64", S_OK);
    static uint8_t prg[30000];
    fill(prg, sizeof(prg), 0x1000, 61);
    SAVE_OK("NEW", prg);
    expect_status(8, S_OK);
    command_is("S:GAME", "01, FILES SCRATCHED,01,00\r");
    command_is("V", S_OK);
    CHECK(card_file("/forty.d64") == 768 * 256, "the size stays");
    cd("FORTY.D64", S_OK);
    load_ok("NEW", prg, sizeof(prg), 0x1000);
    load_ok("FAR", far_file, sizeof(far_file), 0x4000);
}

// The card comes out, or takes no data, while a file is saved.
static uint8_t big_prg[8002];
static void take_out_if(bool gone) {
    if (gone) {
        take_out();
    }
}
static void op_close1(void) { clsei(8, 1); }
static void op_save_big(void) { (void)save("BIG", big_prg, sizeof(big_prg)); }

static void w_card(void) {
    fill(big_prg, sizeof(big_prg), 0x1000, 71);
    // Out before the SAVE: an error at once, and back in it works, without a CD:.
    begin();
    take_out();
    cpu(100000);
    refused("BIG", S_NOT_READY);
    insert(0);
    cpu(100000);
    SAVE_OK("BIG", big_prg);
    expect_status(8, S_OK);
    is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));

    // Out during the SAVE, and in the middle of the write at its end.
    unsigned missing = 0, whole = 0;
    for (unsigned k = 0; k < 30; k++) {
        begin();
        slot.dies_at = k ? slot.blocks_written + 1 + (k - 1) : 0;
        if (!k) {
            open_ch(1, "BIG");
            send(1, big_prg, 5000);
            take_out();
            cpu(100000);
            clsei(8, 1);
        } else {
            (void)save("BIG", big_prg, sizeof(big_prg));
        }
        const bool pulled = !slot_in();
        take_out_if(pulled);
        slot.dies_at = 0;
        char s[64];
        k_status(8, s, sizeof(s));
        if (pulled) {
            CHECK(!strcmp(s, S_NOT_READY) || !strcmp(s, "25,WRITE ERROR,00,00\r"), "pulled at %u: \"%s\"", k, s);
            CHECK(k_load(8, "BIG", true) == K_NOT_FOUND, "a file that is not on the card is in the directory");
            load_ok("GAME", game, sizeof(game), 0xC000);  // from RAM
            insert(0);
            cpu(100000);
        } else {
            CHECK(!strcmp(s, S_OK), "\"%s\"", s);
        }
        const ffile_t *f = on_card("BIG");
        missing += !f;
        whole += f != NULL;
        CHECK(f ? f->len == sizeof(big_prg) && !memcmp(f->data, big_prg, f->len) : pulled, "pulled at %u: %u bytes", k,
              f ? f->len : 0);
        // After I the drive has what is on the card, and takes files again.
        if (pulled) {
            command_is("I", S_OK);
        }
        CHECK((k_load(8, "BIG", true) == K_OK) == (f != NULL), "the same in RAM");
        SAVE_OK("@:BIG", big_prg);
        expect_status(8, S_OK);
        is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));
        CHECK(!hung, "a wait hung");
    }
    printf("    the card pulled out: %u times without the file, %u with it\n", missing, whole);
    CHECK(missing > 10 && whole > 5, "%u, %u", missing, whole);

    // A card that answers each write with an error, and one that says yes and keeps the old data.
    for (unsigned k = 0; k < 2; k++) {
        begin();
        open_ch(1, "BIG");
        send(1, big_prg, 600);
        *(k ? &slot.forgets : &slot.write_error) = true;
        clsei(8, 1);
        slot.write_error = slot.forgets = false;
        expect_status(8, "25,WRITE ERROR,00,00\r");
        CHECK(!on_card("BIG"), "the file is there");
        command_is("I", S_OK);
        SAVE_OK("BIG", big_prg);
        is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));
    }

    // The image changes on a PC, or another card has one with this name.
    begin();
    change_card("/Work.d64", 256 * (unsigned)place(18, 1) + 5, 'J', false);  // HELLO is JELLO now
    refused("NEW", "29,DISK ID MISMATCH,00,00\r");
    load_ok("HELLO", hello, sizeof(hello), 0x0801);
    command_is("I", S_OK);
    load_ok("JELLO", hello, sizeof(hello), 0x0801);
    SAVE_OK("NEW", hello);
    is_on_card("NEW", 0x82, hello, sizeof(hello));
    take_out();
    cpu(100000);
    insert(1);
    cpu(100000);
    refused("NEW", "29,DISK ID MISMATCH,00,00\r");
    // Free sectors that differ do not matter: a file whose SAVE was broken off.
    begin();
    open_ch(1, "GONE");
    send(1, big_prg, 3000);
    k_command(8, "UI");
    lcard.mounted = false;
    lcard.generation++;
    SAVE_OK("NEW", hello);
    is_on_card("NEW", 0x82, hello, sizeof(hello));
}

static void w_reset(void) {
    fill(big_prg, sizeof(big_prg), 0x1000, 71);
    unsigned runs = 0, with = 0, on_core0 = 0;
    begin();
    core0_late = 15000;
    const uint32_t t0 = now;
    op_save_big();
    const uint32_t whole = now - t0, fine = whole - 80000;
    // Coarse steps, and fine ones around the CLOSE.
    for (uint32_t after = 3000; after < whole; after = after + 600007 < fine ? after + 600007 : after < fine ? fine : after + 1999) {
        begin();
        core1_away = runs % 2;
        core0_late = 15000;
        if (!reset_in(op_save_big, after, 1000)) {
            break;
        }
        runs++;
        on_core0 += dos.busy;
        // The C64 is back on the bus while core 0 may still be writing.
        expect_status(8, "73,COMPACT 64 DOS V0.1,00,00\r");
        const bool there = k_load(8, "BIG", true) == K_OK;
        CHECK(!there || loaded(big_prg, sizeof(big_prg), 0x1000), "a part of the file");
        const ffile_t *f = on_card("BIG");
        CHECK((f != NULL) == there && fd.n == 10u + there && !fd.lost, "reset at %u: %u files, %u lost", after, fd.n,
              fd.lost);
        with += there;
        SAVE_OK("@:BIG", big_prg);
        is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));
        CHECK(!hung && iec.stats.frame_errors == 0, "the bus");
    }
    printf("    %u resets, %u while core 0 was writing, %u with the file on the card\n", runs, on_core0, with);
    CHECK(runs > 30 && on_core0 > 5 && with > 5 && with < runs, "the points of the resets");

    // The card fails after the reset: the C64 that has started again is told.
    begin();
    core0_late = 15000;
    CHECK(reset_in(op_save_big, whole - 12000, 1000) && dos.busy, "a reset in the CLOSE");
    take_out();
    expect_status(8, S_NOT_READY);
    insert(0);
}

static void w_changes(void) {
    fill(big_prg, sizeof(big_prg), 0x1000, 71);
    // SAVE and a command right after CD:, which is not done yet.
    begin();
    CHECK(k_command(8, "CD:ONE.D64") == K_OK, "CD:");
    SAVE_OK("NEW", hello);
    load_ok("NEW", hello, sizeof(hello), 0x0801);
    CHECK(k_command(8, "CD:WORK.D64") == K_OK && k_command(8, "S:HELLO") == K_OK, "CD: and S:");
    expect_status(8, "01, FILES SCRATCHED,01,00\r");
    CHECK(!on_card("HELLO") && !on_card("NEW"), "on the right disk");
    card_file("/One.d64");
    disk_free(&fd);
    disk_read_back(from_card, &fd);
    CHECK(fd.n == 11, "the other disk has the new file: %u", fd.n);

    // The swap key during a SAVE, and while a file is open: the disk stays until it is closed.
    begin();
    cd("/SETS/ZORK.D64", S_OK);
    cd("/SETS/GAMEA.D64", S_OK);
    press_at = now + 2000000;
    SAVE_OK("BIG", big_prg);
    cpu(300000);
    CHECK(!strcasecmp(dc.image, "/SETS/GAMEB.D64"), "then the next disk: %s", dc.image);
    CHECK(k_load(8, "BIG", true) == K_NOT_FOUND, "BIG is not on it");
    cd("/SETS/GAMEA.D64", S_OK);
    load_ok("BIG", big_prg, sizeof(big_prg), 0x1000);
    open_ch(2, "LOG,S,W");
    send(2, "ABC", 3);
    CHECK(swap_disk(), "the key");
    cpu(3000000);
    CHECK(!strcasecmp(dc.image, "/SETS/GAMEA.D64"), "the disk stays: %s", dc.image);
    clsei(8, 2);
    cpu(300000);
    CHECK(!strcasecmp(dc.image, "/SETS/GAMEB.D64"), "and goes: %s", dc.image);
    cd("/SETS/GAMEA.D64", S_OK);
    load_ok("LOG", (const uint8_t *)"ABC", 3, 'A' | 'B' << 8);

    // CD: with a file open: the file is lost, both disks are good.
    begin();
    open_ch(2, "LOG,S,W");
    send(2, big_prg, 3000);
    cd("ONE.D64", S_OK);
    send(2, "X", 1);
    CHECK(st & 0x80 && writer.lost == 1, "the file is closed: ST $%02X", st);
    CHECK(!on_card("LOG") && !fd.lost, "no LOG on the old disk");

    // Switched off in the middle of a SAVE (handshakes() of drive.cpp).
    begin();
    open_ch(1, "BIG");
    send(1, big_prg, 3000);
    dos_forget_files(&dos);
    dos.device = 0;
    clsei(8, 1);
    dos.device = 8;
    clsei(8, 1);
    CHECK(!on_card("BIG") && !fd.lost && writer.lost == 1, "no part of BIG");
    SAVE_OK("BIG", big_prg);
    is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));

    // The disk of a program that the launcher starts, while core 0 still writes to the old one.
    begin();
    unsigned in_write = 0, before_close = 0;
    for (unsigned k = 0; k < 12; k++) {
        begin();
        core0_late = 15000;
        open_ch(1, "BIG");
        send(1, big_prg, 7000);
        CHECK(reset_in(op_close1, 1500 + 1500 * k, 1000), "a reset in the CLOSE");
        const bool writes = dos.busy;
        in_write += writes;
        before_close += !writes && writer.saved == 0;
        insert_disk("/FULL.D64");
        load_ok("FILE 3", two, sizeof(two), 0x3000);
        const ffile_t *f = on_card("BIG");
        CHECK(f ? f->len == 7000 : !writes && !fd.lost, "BIG is on the old disk");
    }
    CHECK(in_write > 3 && before_close < 3, "%u resets while core 0 writes, %u before", in_write, before_close);

    // A flash write holds the DOS, and bad lines.
    begin();
    badlines = true;
    hold_every_us = 100000;
    hold_us = 40000;
    SAVE_OK("BIG", big_prg);
    expect_status(8, S_OK);
    hold_every_us = 0;
    iec.hold_dos = false;
    is_on_card("BIG", 0x82, big_prg, sizeof(big_prg));
    CHECK(!hung && iec.stats.frame_errors == 0, "the bus");
}

// ---- Part 2: without the bus ----
//
// The DOS is called as iec.c does, and drive_card_mount() again and again, as the
// main loop does. The card is a block device in memory, which can stop after a
// number of blocks: for good, as when the supply goes, or until it is put in again.

#define MINI_BLOCKS 8192u
static uint8_t *mini;            // the card
static uint8_t *mini_before;     // ... at the start
static uint8_t mine[MINI_BLOCKS];   // its blocks that belong to the image: 1, or 2 if shared with another file
static int writes_left;          // -1: no limit
static bool mini_dead;
static unsigned mini_writes, outside, not_now;
static bool may;                 // the last answer of mini_may_write()
static FATFS mini_fs;
static uint32_t mini_generation;
static bool mini_mounted;
static unsigned mini_cluster = 512;

static bool mini_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    (void)ctx;
    if (mini_dead || lba + count > MINI_BLOCKS) {
        return false;
    }
    memcpy(buf, mini + 512u * lba, 512u * count);
    return true;
}
static bool mini_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    (void)ctx;
    for (uint32_t i = 0; i < count; i++) {
        if (mini_dead || writes_left == 0 || lba + i >= MINI_BLOCKS) {
            mini_dead = true;
            return false;
        }
        writes_left -= writes_left > 0;
        mini_writes++;
        outside += !mine[lba + i];
        not_now += !may;
        memcpy(mini + 512u * (lba + i), buf + 512u * i, 512);
    }
    return true;
}
static uint32_t mini_blocks(void *ctx) { return ctx ? 0 : MINI_BLOCKS; }
static const c64sd_blockdev_t mini_dev = {NULL, NULL, mini_read, mini_write, mini_blocks, false};

static FRESULT mini_mount(void *ctx) {
    (void)ctx;
    if (mini_mounted) {
        return FR_OK;
    }
    c64sd_disk_attach(&mini_dev);
    const FRESULT r = f_mount(&mini_fs, "", 1);
    mini_mounted = r == FR_OK;
    mini_generation++;
    return r;
}
static void mini_failed(void *ctx) {
    (void)ctx;
    f_unmount("");
    mini_mounted = false;
    mini_generation++;
}
static uint32_t mini_gen(void *ctx) { return ctx ? 0 : mini_generation; }
static bool mini_in(void *ctx) { return !ctx && !mini_dead; }
static bool mini_may_write(void *ctx) {  // as if a rail dropped in two of five steps
    static unsigned n;
    may = !ctx && n++ % 5 < 3;
    return may;
}
static void mini_log(void *ctx, const char *line) { (void)ctx, (void)line; }

static uint32_t rnd_state = 1;
static uint32_t rnd(uint32_t n) {
    rnd_state = rnd_state * 1664525u + 1013904223u;
    return (uint32_t)(((uint64_t)(rnd_state ^ rnd_state >> 15) * n) >> 32);
}

// Core 0 until it has nothing to do. False: it does not come to an end.
static bool pump(void) {
    dos_request_t r;
    for (unsigned jobs = 0; dos_request(&dos, &r); jobs++) {
        dos_answer_t a = {0};
        int s = drive_card_mount(&dc, &r, true, &a);
        for (unsigned n = 0; s == DRIVE_CARD_BUSY; n++) {
            if (n > 3000) {
                return false;
            }
            s = drive_card_mount(&dc, &r, false, &a);
        }
        dos_answer(&dos, &r, false, (unsigned)s, &a);
        if (jobs > 20) {
            return false;
        }
    }
    return true;
}

static void d_open(unsigned sa, const char *name) {
    dos_listen(&dos, (uint8_t)(0xF0 | sa));
    for (const char *p = name; *p; p++) {
        dos_byte_in(&dos, (uint8_t)*p, !p[1]);
    }
    dos_unlisten(&dos);
    CHECK(pump(), "OPEN \"%s\" does not end", name);
}
static void d_send(unsigned sa, const uint8_t *data, unsigned len) {
    dos_listen(&dos, (uint8_t)(0x60 | sa));
    for (unsigned i = 0; i < len && !dos.refuse; i++) {
        dos_byte_in(&dos, data[i], i + 1 == len);
    }
    if (!dos.refuse) {
        dos_unlisten(&dos);
    }
}
static void d_close(unsigned sa) {
    dos_listen(&dos, (uint8_t)(0xE0 | sa));
    CHECK(pump(), "CLOSE does not end");
}
static unsigned d_status(unsigned *count) {
    const unsigned code = (unsigned)atoi(dos.status);
    if (count) {
        *count = (unsigned)atoi(strchr(strchr(dos.status, ',') + 1, ',') + 1);
    }
    dos_set_status(&dos, DOS_OK);
    return code;
}
static unsigned d_command(const char *cmd) {
    d_open(15, cmd);
    return d_status(NULL);
}

static uint32_t mini_lba[700];  // of the image's 512-byte blocks
static const char mini_image[] = "/GAMES/RANDOM.D64";
static unsigned image_len;

// The image on the card, block by block.
static const uint8_t *mini_disk(void) {
    for (unsigned i = 0; 512u * i < image_len; i++) {
        memcpy(&from_card[512 * i], mini + 512u * mini_lba[i], 512);
    }
    return from_card;
}

// A card with the image in pieces between another file, and the drive with it.
static void mini_start(const uint8_t *img, unsigned len) {
    static BYTE work[FF_MAX_SS * 8];
    if (!mini) {
        mini = malloc(512u * MINI_BLOCKS);
        mini_before = malloc(512u * MINI_BLOCKS);
    }
    image_len = len;
    writes_left = -1;
    mini_dead = false;
    memset(mine, 1, sizeof(mine));
    f_unmount("");
    c64sd_disk_attach(&mini_dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, mini_cluster};
    CHECK(f_mkfs("", &opt, work, sizeof(work)) == FR_OK && f_mount(&mini_fs, "", 1) == FR_OK, "format");
    FIL a, b;
    UINT n;
    f_mkdir("/GAMES");
    CHECK(f_open(&a, mini_image, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK &&
              f_open(&b, "/GAMES/OTHER.BIN", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK, "two files");
    for (unsigned at = 0; at < len;) {
        const unsigned k = len - at < 1536 ? len - at : 1536;
        CHECK(f_write(&a, img + at, k, &n) == FR_OK && n == k && f_sync(&a) == FR_OK, "fill");
        at += k;
        CHECK(f_write(&b, game, 700, &n) == FR_OK && f_sync(&b) == FR_OK, "fill");
    }
    f_close(&a);
    f_close(&b);
    memset(mine, 0, sizeof(mine));
    f_open(&a, mini_image, FA_READ);
    for (unsigned i = 0; 512u * i < len; i++) {
        uint8_t x;
        f_lseek(&a, 512u * i);
        f_read(&a, &x, 1, &n);
        mini_lba[i] = (uint32_t)a.sect;
        mine[a.sect] = 1;
    }
    f_close(&a);
    f_unmount("");
    outside = not_now = 0;
    memcpy(mini_before, mini, 512u * MINI_BLOCKS);
}

// The drive is switched on, and the image goes in.
static void mini_power_on(void) {
    writes_left = -1;
    mini_dead = false;
    mini_mounted = false;
    mini_generation = 1;
    f_unmount("");
    const drive_card_hooks_t hooks = {NULL, mini_mount, mini_failed, mini_gen, mini_in, h_now, mini_log, mini_may_write};
    drive_card_init(&dc, &hooks, NULL);
    memset(&dos, 0, sizeof(dos));
    dos_set_writer(&dos, &writer);
    dos_reset(&dos, NULL, 8);
    dos.can_mount = true;
    (void)d_status(NULL);
    d_open(15, "CD:GAMES/RANDOM.D64");
    const unsigned s = d_status(NULL);
    CHECK(s == DOS_OK || s == DOS_DIR_ERROR, "CD: %u", s);
}

// What the disk should have.
typedef struct {
    char name[17];
    uint8_t type;
    unsigned len;
    uint8_t *data;
} want_t;
typedef struct {
    want_t f[MAX_FILES];
    unsigned n;
} model_t;

static int model_find(const model_t *m, const char *name) {
    for (unsigned i = 0; i < m->n; i++) {
        if (!strcmp(m->f[i].name, name)) {
            return (int)i;
        }
    }
    return -1;
}
static unsigned model_free(const model_t *m) {
    unsigned n = 664;
    for (unsigned i = 0; i < m->n; i++) {
        n -= m->f[i].len ? (m->f[i].len + 253) / 254 : 1;
    }
    return n;
}
static void model_copy(model_t *to, const model_t *from) {
    for (unsigned i = 0; i < to->n; i++) {
        free(to->f[i].data);
    }
    to->n = from->n;
    for (unsigned i = 0; i < from->n; i++) {
        to->f[i] = from->f[i];
        to->f[i].data = malloc(from->f[i].len + 1);
        memcpy(to->f[i].data, from->f[i].data, from->f[i].len);
    }
}
static void model_drop(model_t *m, unsigned i) {
    free(m->f[i].data);
    m->f[i] = m->f[--m->n];
}
static void files_put(model_t *m, const char *name, uint8_t type, const uint8_t *data, unsigned len) {
    const int i = model_find(m, name);
    if (i >= 0) {
        model_drop(m, (unsigned)i);
    }
    want_t *f = &m->f[m->n++];
    strcpy(f->name, name);
    f->type = type;
    f->len = len;
    f->data = malloc(len + 1);
    memcpy(f->data, data, len);
}

// Whether the disk has just these files. With `some`, the files that are in
// m but not in `some` may also be missing (S, broken off).
static bool disk_has(const fdisk_t *d, const model_t *m, const model_t *some) {
    unsigned found = 0;
    for (unsigned i = 0; i < m->n; i++) {
        const want_t *w = &m->f[i];
        bool ok = false;
        for (unsigned k = 0; k < d->n && !ok; k++) {
            const ffile_t *f = &d->f[k];
            ok = !strcmp(f->name, w->name) && f->type == (0x80 | w->type) && f->len == w->len &&
                 !memcmp(f->data, w->data, w->len);
        }
        found += ok;
        if (!ok && !(some && model_find(some, w->name) < 0)) {
            return false;
        }
    }
    return found == d->n;
}

static const char *const pool[] = {"A", "AB", "ABC", "BETA", "BETTER", "GAME ONE", "GAME TWO", "SCORES", "LOG", "Z", "ZZZ",
                                   "SIXTEEN CHARS 16", "X1", "X2", "X3", "X4", "X5", "X6", "X7", "X8",
                                   "X9", "X10", "X11", "X12", "X13", "X14", "X15", "X16", "X17", "X18"};
#define POOL (sizeof(pool) / sizeof(pool[0]))
static uint8_t noise_data[60000];

static unsigned random_len(void) {
    static const unsigned special[] = {1, 2, 253, 254, 255, 256, 507, 508, 509};
    switch (rnd(8)) {
    case 0:
        return 20000 + rnd(40000);
    case 1:
    case 2:
        return special[rnd(9)];
    default:
        return 1 + rnd(3000);
    }
}

static unsigned op_counts[8], cut_old, cut_new, cut_part;

// One random change: what it does to *m, which is then what the disk should have.
// Returns the expected status, and the status there was in *got.
static unsigned random_op(model_t *m, unsigned fault, unsigned *got, char *what, size_t size) {
    char cmd[64];
    const char *name = pool[rnd(POOL)], *other = pool[rnd(POOL)];
    const int at = model_find(m, name);
    const unsigned op = rnd(20);
    unsigned want = DOS_OK, count = 0;
    writes_left = fault ? (int)rnd(5) : -1;
    if (op < 11) {  // save, replace, append; PRG by SAVE or any type by OPEN
        const bool prg = rnd(2);
        const uint8_t type = prg ? 2 : (uint8_t)(1 + rnd(3));
        const bool append = !prg && rnd(3) == 0, replace = !append && rnd(2);
        const unsigned len = random_len(), from = rnd(sizeof(noise_data) - len + 1);
        const unsigned sa = prg ? 1 : 2 + rnd(13);
        const unsigned old = at >= 0 ? m->f[at].len : 0;
        snprintf(cmd, sizeof(cmd), "%s%s%s", replace ? "@0:" : rnd(2) ? "0:" : "", name,
                 prg ? "" : append ? (type == 1 ? ",S,A" : type == 2 ? ",P,A" : ",U,A")
                                   : (type == 1 ? ",S,W" : type == 2 ? ",P,W" : ",U,W"));
        snprintf(what, size, "%s, %u bytes on %u", cmd, len, sa);
        writes_left = fault ? (int)rnd(len / 508 + 8) : -1;
        d_open(sa, cmd);
        want = append ? (at < 0 ? DOS_NOT_FOUND : m->f[at].type != type ? DOS_TYPE_MISMATCH : DOS_OK)
               : at >= 0 && !replace         ? DOS_FILE_EXISTS
               : at >= 0 && m->f[at].type != type ? DOS_TYPE_MISMATCH
                                                  : DOS_OK;
        const unsigned room = model_free(m);
        const unsigned need = append ? (old + len + 253) / 254 - (old + 253) / 254 : (len + 253) / 254;
        want = want == DOS_OK && need > room ? DOS_DISK_FULL : want;
        for (unsigned i = 0; i < len;) {
            const unsigned k = len - i < 1000 ? len - i : 1000;
            d_send(sa, &noise_data[from + i], k);
            i += k;
        }
        d_close(sa);
        *got = d_status(NULL);
        if (want == DOS_OK) {
            static uint8_t all[200000];
            if (append) {
                memcpy(all, m->f[at].data, old);
                memcpy(all + old, &noise_data[from], len);
                files_put(m, name, type, all, old + len);
            } else {
                files_put(m, name, type, &noise_data[from], len);
            }
        }
        op_counts[append ? 2 : replace ? 1 : 0]++;
    } else if (op < 15) {  // scratch one, or some
        snprintf(cmd, sizeof(cmd), rnd(2) ? "S0:%s" : "S:%.1s*,LOG", name);
        unsigned n = 0;
        for (unsigned i = m->n; i-- > 0;) {
            const bool hit = cmd[1] == '0' ? !strcmp(m->f[i].name, name) : m->f[i].name[0] == name[0] || !strcmp(m->f[i].name, "LOG");
            if (hit) {
                model_drop(m, i);
                n++;
            }
        }
        snprintf(what, size, "%s", cmd);
        d_open(15, cmd);
        *got = d_status(&count);
        want = DOS_SCRATCHED;
        if (*got == DOS_SCRATCHED) {
            CHECK(count == n, "%s: %u files, expected %u", cmd, count, n);
        }
        op_counts[3]++;
    } else if (op < 18) {
        snprintf(cmd, sizeof(cmd), "R:%s=%s", other, name);
        snprintf(what, size, "%s", cmd);
        want = model_find(m, other) >= 0 ? DOS_FILE_EXISTS : at < 0 ? DOS_NOT_FOUND : DOS_OK;
        if (want == DOS_OK) {
            strcpy(m->f[at].name, other);
        }
        *got = d_command(cmd);
        op_counts[4]++;
    } else if (op == 18 || rnd(4)) {
        snprintf(what, size, "V");
        *got = d_command("V");
        op_counts[5]++;
    } else {
        snprintf(what, size, "N");
        *got = d_command(rnd(2) ? "N:NEW DISK,N1" : "N0:NEW DISK");
        while (m->n) {
            model_drop(m, 0);
        }
        op_counts[6]++;
    }
    return want;
}

static void only_the_image(const char *what) {
    unsigned other = 0;
    for (uint32_t i = 0; i < MINI_BLOCKS; i++) {
        other += !mine[i] && memcmp(mini + 512u * i, mini_before + 512u * i, 512);
    }
    CHECK(!not_now, "%s: %u writes while none are allowed", what, not_now);
    CHECK(!outside && !other, "%s: %u writes outside the image, %u blocks changed", what, outside, other);
}

static bool same_in_ram(const fdisk_t *d) {  // but for free sectors
    bool same = !memcmp(&dc.data[256 * place(18, 0)], &from_card[256 * place(18, 0)], 256);
    for (unsigned i = 0; i < d->n && same; i++) {
        d64_entry_t e;
        d64_file_t f;
        same = d64_find(&dc.loaded, d->f[i].name, D64_DEL, &e) == 1 && d64_file_open(&dc.loaded, e.track, e.sector, &f) == 0;
        for (unsigned k = 0; k < d->f[i].len && same; k++) {
            uint8_t b = 0;
            bool last = false;
            same = d64_file_read(&f, &b, &last) == 1 && b == d->f[i].data[k] && last == (k + 1 == d->f[i].len);
        }
    }
    return same;
}

static void r_random(void) {
    static model_t m, next;
    static fdisk_t d;
    unsigned saved_anyway = 0, files_max = 0;
    for (unsigned seed = 1; seed <= 60; seed++) {
        rnd_state = seed * 7919;
        fill(noise_data, sizeof(noise_data), (uint16_t)rnd(65536), seed);
        format("RANDOM", "R1");
        // Every third image has an error table without errors.
        memcpy(big, disk, D64_SIZE);
        memset(big + D64_SIZE, 1, 683);
        mini_start(big, seed % 3 ? D64_SIZE : D64_SIZE + 683);
        mini_power_on();
        while (m.n) {
            model_drop(&m, 0);
        }
        bool lost = false;  // a cut may have left sectors that nobody has
        for (unsigned k = 0; k < 150; k++) {
            char what[100];
            unsigned got;
            model_copy(&next, &m);
            const unsigned fault = rnd(3) ? 0 : 1 + rnd(2);  // 0: none, 1: the supply goes, 2: the card stops
            const unsigned writes = mini_writes;
            const unsigned want = random_op(&next, fault, &got, what, sizeof(what));
            const bool failed = mini_dead;
            writes_left = -1;
            mini_dead = false;
            disk_free(&d);
            disk_read_back(mini_disk(), &d);
            CHECK(!d.error[0], "seed %u, %u: %s: %s", seed, k, what, d.error);
            if (!failed) {
                // With sectors lost a disk can be full earlier.
                CHECK(got == want || (lost && got == DOS_DISK_FULL), "seed %u, %u: %s: status %u, expected %u", seed, k, what, got, want);
                if (got == want) {
                    model_copy(&m, &next);
                }
                CHECK(disk_has(&d, &m, NULL), "seed %u, %u: %s: other files", seed, k, what);
                CHECK(same_in_ram(&d), "seed %u, %u: %s: the card and the RAM differ", seed, k, what);
                lost = what[0] == 'V' || what[0] == 'N' ? false : lost;
                CHECK(lost || !d.lost, "seed %u, %u: %s: %u sectors lost", seed, k, what, d.lost);
                for (unsigned i = 0; i < d.n; i++) {
                    CHECK(lost || d.f[i].blocks == d.f[i].sectors, "%s has %u blocks, not %u", d.f[i].name, d.f[i].sectors, d.f[i].blocks);
                }
                CHECK(mini_writes == writes || want == DOS_OK || want == DOS_SCRATCHED, "%s: writes with status %u", what, want);
            } else {
                const bool is_old = disk_has(&d, &m, NULL), is_new = disk_has(&d, &next, NULL);
                const bool part = !is_old && !is_new && what[0] == 'S' && disk_has(&d, &m, &next);
                CHECK(is_old || is_new || part, "seed %u, %u: %s, stopped: neither the old files nor the new ones", seed, k, what);
                CHECK(got >= DOS_READ_ERROR, "seed %u, %u: %s, stopped: status %u", seed, k, what, got);
                cut_old += is_old && !is_new;
                cut_new += is_new;
                cut_part += part;
                lost = true;
                if (fault == 1) {
                    mini_power_on();
                } else {
                    // The card is back. Without I, writing works or is refused, and nothing breaks.
                    if (rnd(2)) {
                        const unsigned s = d_command("S:NO SUCH FILE");
                        CHECK(s == DOS_SCRATCHED || s == DOS_ID_MISMATCH, "after the card is back: %u", s);
                        saved_anyway += s == DOS_SCRATCHED;
                    }
                    CHECK(d_command("I") == DOS_OK, "I");
                }
                // Go on from what is there.
                while (m.n) {
                    model_drop(&m, 0);
                }
                for (unsigned i = 0; i < d.n; i++) {
                    files_put(&m, d.f[i].name, d.f[i].type & 7, d.f[i].data, d.f[i].len);
                }
                CHECK(same_in_ram(&d), "seed %u, %u: %s, after the cut: the card and the RAM differ", seed, k, what);
            }
            files_max = d.n > files_max ? d.n : files_max;
            if (failures > 20) {
                return;
            }
        }
        only_the_image("random");
        if (seed % 3 == 0) {
            const uint8_t *img = mini_disk();
            unsigned marks = 0;
            for (unsigned i = 0; i < 683; i++) {
                marks += img[D64_SIZE + i] == 1;
            }
            CHECK(marks == 683, "the error table");
        }
    }
    printf("    %u new, %u replaced, %u appended, %u scratched, %u renamed, %u V, %u N; up to %u files\n", op_counts[0],
           op_counts[1], op_counts[2], op_counts[3], op_counts[4], op_counts[5], op_counts[6], files_max);
    printf("    stopped: %u with the old files, %u with the new ones, %u with a part of S; %u went on without I\n", cut_old,
           cut_new, cut_part, saved_anyway);
    CHECK(cut_old > 200 && cut_new > 50 && cut_part > 5, "the cuts");
}

// Each single write of some changes, to the last one.
static void r_every_write(void) {
    static const char *const ops[] = {"@:GAME", "NEW", "GAME,P,A", "S:*", "R:NEW=GAME", "V", "N:X,Y1", "NINTH"};
    static fdisk_t before, d, after;
    unsigned cuts = 0;
    fill(big_prg, sizeof(big_prg), 0x1000, 71);
    for (unsigned o = 0; o < sizeof(ops) / sizeof(ops[0]); o++) {
        bool done = false;
        for (unsigned n = 0; !done; n++) {
            good_disk();
            if (o == 5) {  // V: a file that is not closed, a wrong BAM
                sec(18, 1)[2 + 32 * 7] = 0x02;
                sec(18, 0)[4 * 30] = 3;
            }
            if (o == 7) {  // the directory needs a new sector
                make_disk();
                sec(18, 1)[2 + 32 * 7] = 0x82;
                sec(18, 1)[2 + 32 * 4] = 0x82;
                for (unsigned i = 0; i < 5; i++) {
                    add_file((char[]){'F', (char)('0' + i), 0}, 0x82, tiny, sizeof(tiny));
                }
            }
            mini_start(disk, D64_SIZE);
            disk_free(&before);
            disk_read_back(mini_disk(), &before);
            // The directory as it is after the whole change, from the first run.
            mini_power_on();
            for (unsigned whole = 0; whole < 2; whole++) {
                writes_left = whole ? -1 : (int)n;
                if (ops[o][1] == ':' && ops[o][0] != '@') {
                    d_open(15, ops[o]);
                } else if (!strcmp(ops[o], "V")) {
                    d_open(15, ops[o]);
                } else {
                    const unsigned sa = strstr(ops[o], ",A") ? 2 : 1;
                    d_open(sa, ops[o]);
                    d_send(sa, big_prg, 2600);
                    d_close(sa);
                }
                if (whole) {
                    break;
                }
                done = !mini_dead;
                disk_free(&d);
                disk_read_back(mini_disk(), &d);
                CHECK(o == 5 || !d.error[0], "%s, %u writes: %s", ops[o], n, d.error);
                CHECK(done == (d_status(NULL) < DOS_READ_ERROR), "%s, %u writes: the status", ops[o], n);
                const ffile_t *of = NULL, *nf = NULL;
                for (unsigned i = 0; i < d.n; i++) {
                    of = !strcmp(d.f[i].name, "GAME") ? &d.f[i] : of;
                    nf = !strcmp(d.f[i].name, "NEW") || !strcmp(d.f[i].name, "NINTH") ? &d.f[i] : nf;
                }
                const unsigned all = before.n;
                switch (o) {
                case 0:
                    CHECK(d.n == all && of && (of->len == (done ? 2600 : sizeof(game)) || of->len == 2600), "replace");
                    CHECK(of && !memcmp(of->data, of->len == 2600 ? big_prg : game, of->len), "replace, %u writes", n);
                    break;
                case 1:
                case 7:
                    CHECK(nf ? d.n == all + 1 && nf->len == 2600 && !memcmp(nf->data, big_prg, 2600) : d.n == all && !done, "save");
                    break;
                case 2:
                    CHECK(d.n == all && of && !memcmp(of->data, game, sizeof(game)) &&
                              (of->len == sizeof(game) + 2600 ? !memcmp(of->data + sizeof(game), big_prg, 2600)
                                                              : of->len == sizeof(game) && !done), "append, %u writes", n);
                    break;
                case 3:
                    CHECK(done ? d.n == 1 : d.n == all || d.n < all, "scratch");  // LOCKED stays
                    break;
                case 4:
                    CHECK(d.n == all && !of != !nf && (nf || !done), "rename");
                    break;
                case 5:
                    CHECK(!done || (!d.error[0] && !d.lost && d.n == all - 1), "validate: %s", d.error);
                    break;
                case 6:
                    CHECK(done ? d.n == 0 && !d.lost : d.n == all || d.n == 0, "format");
                    break;
                }
                cuts++;
                only_the_image(ops[o]);
                // Then the supply is back. V makes a clean disk of it, if there was a cut.
                mini_power_on();
                CHECK(d_command("V") == DOS_OK, "V");
                disk_free(&after);
                disk_read_back(mini_disk(), &after);
                CHECK(!after.error[0] && !after.lost && after.n == d.n - (o == 5 && !done && d.n == all), "%s, %u writes, V: %s, %u lost",
                      ops[o], n, after.error, after.lost);
                break;
            }
            if (failures > 20) {
                return;
            }
        }
    }
    printf("    %u changes, each stopped after each write: %u runs\n", (unsigned)(sizeof(ops) / sizeof(ops[0])), cuts);
}

// Damaged images: whatever is wrong, a change ends, stays in the image, and does
// not touch a file that was whole and had its sectors for itself.
static void r_damaged(void) {
    static const unsigned hot[] = {0, 4, 5, 72, 73, 144};
    unsigned refused_runs = 0, done_runs = 0, kept = 0;
    fill(big_prg, sizeof(big_prg), 0x1000, 71);
    for (unsigned seed = 1; seed <= 3000; seed++) {
        rnd_state = seed * 104729;
        make_disk();
        const unsigned hits = 1 + rnd(6);
        for (unsigned i = 0; i < hits; i++) {
            uint8_t *p;
            switch (rnd(5)) {
            case 0:  // the BAM
                p = &sec(18, 0)[rnd(2) ? rnd(0x90) : hot[rnd(6)]];
                break;
            case 1:  // an entry: type, place, size
                p = &sec(18, 1 + rnd(2))[32 * rnd(8) + (rnd(4) ? 2 + rnd(3) : 30 + rnd(2))];
                break;
            case 2:  // the directory's chain
                p = &sec(18, 1 + rnd(2))[rnd(2)];
                break;
            default: {  // a file's chain
                const uint8_t *e = &sec(18, 1)[32 * rnd(8)];
                unsigned t = e[3], s = e[4];
                for (unsigned k = rnd(8); k && d64_sectors(t) > s && t <= 35 && sec(t, s)[0]; k--) {
                    const uint8_t *b = sec(t, s);
                    t = b[0];
                    s = b[1];
                }
                p = t <= 35 && s < d64_sectors(t) ? &sec(t, s)[rnd(2)] : disk;
                break;
            }
            }
            *p = rnd(3) ? (uint8_t)rnd(rnd(2) ? 36 : 256) : (uint8_t)(*p ^ 1u << rnd(8));
        }
        static uint8_t start_img[D64_SIZE];
        memcpy(start_img, disk, D64_SIZE);
        mini_start(disk, D64_SIZE);
        mini_power_on();
        if (!dos.img) {
            continue;  // not taken as a disk at all
        }
        static fdisk_t b, a;
        disk_free(&b);
        disk_read_back(start_img, &b);
        bool touched[MAX_FILES] = {false};
        const unsigned changes = 1 + rnd(4);
        for (unsigned k = 0; k < changes; k++) {
            static const char *const cmds[] = {"S:GAME", "S:T*", "R:NEW=TWO", "V", "@:HELLO", "FRESH", "NOTES,S,A"};
            const unsigned o = rnd(7);
            const unsigned writes = mini_writes;
            if (o < 4) {
                d_open(15, cmds[o]);
            } else {
                const unsigned sa = o == 6 ? 2 : 1;
                d_open(sa, cmds[o]);
                d_send(sa, big_prg, rnd(6000));
                d_close(sa);
            }
            const unsigned s = d_status(NULL);
            CHECK(s < DOS_READ_ERROR || mini_writes == writes, "seed %u: %s: status %u after a write", seed, cmds[o], s);
            *(s < DOS_READ_ERROR ? &done_runs : &refused_runs) += 1;
            for (unsigned i = 0; i < b.n; i++) {
                const char *n = b.f[i].name;
                touched[i] |= (o == 0 && !strcmp(n, "GAME")) || (o == 1 && n[0] == 'T') || (o == 2 && !strcmp(n, "TWO")) ||
                              (o == 4 && !strcmp(n, "HELLO")) || (o == 6 && !strcmp(n, "NOTES"));
            }
        }
        only_the_image("damaged");
        // Files that were whole before: if the walk found no error at all, or as far as it came.
        disk_free(&a);
        disk_read_back(mini_disk(), &a);
        const bool was_good = !b.error[0] || strstr(b.error, "the BAM says") || strstr(b.error, "is used and free") ||
                              strstr(b.error, "the BAM has") || !strcmp(b.error, "\"OPEN\" is not closed");
        for (unsigned i = 0; i < b.n && was_good; i++) {
            if (touched[i] || !(b.f[i].type & 0x80) || (b.f[i].type & 7) == 0 || !b.f[i].blocks) {
                continue;
            }
            bool ok = false;
            for (unsigned k = 0; k < a.n && !ok; k++) {
                ok = !strcmp(a.f[k].name, b.f[i].name) && a.f[k].len == b.f[i].len && a.f[k].data &&
                     !memcmp(a.f[k].data, b.f[i].data, b.f[i].len);
            }
            kept += ok;
            CHECK(ok, "seed %u: \"%s\" has changed (%s)", seed, b.f[i].name, b.error);
        }
        if (failures > 20) {
            return;
        }
    }
    printf("    %u changes done, %u refused, %u times an untouched file compared\n", done_runs, refused_runs, kept);
    CHECK(done_runs > 500 && refused_runs > 500 && kept > 5000, "the mix");
}

static const ffile_t *mini_has(const char *name) {
    disk_free(&fd);
    disk_read_back(mini_disk(), &fd);
    CHECK(!fd.error[0], "the disk: %s", fd.error);
    for (unsigned i = 0; i < fd.n; i++) {
        if (!strcmp(fd.f[i].name, name)) {
            return &fd.f[i];
        }
    }
    return NULL;
}
static void take_sector(unsigned t, unsigned s) {
    uint8_t *bam = sec(18, 0);
    bam[4 * t]--;
    bam[4 * t + 1 + s / 8] &= (uint8_t)~(1u << s % 8);
}

// Three ways to lose another file of the image, from a review of #404.
static void r_other_files(void) {
    // A colon in a name is not the end of the drive number.
    static const struct {
        const char *cmd;
        unsigned status;
        bool colon, bar;  // which files are left
    } names[] = {
        {"S0:FOO:BAR", 1, false, true},     {"S:FOO:BAR", 1, false, true},     {"S:A,FOO:BAR", 1, false, true},
        {"S:A,0:FOO:BAR", 1, false, true},  {"S:A,:BAR", 1, true, false},      {"S:A,1:BAR", 74, true, true},
        {"SCRATCH0:BAR", 1, true, false},   {"R0:X=FOO:BAR", 0, false, true},  {"R0:X=0:FOO:BAR", 0, false, true},
        {"R:X=1:BAR", 74, true, true},      {"S/GAMES/:B*", 30, true, true},   {"S0/GAMES/:*", 30, true, true},
        {"R/GAMES/:X=BAR", 30, true, true}, {"N/GAMES/:X,ID", 30, true, true},
    };
    for (unsigned i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        format("NAMES", "NA");
        add_file("KEEP", 0x82, tiny, sizeof(tiny));
        add_file("BAR", 0x82, game, sizeof(game));
        add_file("FOO:BAR", 0x82, tiny, sizeof(tiny));
        mini_start(disk, D64_SIZE);
        mini_power_on();
        const unsigned s = d_command(names[i].cmd);
        CHECK(s == names[i].status, "%s: status %u", names[i].cmd, s);
        CHECK(mini_has("KEEP"), "%s: KEEP is there", names[i].cmd);
        CHECK(!mini_has("FOO:BAR") == !names[i].colon && !mini_has("BAR") == !names[i].bar, "%s: FOO:BAR %s, BAR %s",
              names[i].cmd, mini_has("FOO:BAR") ? "there" : "gone", mini_has("BAR") ? "there" : "gone");
    }
    // A path is for the card's folders ("$/GAMES/:G*"), not for files in the image.
    format("PATHS", "PA");
    add_file("BAR", 0x82, game, sizeof(game));
    mini_start(disk, D64_SIZE);
    mini_power_on();
    d_open(1, "@/GAMES/:BAR");
    CHECK(d_status(NULL) == DOS_SYNTAX_ANY && mini_has("BAR") && mini_has("BAR")->len == sizeof(game), "@/GAMES/:BAR");

    // A file with its end on track 18 grows while another one needs a new
    // directory sector: they must not get the same one.
    static const uint8_t zeros[400];
    format("TRACK 18", "18");
    add_file("LOG", 0x81, game, 600);
    uint8_t *e = &sec(18, 1)[2];
    unsigned t = e[1], s = e[2];
    static const uint8_t at[3] = {2, 3, 18};
    for (unsigned i = 0; i < 3; i++) {
        const uint8_t *from = sec(t, s);
        uint8_t *to = sec(18, at[i]);
        memcpy(to, from, 256);
        t = from[0];
        s = from[1];
        if (i < 2) {
            to[0] = 18;
            to[1] = at[i + 1];
        }
        take_sector(18, at[i]);
    }
    CHECK(t == 0, "LOG has three sectors");
    e[1] = 18;
    e[2] = 2;
    for (unsigned i = 0; i < 7; i++) {
        char n[8];
        snprintf(n, sizeof(n), "F%u", i);
        add_file(n, 0x82, tiny, sizeof(tiny));
    }
    mini_start(disk, D64_SIZE);
    mini_power_on();
    d_open(2, "LOG,S,A");
    CHECK(d_status(NULL) == DOS_OK, "append");
    d_send(2, zeros, 300);
    d_open(3, "NINTH,S,W");
    d_send(3, game, 900);
    d_close(3);
    CHECK(d_status(NULL) == DOS_OK && mini_has("NINTH"), "NINTH");
    d_send(2, zeros, 20);
    d_close(2);
    CHECK(d_status(NULL) == DOS_OK, "the append is closed");
    d_open(1, "TENTH");
    d_send(1, game, 400);
    d_close(1);
    CHECK(d_status(NULL) == DOS_OK, "TENTH");
    const ffile_t *f = mini_has("LOG");
    CHECK(f && f->len == 920 && !memcmp(f->data, game, 600) && !memcmp(f->data + 600, zeros, 320), "LOG has both parts");
    f = mini_has("NINTH");
    CHECK(f && f->len == 900 && !memcmp(f->data, game, 900), "NINTH is still there");
    CHECK(mini_has("TENTH") && fd.n == 10, "%u files", fd.n);

    // A PC changes the directory, or a file, in sectors that a wrong BAM has as
    // free. V must not write the old ones over them.
    for (unsigned i = 0; i < 2; i++) {
        format("WRONG BAM", "WB");
        add_file("ONE", 0x82, game, 600);
        add_file("SPLAT", 0x02, tiny, sizeof(tiny));
        const uint8_t *one = &sec(18, 1)[2];
        const unsigned ct = i ? one[1] : 18, cs = i ? one[2] : 1;
        uint8_t *bam = sec(18, 0);
        bam[4 * ct]++;
        bam[4 * ct + 1 + cs / 8] |= (uint8_t)(1u << cs % 8);
        mini_start(disk, D64_SIZE);
        mini_power_on();
        const unsigned n = (unsigned)place(ct, cs);
        mini[512u * mini_lba[n / 2] + 256 * (n % 2) + 7] ^= 1;  // a letter of ONE's name, or its data
        mini_generation++;
        mini_mounted = false;
        const unsigned writes = mini_writes;
        const unsigned v = d_command("V");
        CHECK(v == DOS_ID_MISMATCH && mini_writes == writes, "V after a change on a PC: %u", v);
        CHECK(d_command("I") == DOS_OK && d_command("V") == DOS_OK, "I, and then V");
        CHECK(mini_has(i ? "ONE" : "OND") || mini_has("OOE") || mini_has("NNE"), "the PC's change is there");
    }
    only_the_image("other files");
}

#ifndef DRIVE_SAVE_TEST_NO_MAIN
int main(void) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"SAVE and LOAD", w_save},
        {"errors, files with PRINT#", w_errors},
        {"commands, the layout of a file", w_commands},
        {"names and disks that could cost other files", r_other_files},
        {"a full disk", w_full},
        {"disks that are read-only, 40 tracks", w_protected},
        {"the card pulled out, bad or changed", w_card},
        {"reset in a SAVE", w_reset},
        {"CD:, swap, drive off, launcher", w_changes},
        {"random changes, stopped at random", r_random},
        {"stopped at every write", r_every_write},
        {"damaged images", r_damaged},
    };
    make_disk();
    make_cards();
    // Work.d64: good_disk(), and another one on the second card. Errors.d64 too.
    static FATFS fs;
    for (unsigned i = 0; i < 2; i++) {
        c64sd_blockdev_t d = {&cards[i], NULL, rd_read, rd_write, rd_blocks, false};
        c64sd_disk_attach(&d);
        CHECK(f_mount(&fs, "", 1) == FR_OK, "card %u", i);
        good_disk();
        memcpy(big, disk, D64_SIZE);
        memset(big + D64_SIZE, 1, 683);
        put("/errors.d64", big, D64_SIZE + 683);
        if (i) {
            format("ANOTHER", "AN");
            add_file("GAME", 0x82, game, sizeof(game));
        }
        put("/Work.d64", disk, sizeof(disk));
        f_unmount("");
        c64sd_disk_attach(NULL);
        memcpy(clean_card[i], cards[i].mem, 512u * cards[i].blocks);
    }
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int f = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures == f) {
            printf("  ok\n");
        }
        fflush(stdout);
    }
    printf("drive_save_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
#endif
