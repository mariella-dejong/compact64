// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the SD card as a USB drive in the supervisor (firmware/
// supervisor/usb_card.c, #96), with the real handover (c64msc.c), card
// driver and FatFs on a model of the card.

#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"
#include "card_model.h"
#include "usb_card.h"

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

static card_model_t slot;
static bool in_slot;
static launch_card_t lcard;
static usb_card_t u;
static uint32_t now;
static int locked;
static char last_log[80];

static bool card_in(void) { return in_slot; }
static void feed(void) {}
static uint32_t h_millis(void *ctx) {
    (void)ctx;
    return now;
}
static void h_lock(void *ctx) {
    (void)ctx;
    CHECK(locked == 0, "locked twice");
    locked++;
}
static void h_unlock(void *ctx) {
    (void)ctx;
    locked--;
}
static void log_line(const char *line) { snprintf(last_log, sizeof(last_log), "%s", line); }

static void setup(void) {
    static BYTE work[FF_MAX_SS * 8];
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    free(slot.mem);
    c64sd_bus_t bus;
    model_init(&slot, &bus, MODEL_SDHC, 16384);
    launch_card_init(&lcard, &bus, card_in, feed);
    in_slot = true;
    c64sd_card_t card;
    c64sd_blockdev_t dev;
    CHECK(c64sd_init(&card, &bus, C64SD_FAST_HZ) == C64SD_OK, "card");
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    CHECK(f_mkfs("", &opt, work, sizeof(work)) == FR_OK, "format");
    c64sd_disk_attach(NULL);
    const c64msc_hooks_t hooks = {.millis = h_millis, .lock = h_lock, .unlock = h_unlock};
    usb_card_init(&u, &lcard, &hooks, log_line);
    last_log[0] = '\0';
}

// The main loop for so long.
static void loop_ms(uint32_t ms, bool offer, bool attached) {
    for (uint32_t i = 0; i < ms; i++) {
        now++;
        usb_card_step(&u, offer, attached);
        launch_card_poll(&lcard, now);
    }
}

static bool pc_has(void) { return u.msc.owner == C64MSC_USB; }

// The PC finds the drive: the first question gives the unit attention.
static bool pc_ready(void) {
    bool attention;
    return c64msc_ready(&u.msc, &attention) || (attention && c64msc_ready(&u.msc, &attention));
}

// The Datasette's image (#100) is closed before the PC gets the card.
static unsigned closed;  // while the card was still mounted
static void close_tape(void) {
    closed += lcard.mounted;  // not when an unmounted card is dropped
}

