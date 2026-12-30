// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the video standard from the SD card (firmware/supervisor/
// video_card.c, #156), with the real card driver, FatFs and settings parser
// on a model of the card.

#define _POSIX_C_SOURCE 200809L  // pthread_barrier_t
#include <pthread.h>
#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"
#include "card_model.h"
#include "launch_card.h"
#include "video_card.h"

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
static uint32_t fed_ms, worst_gap;

static uint32_t slot_ms(void) { return (uint32_t)(slot.ns / 1000000u); }
static bool card_in(void) { return in_slot; }

static void feed(void) {
    const uint32_t gap = slot_ms() - fed_ms;
    worst_gap = gap > worst_gap ? gap : worst_gap;
    fed_ms = slot_ms();
}

static FRESULT h_mount(void *ctx) {
    (void)ctx;
    return launch_card_mount(&lcard);
}

static void h_failed(void *ctx) {
    (void)ctx;
    launch_card_drop(&lcard);
}

static const video_card_t hooks = {NULL, h_mount, h_failed, 20};

// The answer for the card as it is; *video starts as `flash`.
static video_card_result_t ask(c64set_video_t flash, c64set_video_t *video) {
    *video = flash;
    return video_card_read(&hooks, video);
}

// A new card with this settings file (NULL: none), not mounted yet.
static void new_card(const char *text, size_t len) {
    static BYTE work[FF_MAX_SS * 8];
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    launch_card_drop(&lcard);
    free(slot.mem);
    c64sd_bus_t bus;
    model_init(&slot, &bus, MODEL_SDHC, 16384);
    launch_card_init(&lcard, &bus, card_in, feed);
    in_slot = true;
    fed_ms = worst_gap = 0;
    // Formatted through the driver and a mount that fails first.
    c64sd_card_t card;
    c64sd_blockdev_t dev;
    CHECK(c64sd_init(&card, &bus, C64SD_FAST_HZ) == C64SD_OK, "card");
    c64sd_disk_card(&dev, &card);
    c64sd_disk_attach(&dev);
    static FATFS fs;
    CHECK(f_mkfs("", &opt, work, sizeof(work)) == FR_OK && f_mount(&fs, "", 1) == FR_OK, "format");
    if (text) {
        FIL f;
        UINT n;
        CHECK(f_open(&f, C64SET_PATH, FA_WRITE | FA_CREATE_ALWAYS) == FR_OK && f_write(&f, text, (UINT)len, &n) == FR_OK &&
                  n == len && f_close(&f) == FR_OK, "write the file");
    }
    f_unmount("");
    c64sd_disk_attach(NULL);
}

static void test_file(void) {
    static const struct {
        const char *text;
        video_card_result_t want;
        c64set_video_t video;
    } cases[] = {
        {"video = NTSC\n", VIDEO_CARD_SET, C64SET_NTSC},
        {"# mine\r\nVideo=ntsc", VIDEO_CARD_SET, C64SET_NTSC},
        {"video = PAL\n", VIDEO_CARD_SET, C64SET_PAL},
        {"video = PAL\nvideo = NTSC\n", VIDEO_CARD_SET, C64SET_NTSC},
        {"video = SECAM\n", VIDEO_CARD_INVALID, C64SET_PAL},
        {"video =\n", VIDEO_CARD_INVALID, C64SET_PAL},
        {"# video = NTSC\n", VIDEO_CARD_NO_LINE, C64SET_PAL},
        {"", VIDEO_CARD_NO_LINE, C64SET_PAL},
        {NULL, VIDEO_CARD_NO_FILE, C64SET_PAL},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        new_card(cases[i].text, cases[i].text ? strlen(cases[i].text) : 0);
        for (unsigned flash = 0; flash < 2; flash++) {  // also with the card mounted already
            c64set_video_t v;
            const video_card_result_t r = ask((c64set_video_t)flash, &v);
            CHECK(r == cases[i].want, "case %u: %s", i, video_card_text(r));
            CHECK(v == (r == VIDEO_CARD_SET ? cases[i].video : (c64set_video_t)flash), "case %u, flash %u: %d", i, flash, v);
        }
        CHECK(lcard.mounted, "the card stays mounted for the others");
    }
    // The largest file, with the line at its end, and one byte more.
    static char big[C64SET_MAX_SIZE + 1];
    static const char line[] = "\nvideo = NTSC";
    for (unsigned extra = 0; extra < 2; extra++) {
        const size_t n = C64SET_MAX_SIZE + extra;
        memset(big, '#', n);
        memcpy(big + n - strlen(line), line, strlen(line));
        new_card(big, n);
        c64set_video_t v;
        CHECK(ask(C64SET_PAL, &v) == (extra ? VIDEO_CARD_TOO_BIG : VIDEO_CARD_SET) && v == (extra ? C64SET_PAL : C64SET_NTSC),
              "%u bytes", (unsigned)n);
    }
}

