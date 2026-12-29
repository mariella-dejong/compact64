// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the supervisor's virtual Datasette (firmware/supervisor/
// tape.c, #100): .tap images from a FAT RAM disk (Compact64Sd) played by
// the Compact64Tape deck on the PIO model of tools/tape/test (pio_sim.h),
// read back by its model of the KERNAL's loader (kernal.h). Covers the
// card's lock (a second thread holds it, as core 1 would), the card taken
// out while a tape plays, and the flash-write rule of #243: a write only
// starts once sv_tape_flash_wait() allows it, and then a blackout of that
// length does not disturb the tape.

#define _XOPEN_SOURCE 700

#include <pthread.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "c64sd_disk.h"
#include "c64sd_lock.h"
#define PICO_NO_HARDWARE 1  // the program words only
#include "c64tape.pio.h"
#include "check.h"
#include "fatfs/ff.h"
#include "kernal.h"
#include "pio_sim.h"
#include "settings.h"
#include "tape.h"

static bool verbose;

// ---- The card: a FAT RAM disk ------------------------------------------------------

typedef struct {
    uint8_t *mem;
    uint32_t blocks;
} ramdisk_t;

static bool swapped;  // another card in the slot, not started: every access fails

// The state machine while the card starts or is read (sd_service()): a reset
// of the C64 begins and ends in there.
static bool reset_in_mount, reset_in_read;
static void hidden_reset(bool *when);

static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    hidden_reset(&reset_in_read);
    ramdisk_t *d = ctx;
    if (swapped || lba + count > d->blocks) {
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

static FATFS fs;
static ramdisk_t rd;
static c64sd_blockdev_t dev;
static bool card_in = true;
static unsigned mounts;

static FRESULT mount(void *ctx) {
    (void)ctx;
    mounts++;
    hidden_reset(&reset_in_mount);
    return card_in ? FR_OK : FR_NOT_READY;
}

// As launch_card_drop() and the next mount: the card in the slot is started.
static unsigned fails;
static bool open_at_fail;
static void card_failed(void *ctx);

static void put(const char *path, const void *data, uint32_t len) {
    FIL f;
    UINT n;
    FRESULT r = f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS);
    if (r == FR_OK) {
        r = f_write(&f, data, len, &n);
        (void)f_close(&f);
    }
    if (r != FR_OK) {
        printf("cannot write %s: %d\n", path, r);
        exit(EXIT_FAILURE);
    }
}

static uint8_t hdr[192];

// A .tap file: the header, then the pulse data.
static uint8_t *make_tap(uint8_t version, const uint8_t *pulses, uint32_t n, uint32_t *size) {
    uint8_t *p = calloc(1, 20 + n);
    memcpy(p, "C64-TAPE-RAW", 12);
    p[12] = version;
    p[16] = (uint8_t)n;
    p[17] = (uint8_t)(n >> 8);
    p[18] = (uint8_t)(n >> 16);
    p[19] = (uint8_t)(n >> 24);
    memcpy(p + 20, pulses, n);
    *size = 20 + n;
    return p;
}

