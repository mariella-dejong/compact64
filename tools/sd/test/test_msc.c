// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the SD card as a USB drive (c64msc.c, #96): the handover
// between the firmware and a PC, and the PC's block access, on the SD card
// model (card_model.h) through the real driver.
//
// The "PC" uses FatFs too: while it has the card, its FatFs runs on a block
// device that calls c64msc_read() and c64msc_write() exactly as TinyUSB's
// MSC class does (pieces of 64 or 512 bytes, lba and offset from the bytes
// done, c64msc_flush() at the end of each WRITE(10)). The firmware's FatFs
// then mounts the card again and finds what the PC wrote.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64msc.h"
#include "c64sd_card.h"
#include "c64sd_disk.h"
#include "card_model.h"
#include "check.h"
#include "fatfs/ff.h"

static void fill(uint8_t *p, uint32_t n, uint32_t seed) {
    for (uint32_t i = 0; i < n; i++) {
        seed = seed * 1103515245u + 12345u;
        p[i] = (uint8_t)(seed >> 16);
    }
}

// ---- The firmware's side ------------------------------------------------------------

typedef struct {
    card_model_t model;
    c64sd_bus_t bus;
    c64sd_card_t card;
    c64sd_blockdev_t dev;
    c64msc_t msc;
    FATFS fs;
    bool mounted;
    unsigned releases, forced, acquires, busy_releases;
    uint32_t ms;
    bool locked, usb_busy;
    unsigned usb_entries;
} rig_t;

static rig_t rig;

static bool fw_release(void *ctx, bool forced) {
    rig_t *r = ctx;
    if (forced) {
        r->forced++;
    } else if (r->busy_releases) {
        r->busy_releases--;
        return false;  // "not yet": a transfer in progress
    }
    if (r->mounted) {
        CHECK_EQ(f_unmount(""), FR_OK);
        r->mounted = false;
    }
    c64sd_disk_attach(NULL);
    r->releases++;
    return true;
}

static void fw_acquire(void *ctx, const c64sd_blockdev_t *dev) {
    rig_t *r = ctx;
    r->acquires++;
    c64sd_disk_attach(dev);
    r->mounted = f_mount(&r->fs, "", 1) == FR_OK;
    if (!r->mounted) {
        f_unmount("");
    }
}

static uint32_t fw_millis(void *ctx) {
    return ((rig_t *)ctx)->ms;
}

static void fw_lock(void *ctx) {
    rig_t *r = ctx;
    CHECK(!r->locked);
    r->locked = true;
}

static void fw_unlock(void *ctx) {
    ((rig_t *)ctx)->locked = false;
}

static bool usb_enter(void *ctx) {
    rig_t *r = ctx;
    CHECK(!r->locked);  // the main loop and the USB side never overlap
    r->usb_entries++;
    return !r->usb_busy;
}

static void rig_init(uint32_t blocks) {
    memset(&rig, 0, sizeof(rig));
    model_init(&rig.model, &rig.bus, MODEL_SDHC, blocks);
    CHECK_EQ(c64sd_init(&rig.card, &rig.bus, C64SD_FAST_HZ), C64SD_OK);
    c64sd_disk_card(&rig.dev, &rig.card);
    const c64msc_hooks_t h = {&rig, fw_release, fw_acquire, fw_millis, fw_lock, fw_unlock, usb_enter, NULL};
    c64msc_init(&rig.msc, &h);
}

static void rig_free(void) {
    if (rig.mounted) {
        f_unmount("");
    }
    c64sd_disk_attach(NULL);
    free(rig.model.mem);
}

static c64msc_owner_t poll_for(uint32_t ms) {
    c64msc_owner_t o = c64msc_poll(&rig.msc);
    for (uint32_t i = 0; i < ms; i++) {
        rig.ms++;
        o = c64msc_poll(&rig.msc);
    }
    return o;
}

// ---- The PC's side: TinyUSB's MSC class, then the PC's own FatFs ----------------------------

static uint32_t chunk = 64;  // CFG_TUD_MSC_EP_BUFSIZE: 64 (Arduino-Pico's stack) or 512 (Adafruit)
static unsigned retries;

static bool pc_read10(uint32_t lba, uint8_t *buf, uint32_t count) {
    const uint32_t total = 512u * count;
    for (uint32_t done = 0; done < total;) {
        const uint32_t n = total - done < chunk ? total - done : chunk;
        const int32_t r = c64msc_read(&rig.msc, lba + done / 512u, done % 512u, buf + done, n);
        if (r < 0) {
            return false;
        }
        if (r == 0) {
            retries++;
            rig.usb_busy = false;  // the main loop lets go
            continue;
        }
        done += (uint32_t)r;
    }
    return true;
}