static void test_card(void) {
    static const char ntsc[] = "video = NTSC\n";
    c64set_video_t v;
    // Another card at the next start-up.
    new_card("video = PAL\n", 12);
    CHECK(ask(C64SET_NTSC, &v) == VIDEO_CARD_SET && v == C64SET_PAL, "the first card");
    new_card(ntsc, sizeof(ntsc) - 1);
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_SET && v == C64SET_NTSC, "the second card");
    // None.
    launch_card_drop(&lcard);
    in_slot = false;
    CHECK(ask(C64SET_NTSC, &v) == VIDEO_CARD_NONE && v == C64SET_NTSC, "no card: the setting in flash");
    // One that takes 0.9 s to start: the watchdog (500 ms, hw.h) is fed.
    new_card(ntsc, sizeof(ntsc) - 1);
    slot.ready = false;
    slot.acmd41_calls = 0;
    slot.ready_after = 2200;
    fed_ms = slot_ms();
    worst_gap = 0;
    const uint32_t t0 = slot_ms();
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_SET && v == C64SET_NTSC, "a slow card");
    CHECK(slot_ms() - t0 > 500 && worst_gap < 50, "it took %u ms, the watchdog waited %u ms", slot_ms() - t0, worst_gap);
    // One that never starts.
    new_card(ntsc, sizeof(ntsc) - 1);
    slot.never_ready = true;
    slot.ready = false;
    worst_gap = 0;
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_NONE && v == C64SET_PAL && worst_gap < 50, "a dead card");
    // Read errors, with the card mounted: it is started again next time.
    new_card(ntsc, sizeof(ntsc) - 1);
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_SET, "mounted");
    slot.error_token = true;
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_ERROR && v == C64SET_PAL && !lcard.mounted, "a read error");
    slot.error_token = false;
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_SET && v == C64SET_NTSC, "it works again");
    // Not formatted.
    new_card(NULL, 0);
    memset(slot.mem, 0, 512u * 64u);
    CHECK(ask(C64SET_NTSC, &v) == VIDEO_CARD_ERROR && v == C64SET_NTSC, "no file system");
}

static pthread_barrier_t barrier;

static void *other_core(void *arg) {
    (void)arg;
    c64sd_lock();
    pthread_barrier_wait(&barrier);  // held
    pthread_barrier_wait(&barrier);  // asked
    c64sd_unlock();
    return NULL;
}

// The other core has the card: not waited for longer than lock_ms.
static void test_busy(void) {
    static const char ntsc[] = "video = NTSC\n";
    c64set_video_t v;
    new_card(ntsc, sizeof(ntsc) - 1);
    pthread_t t;
    pthread_barrier_init(&barrier, NULL, 2);
    pthread_create(&t, NULL, other_core, NULL);
    pthread_barrier_wait(&barrier);
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_BUSY && v == C64SET_PAL, "busy");
    pthread_barrier_wait(&barrier);
    pthread_join(t, NULL);
    CHECK(ask(C64SET_PAL, &v) == VIDEO_CARD_SET && v == C64SET_NTSC, "free again");
    CHECK(c64sd_lock_try(), "the lock was given back");
    c64sd_unlock();
}

int main(void) {
    test_file();
    test_card();
    test_busy();
    CHECK(slot.violations == 0, "the card's rules: %s", slot.first_violation);
    printf("video_card_test: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