static void make_card(void) {
    static BYTE work[FF_MAX_SS * 8];
    rd.blocks = 8192;  // 4 MB
    rd.mem = calloc(rd.blocks, 512);
    dev = (c64sd_blockdev_t){&rd, NULL, rd_read, rd_write, rd_blocks, false};
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    if (f_mkfs("", &opt, work, sizeof(work)) != FR_OK || f_mount(&fs, "", 1) != FR_OK) {
        printf("cannot make the RAM disk\n");
        exit(EXIT_FAILURE);
    }
    // A KERNAL tape: a gap as after a rewind, then a header block and its repeat.
    static uint8_t buf[60000];
    kenc_t k = {buf, 0, sizeof(buf)};
    kenc_header(hdr, "COMPACT 64 TEST", 0x0801, 0x1234);
    kenc_pulse(&k, 0);
    kenc_pulse(&k, 0x90);
    kenc_pulse(&k, 0xc1);
    kenc_pulse(&k, 0x03);
    kenc_block(&k, hdr, 192, 1500);
    uint32_t size;
    uint8_t *tap = make_tap(1, buf, k.len, &size);
    f_mkdir("/Tapes");
    put("/Tapes/kernal.tap", tap, size);
    free(tap);
    // A turbo tape: 8000 short pulses (25 and 35 * 8 cycles), about 1.9 s.
    static uint8_t turbo[8000];
    for (unsigned i = 0; i < sizeof(turbo); i++) {
        turbo[i] = (i & 1u) ? 0x23 : 0x19;
    }
    tap = make_tap(1, turbo, sizeof(turbo), &size);
    put("/Tapes/turbo.tap", tap, size);
    free(tap);
    // Not tapes.
    put("/Tapes/game.prg", "\x01\x08\x00\x00", 4);
    put("/Tapes/notes.txt", "hello", 5);
    put("/Tapes/broken.tap", "C64-TAPE-RAX\x01\x00\x00\x00\x04\x00\x00\x00\x30\x30\x30\x30", 24);
    tap = make_tap(3, turbo, 16, &size);
    put("/Tapes/version3.tap", tap, size);
    free(tap);
}

static uint32_t sim_now_ms(void *ctx);

// ---- The rig: the deck on the PIO model (as in tools/tape/test) -------------------------

#define PIO_HZ 150000000u  // the supervisor's clock
#define RING_WORDS 2048u   // C64TAPE_RP2350_RING_WORDS

typedef struct {
    pio_sim_t sim;
    c64tape_deck_t deck;
    c64tape_port_t port;
    uint32_t ring[RING_WORDS];
    c64tape_mark_t marks[RING_WORDS / 2];
    bool sense_driven, sense_external;
    unsigned presses;  // CASS_SENSE driven low
    bool running;
    uint32_t stopped_played;
    uint32_t written;
    bool blackout;
} rig_t;

static rig_t r;

static void r_refill(void *ctx) {
    rig_t *g = ctx;
    if (g->running && !g->blackout && g->written != g->sim.avail) {
        g->sim.avail = g->written;
    }
}

static void r_start(void *ctx) {
    rig_t *g = ctx;
    sim_restart(&g->sim);
    g->sim.y = PIO_HZ / 10u / 2u;  // C64TAPE_SPINUP_MS
    g->sim.ring = g->ring;
    g->sim.mask = RING_WORDS - 1u;
    g->sim.refill = r_refill;
    g->sim.refill_ctx = g;
    g->written = 0;
    g->running = true;
}

static void r_stop(void *ctx) {
    rig_t *g = ctx;
    if (g->running) {
        g->stopped_played = g->sim.pulled;
    }
    g->running = false;
    g->sim.avail = g->sim.pulled;  // the DMA is aborted
    sim_set_pindir(&g->sim, false);
}

static void r_written(void *ctx, uint32_t words) {
    rig_t *g = ctx;
    g->written = words;
    if (g->sim.pulled == g->sim.avail) {
        r_refill(g);
    }
}

static uint32_t r_given(void *ctx) {
    return ((rig_t *)ctx)->sim.avail;
}

static uint32_t r_played(void *ctx) {
    rig_t *g = ctx;
    return g->running ? g->sim.pulled : g->stopped_played;
}

static bool r_idle(void *ctx) {
    rig_t *g = ctx;
    return !g->running ||
           (g->sim.pulled == g->sim.avail && g->written == g->sim.avail && g->sim.pc == 0 && !g->sim.pindir);
}

static bool r_sense_low(void *ctx) {
    rig_t *g = ctx;
    return g->sense_external || g->sense_driven;
}

static void r_sense_drive(void *ctx, bool low) {
    ((rig_t *)ctx)->sense_driven = low;
    ((rig_t *)ctx)->presses += low;
}

static bool r_motor_on(void *ctx) {
    rig_t *g = ctx;
    return !sim_motor_off(&g->sim, g->sim.cycle);
}