static bool pc_write10(uint32_t lba, const uint8_t *buf, uint32_t count) {
    const uint32_t total = 512u * count;
    for (uint32_t done = 0; done < total;) {
        const uint32_t n = total - done < chunk ? total - done : chunk;
        const int32_t r = c64msc_write(&rig.msc, lba + done / 512u, done % 512u, buf + done, n);
        if (r < 0) {
            return false;
        }
        if (r == 0) {
            retries++;
            rig.usb_busy = false;
            continue;
        }
        done += (uint32_t)r;
    }
    return c64msc_flush(&rig.msc);  // tud_msc_write10_complete_cb
}

static bool pc_dev_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    (void)ctx;
    return pc_read10(lba, buf, count);
}

static bool pc_dev_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    (void)ctx;
    return pc_write10(lba, buf, count);
}

static uint32_t pc_dev_blocks(void *ctx) {
    (void)ctx;
    return c64msc_blocks(&rig.msc);
}

static const c64sd_blockdev_t pc_dev = {NULL, NULL, pc_dev_read, pc_dev_write, pc_dev_blocks, false};

// The PC sees the drive: TEST UNIT READY until ready (a unit attention first).
static void pc_attach(void) {
    c64msc_host(&rig.msc, true);
    poll_for(1);
    bool att;
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(att);  // a new medium
    CHECK(c64msc_ready(&rig.msc, &att));
    CHECK(!att);
}

static void put(const char *path, const uint8_t *data, uint32_t len) {
    FIL f;
    UINT n;
    CHECK_EQ(f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS), FR_OK);
    CHECK_EQ(f_write(&f, data, len, &n), FR_OK);
    CHECK_EQ(n, len);
    CHECK_EQ(f_close(&f), FR_OK);
}

static void expect(const char *path, const uint8_t *data, uint32_t len) {
    static uint8_t buf[300000];
    FIL f;
    UINT n = 0;
    CHECK_EQ(f_open(&f, path, FA_READ), FR_OK);
    CHECK_EQ(f_read(&f, buf, sizeof(buf), &n), FR_OK);
    CHECK_EQ(n, len);
    CHECK(!memcmp(buf, data, len));
    f_close(&f);
}

// ---- Tests --------------------------------------------------------------------------------

static void format_card(void) {
    static BYTE work[FF_MAX_SS * 8];
    const MKFS_PARM opt = {FM_FAT32, 0, 0, 0, 0};
    c64sd_disk_attach(&rig.dev);
    CHECK_EQ(f_mkfs("", &opt, work, sizeof(work)), FR_OK);
    c64sd_disk_attach(NULL);
}