static void test_handover(void) {
    setup();
    lcard.unmounting = close_tape;
    CHECK(launch_card_mount(&lcard) == FR_OK, "the firmware has it");
    loop_ms(500, false, true);
    CHECK(!pc_has() && lcard.mounted && !usb_card_keeps_off(&u), "not while the C64 is on");
    CHECK(!pc_ready() && c64msc_blocks(&u.msc) == 0, "the PC sees no medium");
    loop_ms(500, true, false);
    CHECK(!pc_has() && lcard.mounted, "not without a PC");
    loop_ms(5, true, true);
    CHECK(closed == 1, "the tape image: %u", closed);
    CHECK(pc_has() && pc_ready() && c64msc_blocks(&u.msc) == 16384 && !lcard.mounted, "the PC has it");
    CHECK(usb_card_keeps_off(&u) && !strcmp(last_log, "usb: the PC has the SD card"), "log: %s", last_log);
    CHECK(launch_card_mount(&lcard) == FR_NOT_READY, "the firmware cannot mount it meanwhile");
    lcard.removed = true;        // a bounce of the card detect
    CHECK(launch_card_mount(&lcard) == FR_NOT_READY, "nor then");
    lcard.removed = false;
    launch_card_failed(&lcard);  // what `run` or `roms write` do after that
    loop_ms(5, true, true);
    CHECK(pc_has() && pc_ready() && usb_card_keeps_off(&u), "the PC keeps it");
    FIL f;
    CHECK(f_open(&f, "/x", FA_READ) != FR_OK, "nor read it");
    uint8_t first[512];
    CHECK(c64msc_read(&u.msc, 0, 0, first, 512) == 512 && first[510] == 0x55 && first[511] == 0xAA, "and can read it");
    // It writes, with the drive mounted, and a start is asked for.
    uint8_t buf[512], back[512];
    memset(buf, 0xA7, sizeof(buf));
    c64msc_prevent(&u.msc, true);
    CHECK(c64msc_write(&u.msc, 9000, 0, buf, 512) == 512, "write");
    loop_ms(5000, false, true);
    CHECK(pc_has() && usb_card_keeps_off(&u) && usb_card_pc_holds(&u), "it waits for the eject");
    c64msc_prevent(&u.msc, false);
    CHECK(c64msc_write(&u.msc, 9001, 0, buf, 512) == 512, "a last write");
    c64msc_start_stop(&u.msc, false, true);
    loop_ms(3, false, true);
    CHECK(!pc_has() && !usb_card_keeps_off(&u), "ejected: the card is back");
    CHECK(!memcmp(slot.mem + 9000 * 512, buf, 512) && !memcmp(slot.mem + 9001 * 512, buf, 512), "all of it is on the card");
    CHECK(c64msc_read(&u.msc, 0, 0, back, 512) < 0, "the PC cannot read any more");
    CHECK(launch_card_mount(&lcard) == FR_OK && f_open(&f, "/x", FA_WRITE | FA_CREATE_ALWAYS) == FR_OK &&
              f_close(&f) == FR_OK, "the firmware uses it again");
    // Ejected, but no start: offered again only after a new connection.
    loop_ms(5, true, true);
    CHECK(pc_has(), "again");
    c64msc_start_stop(&u.msc, false, true);
    loop_ms(100, true, true);
    CHECK(!pc_has(), "stays ejected");
    loop_ms(10, true, false);
    loop_ms(10, true, true);
    CHECK(pc_has(), "plugged in again");
    // Pulling the cable gives it back at once.
    c64msc_prevent(&u.msc, true);
    loop_ms(3, false, false);
    CHECK(!pc_has() && !usb_card_keeps_off(&u), "the cable");
    // A PC that does not keep it mounted: after a quiet second.
    loop_ms(10, true, true);
    CHECK(pc_has(), "again");
    loop_ms(C64MSC_QUIET_MS + 10, false, true);
    CHECK(!pc_has() && !usb_card_keeps_off(&u), "quiet");
    // Force.
    loop_ms(10, true, true);
    c64msc_prevent(&u.msc, true);
    loop_ms(2000, false, true);
    CHECK(pc_has(), "held");
    usb_card_force(&u);
    loop_ms(3, false, true);
    CHECK(!pc_has() && !usb_card_keeps_off(&u) && launch_card_mount(&lcard) == FR_OK, "force");
}

static void test_card(void) {
    // Taken out and put in while the PC has it.
    setup();
    loop_ms(100, true, true);
    CHECK(pc_has(), "the PC has it");
    in_slot = false;
    loop_ms(100, true, true);
    CHECK(!pc_has() && !usb_card_keeps_off(&u) && !pc_ready(), "taken out");
    in_slot = true;
    slot.ready = false;
    slot.crc_on = false;
    loop_ms(100, true, true);
    CHECK(pc_has() && pc_ready(), "put in");
    in_slot = false;
    loop_ms(100, false, true);
    CHECK(!usb_card_keeps_off(&u), "taken out while a start waits");
    // A dead card is tried once, not in every loop; another one works.
    setup();
    slot.never_ready = true;
    loop_ms(3, true, true);
    const unsigned commands = slot.commands;
    loop_ms(500, true, true);
    CHECK(!pc_has() && !usb_card_keeps_off(&u) && slot.commands == commands, "a dead card: %u, %u commands", commands,
          slot.commands);
    CHECK(!strcmp(last_log, "usb: the SD card does not start"), "log: %s", last_log);
    in_slot = false;
    loop_ms(100, true, true);
    setup();
    loop_ms(100, true, true);
    CHECK(pc_has(), "another card");
    // The same card works at the next attempt: after `usb off` and `usb on`,
    // or with the cable out and in.
    for (int cable = 0; cable < 2; cable++) {
        setup();
        slot.never_ready = true;
        loop_ms(100, true, true);
        slot.never_ready = false;
        loop_ms(100, true, true);
        CHECK(!pc_has(), "not by itself");
        loop_ms(5, cable, !cable);
        loop_ms(3000, true, true);
        CHECK(pc_has() && pc_ready(), "tried again after %s", cable ? "the cable" : "usb off");
    }
    // One without a file system: the PC can format it.
    setup();
    memset(slot.mem, 0, 512u * 64u);
    loop_ms(100, true, true);
    CHECK(pc_has() && pc_ready(), "not formatted");
}

int main(void) {
    test_handover();
    test_card();
    CHECK(slot.violations == 0, "the card's rules: %s", slot.first_violation);
    CHECK(locked == 0 && c64sd_lock_try(), "the locks were given back");
    printf("usb_card_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