static void rig_init(void) {
    static bool once;
    if (once) {
        sim_free(&r.sim);
    }
    once = true;
    memset(&r, 0, sizeof(r));
    sim_init(&r.sim, c64tape_program_instructions, sizeof(c64tape_program_instructions) / 2, c64tape_wrap_target,
             c64tape_wrap, 400000);
    r.port = (c64tape_port_t){&r,     r_start,     r_stop,        r_written,  r_played,
                              r_idle, r_sense_low, r_sense_drive, r_motor_on, r_given};
    c64tape_config_t cfg;
    c64tape_default_config(&cfg, PIO_HZ, C64TAPE_PAL_PHI2_HZ);
    c64tape_deck_init(&r.deck, &r.port, &cfg, r.ring, r.marks, RING_WORDS);
}

// ---- The service ---------------------------------------------------------------------

static sv_tape_t t;
static char last_log[400];

static void hidden_reset(bool *when) {
    if (*when) {
        *when = false;
        sv_tape_c64_stopped(&t);
    }
}

static void card_failed(void *ctx) {
    (void)ctx;
    fails++;
    open_at_fail = t.open;
    swapped = false;
    f_unmount("");
    (void)f_mount(&fs, "", 1);
}
static unsigned logs_motor, logs_end, logs_refused;

static void log_line(void *ctx, const char *line) {
    (void)ctx;
    snprintf(last_log, sizeof(last_log), "%s", line);
    logs_motor += strstr(line, "tape motor") != NULL;
    logs_end += strstr(line, "end of tape") != NULL;
    logs_refused += strstr(line, "flash write refused") != NULL;
    if (verbose) {
        printf("    %s\n", line);
    }
}

static void service_reset(void) {
    if (t.open) {
        (void)sv_tape_eject(&t);
    }
    rig_init();
    sv_tape_config_t cfg;
    sv_tape_default_config(&cfg);
    cfg.deck = &r.deck;
    cfg.mount = mount;
    cfg.card_failed = card_failed;
    cfg.log = log_line;
    sv_tape_init(&t, &cfg);
    card_in = true;
    logs_motor = logs_end = logs_refused = 0;
}

static uint64_t ms_cycles(uint32_t ms) {
    return (uint64_t)ms * (PIO_HZ / 1000u);
}

// One pass of the main loop per simulated ms.
static unsigned dry;

static double poll_most_us;  // the longest sv_tape_poll(), wall clock

static void pass(void) {
    struct timespec a, b;
    clock_gettime(CLOCK_MONOTONIC, &a);
    sv_tape_poll(&t);
    clock_gettime(CLOCK_MONOTONIC, &b);
    const double us = (double)(b.tv_sec - a.tv_sec) * 1e6 + (double)(b.tv_nsec - a.tv_nsec) / 1e3;
    poll_most_us = us > poll_most_us ? us : poll_most_us;
    if (sim_run(&r.sim, r.sim.cycle + ms_cycles(1)) && r.deck.state == C64TAPE_PLAYING && !r.deck.source_done) {
        dry++;
    }
}

// What the C64 measured, through the KERNAL loader model: the copies read.
static unsigned decode(kdec_t *k) {
    if (r.sim.nfalls < 2) {
        memset(k, 0, sizeof(*k));
        return 0;
    }
    double *iv = calloc(r.sim.nfalls, sizeof(double));
    for (size_t i = 1; i < r.sim.nfalls; i++) {
        iv[i - 1] = (double)(r.sim.falls[i] - r.sim.falls[i - 1]) * C64TAPE_PAL_PHI2_HZ / PIO_HZ;
    }
    const unsigned n = kdec_run(k, iv, r.sim.nfalls - 1);
    free(iv);
    return n;
}

static bool header_ok(const kdec_t *k) {
    return k->copies == 2 && !k->parity_errors && !memcmp(k->data[0], hdr, 192) && !memcmp(k->data[1], hdr, 192);
}

// ---- The other core: a thread that holds the card's lock when asked --------------------