static void test_handover(uint32_t ep) {
    chunk = ep;
    rig_init(128 * 1024);  // 64 MB
    format_card();
    static uint8_t big[250000], small[1000];
    fill(big, sizeof(big), 3);
    fill(small, sizeof(small), 4);

    // No card: nothing for anyone.
    bool att;
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_NO_CARD);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, small, 64), -1);
    // A card: the firmware mounts it first, and writes its settings.
    c64msc_card(&rig.msc, &rig.dev);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    CHECK_EQ(rig.acquires, 1);
    CHECK(rig.mounted);
    put("/compact64.ini", (const uint8_t *)"video = NTSC\n", 13);
    CHECK_EQ(c64msc_blocks(&rig.msc), 0);  // not for the PC

    // The PC comes: the firmware is busy twice, then lets go.
    rig.busy_releases = 2;
    c64msc_host(&rig.msc, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_TO_USB);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, small, 64), -1);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_TO_USB);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_USB);
    CHECK(!rig.mounted);
    CHECK_EQ(rig.releases, 1);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(att);
    CHECK(c64msc_ready(&rig.msc, &att));
    CHECK_EQ(c64msc_blocks(&rig.msc), 128 * 1024);
    CHECK(c64msc_writable(&rig.msc));

    // The PC reads the firmware's file and writes its own.
    FATFS pcfs;
    c64sd_disk_attach(&pc_dev);
    CHECK_EQ(f_mount(&pcfs, "", 1), FR_OK);
    expect("/compact64.ini", (const uint8_t *)"video = NTSC\n", 13);
    CHECK_EQ(f_mkdir("/Games"), FR_OK);
    put("/Games/A long name for a big file.d64", big, sizeof(big));
    put("/small.prg", small, sizeof(small));
    expect("/Games/A long name for a big file.d64", big, sizeof(big));
    CHECK_EQ(f_unmount(""), FR_OK);
    c64sd_disk_attach(NULL);
    CHECK_EQ(rig.msc.wcount + rig.msc.wfill, 0);  // everything on the card at the end of each command
    CHECK_EQ(rig.model.violations, 0);

    // The PC ejects the drive: the firmware has it again at once and sees
    // the PC's files; the PC (still attached) does not get it back.
    c64msc_start_stop(&rig.msc, false, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    CHECK(rig.mounted);
    expect("/Games/A long name for a big file.d64", big, sizeof(big));
    expect("/small.prg", small, sizeof(small));
    CHECK_EQ(poll_for(5000), C64MSC_FIRMWARE);
    CHECK(!c64msc_ready(&rig.msc, &att));
    // Loaded again by the PC (START STOP with start): it gets the card.
    c64msc_start_stop(&rig.msc, true, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_USB);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(att);

    // Unplugged without ejecting: what was written is there.
    c64sd_disk_attach(&pc_dev);
    CHECK_EQ(f_mount(&pcfs, "", 1), FR_OK);
    put("/after.prg", small, 600);
    CHECK_EQ(f_unmount(""), FR_OK);
    c64sd_disk_attach(NULL);
    c64msc_host(&rig.msc, false);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    expect("/after.prg", small, 600);
    // Plugged in again: the PC gets it again.
    pc_attach();
    CHECK_EQ(rig.msc.owner, C64MSC_USB);
    // Ejected, unplugged and plugged in again: the PC gets it again.
    c64msc_start_stop(&rig.msc, false, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    c64msc_host(&rig.msc, false);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    pc_attach();
    CHECK_EQ(rig.msc.owner, C64MSC_USB);
    // Unplugged in the middle of a WRITE(10) (no end of command): what the
    // card accepted so far is written out before the firmware gets it.
    fill(small, 512, 5);
    CHECK_EQ(c64msc_write(&rig.msc, 100000, 0, small, 512), 512);
    c64msc_host(&rig.msc, false);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    CHECK(!memcmp(rig.model.mem + 512u * 100000, small, 512));
    fill(small, sizeof(small), 4);
    pc_attach();

    // The firmware withdraws it (the C64 is switched on) while the PC is
    // busy: it waits until the PC has been quiet for C64MSC_QUIET_MS.
    c64msc_allow(&rig.msc, false);
    for (unsigned i = 0; i < 30; i++) {
        CHECK(pc_read10(i * 8, big, 8));
        CHECK_EQ(poll_for(100), C64MSC_USB);
    }
    CHECK_EQ(poll_for(C64MSC_QUIET_MS - 150), C64MSC_USB);
    CHECK_EQ(poll_for(200), C64MSC_FIRMWARE);
    CHECK(rig.mounted);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, small, 64), -1);
    c64msc_allow(&rig.msc, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_USB);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(att);

    // Withdrawn while the PC has the volume mounted and prevents removal:
    // the PC keeps it, however quiet, until it allows removal.
    c64msc_prevent(&rig.msc, true);
    c64msc_allow(&rig.msc, false);
    CHECK_EQ(poll_for(5 * C64MSC_QUIET_MS), C64MSC_USB);
    CHECK(c64msc_pc_holds(&rig.msc));
    CHECK(c64msc_ready(&rig.msc, &att));
    c64msc_prevent(&rig.msc, false);  // unmounted on the PC
    CHECK(!c64msc_pc_holds(&rig.msc));
    CHECK_EQ(poll_for(C64MSC_QUIET_MS + 50), C64MSC_FIRMWARE);
    CHECK(rig.mounted);
    c64msc_allow(&rig.msc, true);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_USB);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(!c64msc_pc_holds(&rig.msc));  // a new handover starts without the PC's prevent
    // Taken back by the user although the PC prevents removal: at once,
    // with what the PC has sent written out; the PC does not get it again
    // until it is plugged in again.
    c64msc_prevent(&rig.msc, true);
    c64msc_allow(&rig.msc, false);
    fill(small, 512, 6);
    CHECK_EQ(c64msc_write(&rig.msc, 100001, 0, small, 512), 512);
    c64msc_take_back(&rig.msc);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    CHECK(!c64msc_pc_holds(&rig.msc));
    CHECK(!memcmp(rig.model.mem + 512u * 100001, small, 512));
    fill(small, sizeof(small), 4);
    c64msc_allow(&rig.msc, true);
    CHECK_EQ(poll_for(100), C64MSC_FIRMWARE);
    c64msc_host(&rig.msc, false);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    pc_attach();
    CHECK_EQ(rig.msc.owner, C64MSC_USB);

    // The card comes out while the PC has it.
    c64msc_card(&rig.msc, NULL);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_NO_CARD);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK_EQ(rig.acquires, 8);
    // In again: the firmware first, then the PC, with a new unit attention.
    c64msc_card(&rig.msc, &rig.dev);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_USB);
    CHECK_EQ(rig.acquires, 9);
    CHECK(!c64msc_ready(&rig.msc, &att));
    CHECK(att);
    // Card out while the firmware has it: a forced release.
    c64msc_host(&rig.msc, false);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_FIRMWARE);
    c64msc_card(&rig.msc, NULL);
    CHECK_EQ(c64msc_poll(&rig.msc), C64MSC_NO_CARD);
    CHECK_EQ(rig.forced, 1);
    CHECK(!rig.mounted);
    CHECK_EQ(rig.model.violations, 0);
    printf("handover, %u-byte pieces: %u handovers; PC read %u and wrote %u blocks in %u CMD17/18 and %u CMD24/25\n",
           ep, rig.msc.handovers, rig.msc.blocks_read, rig.msc.blocks_written, rig.model.cmd17 + rig.model.cmd18,
           rig.model.cmd24 + rig.model.cmd25);
    rig_free();
}