static pthread_mutex_t hm = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t hc = PTHREAD_COND_INITIALIZER;
static bool want_hold, holding, quit_holder;

static void *holder(void *arg) {
    (void)arg;
    pthread_mutex_lock(&hm);
    while (!quit_holder) {
        if (want_hold && !holding) {
            pthread_mutex_unlock(&hm);
            c64sd_lock();
            pthread_mutex_lock(&hm);
            holding = true;
            pthread_cond_broadcast(&hc);
        } else if (!want_hold && holding) {
            c64sd_unlock();
            holding = false;
            pthread_cond_broadcast(&hc);
        } else {
            pthread_cond_wait(&hc, &hm);
        }
    }
    pthread_mutex_unlock(&hm);
    return NULL;
}

static void other_core_holds(bool on) {
    pthread_mutex_lock(&hm);
    want_hold = on;
    pthread_cond_broadcast(&hc);
    while (holding != on) {
        pthread_cond_wait(&hc, &hm);
    }
    pthread_mutex_unlock(&hm);
}

// ---- Tests -----------------------------------------------------------------------------

// An error text, NULL for none.
static bool eq(const char *got, const char *want) {
    return got && !strcmp(got, want);
}

static void test_errors(void) {
    service_reset();
    CHECK(eq(sv_tape_play(&t), "NO TAPE"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes/none.tap"), "NOT FOUND"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes/game.prg"), "NOT A TAP FILE"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes/notes.txt"), "NOT A TAP FILE"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes"), "NOT A TAP FILE"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes/broken.tap"), "DAMAGED TAP FILE"));
    CHECK(eq(sv_tape_insert(&t, "/Tapes/version3.tap"), "DAMAGED TAP FILE"));
    CHECK(r.deck.state == C64TAPE_EMPTY && !t.open);
    card_in = false;
    CHECK(eq(sv_tape_insert(&t, "/Tapes/kernal.tap"), "NO CARD"));
    card_in = true;
    other_core_holds(true);
    CHECK(eq(sv_tape_insert(&t, "/Tapes/kernal.tap"), "CARD BUSY"));
    other_core_holds(false);
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL && r.deck.state == C64TAPE_STOPPED && t.open);
    CHECK(!t.error[0] && !strcmp(t.path, "/Tapes/kernal.tap"));
    // A real Datasette holds PLAY down: refused, nothing driven.
    r.sense_external = true;
    CHECK(eq(sv_tape_play(&t), "PLAY IS ALREADY PRESSED") && !r.sense_driven);
    r.sense_external = false;
    // PLAY reads the card: it waits for the lock at most lock_ms.
    other_core_holds(true);
    CHECK(eq(sv_tape_play(&t), "CARD BUSY") && r.deck.state == C64TAPE_STOPPED);
    other_core_holds(false);
    CHECK(sv_tape_play(&t) == NULL && r.deck.state == C64TAPE_PLAYING && r.sense_driven);
    CHECK(sv_tape_play(&t) == NULL);  // already playing
    sv_tape_stop(&t);
    CHECK(r.deck.state == C64TAPE_STOPPED && !r.sense_driven);
    CHECK(sv_tape_eject(&t) && r.deck.state == C64TAPE_EMPTY && !t.open && !t.path[0]);
    char line[400];
    sv_tape_status_line(&t, line, sizeof(line));
    CHECK(!strncmp(line, "tape state=empty file=- ", 24));
    printf("errors: not found, not a .tap, damaged, version 3, no card, card busy, PLAY already pressed\n");
}

static void test_kernal_tape(void) {
    service_reset();
    dry = 0;
    // The motor stops for 0.5 s in the leader, as the KERNAL does between
    // finding a header and loading.
    const uint64_t toggles[] = {ms_cycles(500), ms_cycles(1000)};
    r.sim.toggles = toggles;
    r.sim.ntoggles = 2;
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL);
    CHECK(sv_tape_play(&t) == NULL);
    // Core 1 takes the card for 30 ms out of every 100. The main loop never
    // waits for it: a poll that finds it taken returns at once.
    unsigned ms = 0;
    double held_most_us = 0;
    while (r.deck.state == C64TAPE_PLAYING && ms < 20000) {
        if (ms % 100u == 0) {
            other_core_holds(true);
        } else if (ms % 100u == 30) {
            other_core_holds(false);
        }
        poll_most_us = 0;
        pass();
        if (ms % 100u < 30 && poll_most_us > held_most_us) {
            held_most_us = poll_most_us;
        }
        ms++;
    }
    other_core_holds(false);
    CHECK(held_most_us < 2000.0);
    pass();  // the last poll sees the end
    kdec_t k;
    decode(&k);
    CHECK(header_ok(&k));
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK(t.lock_misses > 100);
    CHECK(r.deck.state == C64TAPE_STOPPED && r.deck.at_end && !r.sense_driven);
    CHECK(logs_end == 1 && logs_motor >= 2);
    char line[400];
    sv_tape_status_line(&t, line, sizeof(line));
    CHECK(strstr(line, "state=stopped file=/Tapes/kernal.tap") && strstr(line, "end=1 underruns=0"));
    printf("KERNAL tape from the card: header \"%.16s\" read, both copies, %lu polls missed the card's lock "
           "(held 30 %% of the time by the other core), motor paused, stopped at the end\n",
           (const char *)k.data[0] + 5, (unsigned long)t.lock_misses);
    // PLAY at the end plays it again from the start.
    CHECK(sv_tape_play(&t) == NULL && c64tape_position_counter(&r.deck) == 0);  // the model starts again at cycle 0
    for (unsigned i = 0; i < 600; i++) {
        pass();  // the spin-up, the gap of 0.25 s, then the leader
    }
    CHECK(r.sim.nfalls > 100);
    sv_tape_stop(&t);
}

static void test_card_gone(void) {
    service_reset();
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL && sv_tape_play(&t) == NULL);
    for (unsigned i = 0; i < 300; i++) {
        pass();
    }
    // sd_hw_poll(): the card is out; with its lock, the tape comes out first.
    c64sd_lock();
    sv_tape_card_gone(&t);
    c64sd_unlock();
    CHECK(r.deck.state == C64TAPE_EMPTY && !t.open && !r.sense_driven && !r.running);
    for (unsigned i = 0; i < 50; i++) {
        pass();  // nothing more is read
    }
    CHECK(r.deck.state == C64TAPE_EMPTY);
    printf("card taken out while playing: PLAY released, the image closed\n");
}

// A card swapped faster than the card detect sees: the first access fails,
// and the next one has a card that was started again.
static void test_card_swapped(void) {
    service_reset();
    fails = 0;
    CHECK(eq(sv_tape_insert(&t, "/Tapes/none.tap"), "NOT FOUND") && eq(sv_tape_insert(&t, "/Tapes/broken.tap"), "DAMAGED TAP FILE"));
    CHECK(fails == 0);  // the card is fine
    swapped = true;
    CHECK(eq(sv_tape_insert(&t, "/Tapes/turbo.tap"), "NO CARD") && fails == 1 && !open_at_fail);
    CHECK(sv_tape_insert(&t, "/Tapes/turbo.tap") == NULL && t.open);
    // While it plays: the tape stops where the ring ends and comes out.
    CHECK(sv_tape_play(&t) == NULL);
    for (unsigned i = 0; i < 200; i++) {
        pass();
    }
    swapped = true;
    unsigned ms = 0;
    while (r.deck.state == C64TAPE_PLAYING && ms++ < 5000) {
        pass();
    }
    CHECK(fails == 2 && !open_at_fail && !t.open && r.deck.state == C64TAPE_EMPTY && !r.sense_driven);
    CHECK(eq(t.error, "NO CARD"));
    CHECK(sv_tape_insert(&t, "/Tapes/turbo.tap") == NULL && sv_tape_play(&t) == NULL);
    (void)sv_tape_eject(&t);
    printf("card swapped without the card detect: one error, then the new card is started\n");
}