static void to_usb(void) {
    c64msc_card(&rig.msc, &rig.dev);
    c64msc_poll(&rig.msc);
    pc_attach();
    CHECK_EQ(rig.msc.owner, C64MSC_USB);
}

static void test_blocks(void) {
    chunk = 64;
    rig_init(1024 * 16);
    to_usb();
    static uint8_t out[512 * 64], in[512 * 64];
    fill(out, sizeof(out), 11);

    // 64 blocks in one WRITE(10): 8 CMD25 of 8 blocks; read back in one
    // READ(10): 8 CMD18 of 8 blocks.
    const unsigned w0 = rig.model.cmd25, r0 = rig.model.cmd18;
    CHECK(pc_write10(1000, out, 64));
    CHECK_EQ(rig.model.cmd25 - w0, 64 / C64MSC_CACHE_BLOCKS);
    CHECK(!memcmp(rig.model.mem + 512 * 1000, out, sizeof(out)));
    CHECK(pc_read10(1000, in, 64));
    CHECK(!memcmp(in, out, sizeof(in)));
    CHECK_EQ(rig.model.cmd18 - r0, 64 / C64MSC_CACHE_BLOCKS);
    // Read again from the cache: no card access for the same blocks.
    const unsigned r1 = rig.model.cmd17 + rig.model.cmd18;
    CHECK(pc_read10(1056, in, 8));
    CHECK_EQ(rig.model.cmd17 + rig.model.cmd18, r1);

    // A write that the PC has not finished (no flush yet) is seen by a read.
    fill(out, 512 * 3, 12);
    for (uint32_t d = 0; d < 512 * 3; d += 64) {
        CHECK_EQ(c64msc_write(&rig.msc, 1058 + d / 512, d % 512, out + d, 64), 64);
    }
    CHECK(pc_read10(1057, in, 4));
    CHECK(!memcmp(in + 512, out, 512 * 3));
    CHECK(!memcmp(rig.model.mem + 512 * 1058, out, 512 * 3));
    // The delayed write: unflushed data reaches the card after C64MSC_FLUSH_MS.
    fill(out, 512, 13);
    CHECK_EQ(c64msc_write(&rig.msc, 2000, 0, out, 512), 512);
    CHECK(memcmp(rig.model.mem + 512 * 2000, out, 512));
    poll_for(C64MSC_FLUSH_MS - 2);
    CHECK(memcmp(rig.model.mem + 512 * 2000, out, 512));
    poll_for(5);
    CHECK(!memcmp(rig.model.mem + 512 * 2000, out, 512));

    // A write that starts and ends inside blocks keeps the bytes around it.
    memset(rig.model.mem + 512 * 3000, 0xaa, 512 * 3);
    fill(out, 700, 14);
    CHECK_EQ(c64msc_write(&rig.msc, 3000, 100, out, 700), 700);
    CHECK(c64msc_flush(&rig.msc));
    CHECK_EQ(rig.model.mem[512 * 3000 + 99], 0xaa);
    CHECK(!memcmp(rig.model.mem + 512 * 3000 + 100, out, 700));
    CHECK_EQ(rig.model.mem[512 * 3000 + 800], 0xaa);
    CHECK_EQ(rig.model.mem[512 * 3002], 0xaa);
    // Non-consecutive writes go out one run at a time, in order.
    fill(out, 512 * 2, 15);
    CHECK_EQ(c64msc_write(&rig.msc, 4000, 0, out, 512), 512);
    CHECK_EQ(c64msc_write(&rig.msc, 4010, 0, out + 512, 512), 512);
    CHECK(c64msc_flush(&rig.msc));
    CHECK(!memcmp(rig.model.mem + 512 * 4000, out, 512));
    CHECK(!memcmp(rig.model.mem + 512 * 4010, out + 512, 512));

    // The end of the card.
    CHECK(pc_read10(1024 * 16 - 3, in, 3));
    CHECK_EQ(c64msc_read(&rig.msc, 1024 * 16 - 1, 448, in, 64), 64);
    CHECK_EQ(c64msc_read(&rig.msc, 1024 * 16 - 1, 480, in, 64), -1);
    CHECK_EQ(c64msc_read(&rig.msc, 1024 * 16, 0, in, 64), -1);
    CHECK_EQ(c64msc_write(&rig.msc, 1024 * 16, 0, out, 64), -1);

    // The main loop holds the lock: "busy, again".
    rig.usb_busy = true;
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, in, 64), 0);
    retries = 0;
    CHECK(pc_read10(0, in, 1));
    CHECK_EQ(retries, 1);

    // A read error on the card fails the command.
    rig.model.error_token = true;
    CHECK(!pc_read10(9000, in, 8));
    rig.model.error_token = false;
    CHECK(pc_read10(9000, in, 8));
    // A buffered write that fails: the flush reports it (the USB stack
    // cannot pass that on at the end of a WRITE(10)), so the next command
    // fails once; then all is well again.
    rig.model.write_error = true;
    CHECK_EQ(c64msc_write(&rig.msc, 5000, 0, out, 512), 512);
    CHECK(!c64msc_flush(&rig.msc));
    rig.model.write_error = false;
    CHECK_EQ(c64msc_write(&rig.msc, 5000, 0, out, 512), -1);
    CHECK_EQ(c64msc_write(&rig.msc, 5000, 0, out, 512), 512);
    CHECK(c64msc_flush(&rig.msc));
    rig.model.write_error = true;
    CHECK_EQ(c64msc_write(&rig.msc, 5001, 0, out, 512), 512);
    rig.ms += 100;
    c64msc_poll(&rig.msc);  // the delayed write fails
    rig.model.write_error = false;
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, in, 64), -1);
    CHECK_EQ(c64msc_read(&rig.msc, 0, 0, in, 64), 64);
    CHECK(rig.msc.errors >= 2);

    // Card out with data in the write buffer: counted as lost.
    CHECK_EQ(c64msc_write(&rig.msc, 6000, 0, out, 512), 512);
    c64msc_card(&rig.msc, NULL);
    c64msc_poll(&rig.msc);
    CHECK_EQ(rig.msc.lost_writes, 1);

    // A write-protected card: the PC may only read.
    rig.dev.write_protected = true;
    to_usb();
    CHECK(!c64msc_writable(&rig.msc));
    CHECK_EQ(c64msc_write(&rig.msc, 0, 0, out, 64), -1);
    CHECK(pc_read10(0, in, 1));
    CHECK_EQ(rig.model.violations, 0);
    rig_free();
}

// Throughput of the card side at 25 MHz, from the model's bus time.
static void test_speed(void) {
    chunk = 64;
    rig_init(1024 * 64);
    to_usb();
    static uint8_t buf[512 * 128];
    fill(buf, sizeof(buf), 21);
    uint64_t t0 = rig.model.ns;
    for (unsigned i = 0; i < 16; i++) {
        CHECK(pc_write10(10000 + 128 * i, buf, 128));
    }
    const double wms = (double)(rig.model.ns - t0) / 1e6;
    t0 = rig.model.ns;
    for (unsigned i = 0; i < 16; i++) {
        CHECK(pc_read10(10000 + 128 * i, buf, 128));
    }
    const double rms = (double)(rig.model.ns - t0) / 1e6;
    printf("1 MB through the drive at 25 MHz (card bus time only): write %.0f ms (%.1f MB/s), read %.0f ms (%.1f MB/s)\n",
           wms, 1000.0 / wms, rms, 1000.0 / rms);
    CHECK(rms < 1000 && wms < 1000);  // faster than USB full speed can carry
    rig_free();
}

int main(void) {
    test_handover(64);
    test_handover(512);
    test_blocks();
    test_speed();
    return check_report("test_msc");
}