// A reset that begins and ends while PLAY, or `tape <path>`, waits for the
// card: PLAY is not pressed at a C64 that has started again.
static void test_reset_in_card_wait(void) {
    service_reset();
    reset_in_mount = true;
    CHECK(eq(sv_tape_insert_play(&t, "/Tapes/turbo.tap"), "RESET BEFORE PLAY") && !reset_in_mount);
    CHECK(r.deck.state == C64TAPE_STOPPED && t.open);
    reset_in_read = true;
    CHECK(eq(sv_tape_play(&t), "RESET BEFORE PLAY") && !reset_in_read);
    CHECK(r.deck.state == C64TAPE_STOPPED && t.open && !r.running && !r.sense_driven);
    for (unsigned i = 0; i < 300; i++) {
        pass();
    }
    CHECK_EQ(r.presses, 0);
    CHECK_EQ(r.sim.nfalls, 0);
    // Asked for again: from the start, complete.
    dry = 0;
    CHECK(sv_tape_play(&t) == NULL && r.presses == 1);
    // A reset now keeps PLAY down, as on a real C64.
    sv_tape_c64_stopped(&t);
    while (r.deck.state == C64TAPE_PLAYING && sim_now_ms(NULL) < 10000) {
        pass();
    }
    CHECK(r.deck.at_end && dry == 0 && r.deck.underruns == 0);
    CHECK_EQ(r.sim.nfalls, 8000);
    CHECK(sv_tape_insert_play(&t, "/Tapes/turbo.tap") == NULL && r.presses == 2);
    (void)sv_tape_eject(&t);
    printf("reset within a wait for the card: PLAY not pressed, and the next PLAY plays the whole tape\n");
}

static uint32_t sim_now_ms(void *ctx) {
    (void)ctx;
    return (uint32_t)(r.sim.cycle / (PIO_HZ / 1000u));
}

static void sim_idle(void *ctx) {
    (void)ctx;
    if (sim_run(&r.sim, r.sim.cycle + ms_cycles(1)) && !r.deck.source_done) {
        dry++;
    }
}

// A flash write: interrupts off for its worst case, nothing but the PIO and
// the DMA running.
static void blackout(uint32_t us) {
    r.blackout = true;
    if (sim_run(&r.sim, r.sim.cycle + (uint64_t)us * (PIO_HZ / 1000000u)) && !r.deck.source_done) {
        dry++;
    }
    r.blackout = false;
    r_refill(&r);  // the interrupt that was held back
}

static void test_flash_kernal(void) {
    service_reset();
    dry = 0;
    CHECK(sv_tape_flash_ok(&t, SV_TAPE_ERASE_US));  // no tape
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL && sv_tape_play(&t) == NULL);
    unsigned writes = 0, ms = 0;
    uint32_t waited_most = 0;
    while (r.deck.state == C64TAPE_PLAYING && ms < 20000) {
        if (ms % 250u == 100u) {
            // A settings save: an erase, then a page.
            const uint32_t t0 = sim_now_ms(NULL);
            if (sv_tape_flash_wait(&t, SV_TAPE_ERASE_US, 1000, sim_now_ms, sim_idle, NULL)) {
                const uint32_t w = sim_now_ms(NULL) - t0;
                waited_most = w > waited_most ? w : waited_most;
                blackout(SV_TAPE_ERASE_US);
                CHECK(sv_tape_flash_wait(&t, SV_TAPE_PROGRAM_US, 1000, sim_now_ms, sim_idle, NULL));
                blackout(SV_TAPE_PROGRAM_US);
                writes++;
            }
        }
        pass();
        ms = sim_now_ms(NULL);
    }
    pass();
    kdec_t k;
    decode(&k);
    CHECK(header_ok(&k));
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK(writes >= 5);
    CHECK_EQ(t.flash_refused, 0);
    printf("KERNAL tape: %u settings saves (400 ms erase, 3 ms page) while it played, each waited for "
           "sv_tape_flash_wait() (up to %lu ms): header read, no gap\n",
           writes, (unsigned long)waited_most);

    // The same blackouts without asking: the tape breaks.
    service_reset();
    dry = 0;
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL && sv_tape_play(&t) == NULL);
    ms = 0;
    while (r.deck.state == C64TAPE_PLAYING && ms < 20000) {
        if (ms % 250u == 100u) {
            blackout(SV_TAPE_ERASE_US);
        }
        pass();
        ms = sim_now_ms(NULL);
    }
    pass();
    decode(&k);
    CHECK(dry > 0 && !header_ok(&k));
    printf("the same saves without the rule: the ring ran dry %u times, header lost\n", dry);
}

static void test_flash_turbo(void) {
    service_reset();
    dry = 0;
    CHECK(sv_tape_insert(&t, "/Tapes/turbo.tap") == NULL && sv_tape_play(&t) == NULL);
    for (unsigned i = 0; i < 200; i++) {
        pass();
    }
    // A turbo tape never leaves 400 ms in the ring: the save waits and
    // gives up, the tape goes on.
    CHECK(!sv_tape_flash_wait(&t, SV_TAPE_ERASE_US, 600, sim_now_ms, sim_idle, NULL));
    CHECK(t.flash_refused == 1 && logs_refused == 1);
    // A page is short enough.
    CHECK(sv_tape_flash_wait(&t, SV_TAPE_PROGRAM_US, 600, sim_now_ms, sim_idle, NULL));
    blackout(SV_TAPE_PROGRAM_US);
    while (r.deck.state == C64TAPE_PLAYING && sim_now_ms(NULL) < 10000) {
        pass();
    }
    pass();
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK(r.deck.at_end);
    // Stopped: no limit.
    CHECK(sv_tape_flash_ok(&t, SV_TAPE_ERASE_US));
    printf("turbo tape: an erase waits 600 ms and is refused while it plays, a page goes; once stopped "
           "the erase is allowed\n");
}

// ---- The settings store (settings.c, #111) with the rule before the erase and
// before the page, as flash_begin() in hw.cpp has it ----

static uint8_t nor[SV_FLASH_SLOTS][SV_FLASH_SLOT_SIZE];
static unsigned erases, programs;
static uint32_t gate_most_ms;  // the longest wait in the rule itself

static bool gate(uint32_t worst_us) {
    const uint32_t t0 = sim_now_ms(NULL);
    const bool go = sv_tape_flash_wait(&t, worst_us, 1200, sim_now_ms, sim_idle, NULL);  // TAPE_HW_FLASH_WAIT_MS
    const uint32_t w = sim_now_ms(NULL) - t0;
    gate_most_ms = w > gate_most_ms ? w : gate_most_ms;
    if (go) {
        blackout(10000);  // core 1 answers as late as it may
        blackout(worst_us);
    }
    return go;
}

static int nor_read(void *ctx, unsigned slot, uint32_t off, void *buf, size_t len) {
    (void)ctx;
    memcpy(buf, &nor[slot][off], len);
    return 0;
}

static int nor_erase(void *ctx, unsigned slot) {
    (void)ctx;
    if (!gate(SV_TAPE_ERASE_US)) {
        return -1;
    }
    memset(nor[slot], 0xFF, sizeof(nor[slot]));
    erases++;
    return 0;
}

static int nor_program(void *ctx, unsigned slot, uint32_t off, const void *data, size_t len) {
    (void)ctx;
    if (!gate(SV_TAPE_PROGRAM_US)) {
        return -1;
    }
    memcpy(&nor[slot][off], data, len);
    programs++;
    return 0;
}

static const sv_flash_t nor_if = {NULL, nor_read, nor_erase, nor_program};

// save_settings_pending(): once per pass of the main loop, without waiting.
static bool save_pending(sv_store_t *st, const sv_settings_t *s, bool *pending) {
    if (!*pending || !sv_tape_flash_ok(&t, SV_TAPE_ERASE_US)) {
        return false;
    }
    *pending = false;
    CHECK_EQ(sv_store_save(st, s), 0);
    return true;
}

static void test_settings(void) {
    memset(nor, 0xFF, sizeof(nor));
    sv_store_t st, again;
    (void)sv_store_load(&st, &nor_if);
    sv_settings_t s = st.cur;

    // A change every 0.6 s while a KERNAL tape plays, with slow passes of the
    // main loop (5 ms).
    service_reset();
    dry = gate_most_ms = 0;
    CHECK(sv_tape_insert(&t, "/Tapes/kernal.tap") == NULL && sv_tape_play(&t) == NULL);
    unsigned saves = 0;
    uint32_t t_change = 0, late_most = 0;
    bool pending = false;
    while (r.deck.state == C64TAPE_PLAYING && sim_now_ms(NULL) < 20000) {
        if (!pending && sim_now_ms(NULL) - t_change >= 600) {
            t_change = sim_now_ms(NULL);
            s.drive_device = (uint8_t)(s.drive_device == 8 ? 9 : 8);
            pending = true;
        }
        const uint32_t late = sim_now_ms(NULL) - t_change;
        if (save_pending(&st, &s, &pending)) {
            saves++;
            late_most = late > late_most ? late : late_most;
            CHECK(sv_store_load(&again, &nor_if) >= 0 && again.cur.drive_device == s.drive_device);
        }
        for (unsigned i = 0; i < 5; i++) {
            sim_idle(NULL);
        }
        sv_tape_poll(&t);
    }
    pass();
    kdec_t k;
    decode(&k);
    CHECK(header_ok(&k));
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK(saves >= 4 && erases == saves && programs == saves);
    CHECK_EQ(t.flash_refused, 0);
    CHECK(gate_most_ms <= 20);  // the main loop is not held up
    printf("settings.c while a KERNAL tape played: %u saves, each at most %lu ms after the change, the rule itself "
           "waited %lu ms at most: header read, no gap\n",
           saves, (unsigned long)late_most, (unsigned long)gate_most_ms);

    // A turbo tape: a save that is forced is refused before the erase and the
    // stored copy stays; a pending one is done when the tape has ended.
    service_reset();
    dry = 0;
    CHECK(sv_tape_insert(&t, "/Tapes/turbo.tap") == NULL && sv_tape_play(&t) == NULL);
    for (unsigned i = 0; i < 100; i++) {
        pass();
    }
    const sv_settings_t old = st.cur;
    const unsigned e0 = erases;
    s.standard = !s.standard;
    CHECK(sv_store_save(&st, &s) < 0 && erases == e0);
    CHECK(sv_store_load(&again, &nor_if) >= 0 && !memcmp(&again.cur, &old, sizeof(old)));
    CHECK_EQ(t.flash_refused, 1);
    pending = true;
    while (r.deck.state == C64TAPE_PLAYING && sim_now_ms(NULL) < 10000) {
        if (save_pending(&st, &s, &pending)) {
            // Only once the rest of the tape is with the DMA.
            CHECK(r.deck.source_done);
        }
        pass();
    }
    pass();
    (void)save_pending(&st, &s, &pending);
    CHECK(!pending && erases == e0 + 1);
    CHECK(sv_store_load(&again, &nor_if) >= 0 && again.cur.standard == s.standard);
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK_EQ(r.sim.nfalls, 8000);
    printf("settings.c while a turbo tape played: refused before the erase, saved at the end of the tape, no gap\n");
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    make_card();
    pthread_t th;
    pthread_create(&th, NULL, holder, NULL);
    test_errors();
    test_kernal_tape();
    test_card_gone();
    test_card_swapped();
    test_reset_in_card_wait();
    test_flash_kernal();
    test_flash_turbo();
    test_settings();
    pthread_mutex_lock(&hm);
    quit_holder = true;
    pthread_cond_broadcast(&hc);
    pthread_mutex_unlock(&hm);
    pthread_join(th, NULL);
    sim_free(&r.sim);
    return check_report("tape_test");
}
