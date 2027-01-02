// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of core 0's part of the emulated 1541 (#408): single sectors from
// core 1 to the image on the SD card (disk_queue.c, drive_card.c), and the
// drive's ROM (drive_rom.c). No 1541 and nothing of its ROM is needed.
//
// - The handover alone: the two cores as coroutines that take turns at every step
//   of disk_queue.c, in random orders, and as two threads.
// - With the card in memory of drive_save_test.c (included here): random sector
//   writes, also while core 0 uses the card, with the supply cut, the card
//   stopped, torn blocks, and a card that a PC has changed.
// - With the SD card driver and its model of a card: times, and the card's errors.
//
// Each write has a number that is in its 256 bytes, so the test sees on the card
// which write a sector is from, whether it is whole, and whether the order is right.

#define DRIVE_SAVE_TEST_NO_MAIN
#include "drive_save_test.c"

#include <ucontext.h>

#include "drive_rom.h"

static void queue_step(void);
#define DISK_QUEUE_STEP() queue_step()
#include "disk_queue.c"

static void (*step_hook)(void);  // what the other core does in between
static void queue_step(void) {
    if (step_hook) {
        step_hook();
    }
}

// ---- The handover, without a card ----

static disk_queue_t q;
static _Alignas(4) uint8_t q_ram[D64_MAX_SECTORS * 256u];
static uint32_t q_card[D64_MAX_SECTORS];  // the write that each sector is from
#define Q_LOG (1u << 22)
static uint16_t *q_log;                   // the sector of each write
static uint32_t q_begun[D64_MAX_SECTORS]; // the last write of each, also when it is not complete
static uint32_t q_writes;
static unsigned q_again, q_idle;

static uint32_t q_word(uint32_t write, unsigned i) { return (write * 64u + i) * 2654435769u; }

static bool q_put(unsigned index) {
    uint8_t b[257];
    const uint32_t n = q_writes + 1;
    for (unsigned i = 0; i < 64; i++) {
        const uint32_t w = q_word(n, i);
        memcpy(b + 1 + 4 * i, &w, 4);  // not aligned
    }
    q_log[n] = (uint16_t)index;
    q_begun[index] = n;
    q_writes = n;
    return disk_queue_put(&q, index, &q_ram[256u * index], b + 1);
}

// The number of the write, or a failure if the 256 bytes are not all from one.
static uint32_t q_number(const uint8_t *b) {
    uint32_t w, n;
    memcpy(&w, b, 4);
    n = w * 340573321u / 64u;  // the inverse of the factor above
    bool whole = true;
    for (unsigned i = 0; i < 64; i++) {
        memcpy(&w, b + 4 * i, 4);
        whole = whole && w == q_word(n, i);
    }
    CHECK(whole, "a torn sector");
    return n;
}

// One sector, as raw_step() of drive_card.c does it.
static bool q_save(bool order) {
    unsigned i;
    uint16_t stamp;
    uint8_t b[256];
    if (!disk_queue_next(&q, &i, &stamp)) {
        q_idle += disk_queue_any(&q);
        return false;
    }
    if (!disk_queue_copy(&q, i, stamp, &q_ram[256u * i], b)) {
        q_again++;
        return true;
    }
    const uint32_t n = q_number(b);
    CHECK(q_log[n] == i && n > q_card[i], "sector %u: write %u after %u", i, n, q_card[i]);
    // Every write before this one is on the card, or its sector is written again.
    for (uint32_t k = n; order && k-- > 1 && n - k < 400;) {
        const unsigned s = q_log[k];
        CHECK(s == i || q_card[s] >= k || q_begun[s] > n, "write %u before %u (sector %u)", n, k, s);
    }
    q_card[i] = n;
    disk_queue_done(&q, stamp);
    return true;
}

static void q_start(void) {
    if (!q_log) {
        q_log = malloc(Q_LOG * sizeof(*q_log));
    }
    disk_queue_reset(&q);
    memset(q_card, 0, sizeof(q_card));
    memset(q_begun, 0, sizeof(q_begun));
    q_writes = 0;
    q_again = q_idle = 0;
}

static ucontext_t main_ctx, core_ctx[2];
static unsigned core_now;
static bool core_over[2];
static unsigned core1_puts;
static unsigned q_range;

static void co_step(void) { swapcontext(&core_ctx[core_now], &main_ctx); }
static void co_core1(void) {
    for (unsigned i = 0; i < core1_puts; i++) {
        q_put(rnd(4) ? rnd(q_range) : rnd(D64_MAX_SECTORS));
        co_step();
    }
    core_over[1] = true;
    co_step();
}
static void co_core0(void) {
    while (!core_over[1] || disk_queue_any(&q)) {
        q_save(true);
        co_step();
    }
    core_over[0] = true;
    co_step();
}

static void co_start(unsigned i, void (*fn)(void)) {
    static char stack[2][128 * 1024];
    core_over[i] = false;
    getcontext(&core_ctx[i]);
    core_ctx[i].uc_stack.ss_sp = stack[i];
    core_ctx[i].uc_stack.ss_size = sizeof(stack[i]);
    core_ctx[i].uc_link = NULL;
    makecontext(&core_ctx[i], fn, 0);
}

static void t_turns(void) {
    unsigned again = 0, idle = 0;
    uint64_t switches = 0, writes = 0;
    for (unsigned seed = 1; seed <= 4000; seed++) {
        rnd_state = seed * 7919;
        q_start();
        q_range = 1 + rnd(5);
        core1_puts = 5 + rnd(60);
        q.seq = q.done = (uint16_t)(rnd(2) ? 0u - rnd(50) : rnd(65536));  // also over the end of the numbers
        co_start(0, co_core0);
        co_start(1, co_core1);
        step_hook = co_step;
        const unsigned bias = 1 + rnd(9);  // how often it is core 1's turn
        while (!core_over[0]) {
            core_now = !core_over[1] && rnd(10) < bias;
            swapcontext(&main_ctx, &core_ctx[core_now]);
            switches++;
        }
        step_hook = NULL;
        for (unsigned i = 0; i < D64_MAX_SECTORS; i++) {
            CHECK(q_card[i] == q_begun[i], "sector %u: write %u is on the card, not %u", i, q_card[i], q_begun[i]);
        }
        CHECK(!disk_queue_count(&q), "sectors left over");
        again += q_again;
        idle += q_idle;
        writes += q_writes;
        if (failures > 20) {
            return;
        }
    }
    printf("    4000 runs, %llu writes, %llu turns; %u copies dropped, %u times nothing ready\n", (unsigned long long)writes,
           (unsigned long long)switches, again, idle);
    CHECK(again > 1000 && idle > 100, "the two did not meet");
}

static bool th_over, th_stop;
static void *th_core1(void *arg) {
    (void)arg;
    uint32_t r = 12345;
    for (unsigned k = 0; k < 3000000u; k++) {
        r = r * 1664525u + 1013904223u;
        while (disk_queue_far(&q)) {  // the write protect sensor
            if (__atomic_load_n(&th_stop, __ATOMIC_RELAXED)) {
                return arg;
            }
        }
        if (!q_put(r >> 31 ? r >> 8 & 3 : (r >> 8) % D64_MAX_SECTORS)) {
            return arg;
        }
    }
    __atomic_store_n(&th_over, true, __ATOMIC_RELEASE);
    return NULL;
}

static void t_threads(void) {
    pthread_t t;
    q_start();
    th_over = false;
    static int refused;
    pthread_create(&t, NULL, th_core1, &refused);
    unsigned saved = 0;
    while (!__atomic_load_n(&th_over, __ATOMIC_ACQUIRE) || disk_queue_any(&q)) {
        saved += q_save(false);
        if (failures > 20) {
            __atomic_store_n(&th_stop, true, __ATOMIC_RELAXED);
            break;
        }
    }
    void *r;
    pthread_join(t, &r);
    CHECK(!r, "a write was refused");
    for (unsigned i = 0; i < D64_MAX_SECTORS && !failures; i++) {
        CHECK(q_card[i] == q_begun[i], "sector %u: write %u is on the card, not %u", i, q_card[i], q_begun[i]);
    }
    printf("    two threads: %u writes, %u saved, %u copies dropped\n", q_writes, saved, q_again);
}

// A card that is away for very long.
static void t_limit(void) {
    q_start();
    unsigned n = 0, far = 0;
    while (q_put(n % 700)) {
        n++;
        far += !disk_queue_far(&q);
        if (n > 100000) {
            break;
        }
    }
    q_writes--;
    q_begun[n % 700] = n - 700 + 1;
    CHECK(n == DISK_QUEUE_MAX && far == DISK_QUEUE_FAR - 1, "%u writes, protected after %u", n, far);
    CHECK(disk_queue_count(&q) == 700, "%u sectors", disk_queue_count(&q));
    while (q_save(true)) {
    }
    for (unsigned i = 0; i < 700; i++) {
        CHECK(q_card[i] == q_begun[i], "sector %u: write %u, not %u", i, q_card[i], q_begun[i]);
    }
    // Long after a sector was saved, its stamp must not look new again.
    for (unsigned k = 0; k < 200000; k++) {
        CHECK(q_put(k % 3) && disk_queue_count(&q) == 1, "after %u writes: %u sectors", k, disk_queue_count(&q));
        q_save(false);
        if (failures > 20) {
            return;
        }
    }
}

// ---- With the card in memory ----

#define R_LOG (1u << 20)
static uint16_t *r_log;          // the sector of each write
static uint32_t r_first, r_last; // the writes since power-on
static uint32_t r_latest[D64_MAX_SECTORS];
static uint8_t r_base[D64_SIZE + 683];  // the image at power-on
static bool r_busy_card;         // core 1 writes while core 0 uses the card
static bool r_tear;              // a write that fails leaves rubbish in its block
static unsigned r_inside, r_torn, r_no_read;
static uint32_t r_rubbish;      // the block that has it, it is written again before any other
static uint32_t r_unreadable;   // a block that gives an error until it is written again
static bool r_early[684];       // sectors that were in such a block: they may be newer than their turn
static char r_line[200];
static unsigned r_lines;

static void r_contents(uint32_t n, unsigned index, uint8_t *b) {
    uint32_t x = n * 2654435769u + index;
    if (index == 357) {  // 18/0: stays a BAM
        memcpy(b, &r_base[256u * index], 256);
        memcpy(b + 0x94, &x, 4);
    } else {
        for (unsigned i = 0; i < 256; i += 4) {
            x ^= x << 13;
            x ^= x >> 17;
            x ^= x << 5;
            memcpy(b + i, &x, 4);
        }
    }
    memcpy(b + 0x90, &n, 4);
}

static bool r_inside_now;       // core 1 is at work: it does not interrupt itself
static void r_put(unsigned index) {
    r_inside_now = true;
    uint8_t b[256];
    const uint32_t n = ++r_last;
    unsigned t = 1, s = index;
    while (s >= d64_sectors(t)) {
        s -= d64_sectors(t++);
    }
    r_contents(n, index, b);
    r_log[n] = (uint16_t)index;
    r_latest[index] = n;
    drive_card_write_sector(&dc, t, s, b);
    const uint8_t *in = drive_card_sector(&dc, t, s);
    CHECK(in && !memcmp(in, b, 256), "%u/%u in RAM", t, s);
    r_inside_now = false;
}

static unsigned r_sector(void) {
    static const unsigned hot[] = {357, 358, 356, 360, 0, 1, 682, 681};  // BAM, directory, blocks that share
    return rnd(2) ? hot[rnd(8)] : rnd(3) ? 340 + rnd(40) : rnd(683);
}

static void r_core1(void) {  // core 1, while core 0 is in the middle of something
    if (r_busy_card && !r_inside_now && !rnd(40)) {
        r_put(r_sector());
        r_inside++;
    }
}

static bool raw_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    r_core1();
    const bool ok = !(r_unreadable && r_unreadable - lba < count) && mini_read(ctx, lba, buf, count);
    r_core1();
    return ok;
}
static bool raw_dev_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    r_core1();
    const bool was_dead = mini_dead;
    const bool ok = mini_write(ctx, lba, buf, count);
    if (!ok && !was_dead && r_tear && mine[lba]) {
        const unsigned end = lba == mini_lba[image_len / 512] && image_len % 512 ? image_len % 512 : 512;  // the file's
        for (unsigned i = rnd(end), k = i + 1 + rnd(512); i < k && i < end; i++) {
            mini[512u * lba + i] ^= (uint8_t)(1 + rnd(255));
        }
        r_torn++;
        CHECK(!r_rubbish || r_rubbish == lba, "a write before the torn block was repaired");
        r_rubbish = lba;
        r_unreadable = rnd(2) ? lba : 0;
        r_no_read += r_unreadable != 0;
        for (unsigned i = 0; i < 342; i++) {
            if (mini_lba[i] == lba) {
                r_early[2 * i] = r_early[2 * i + 1] = true;
            }
        }
    } else if (ok && r_rubbish) {
        CHECK(lba == r_rubbish, "a write before the torn block was repaired");
        r_rubbish = r_unreadable = 0;
    }
    r_core1();
    return ok;
}
static const c64sd_blockdev_t raw_dev = {NULL, NULL, raw_read, raw_dev_write, mini_blocks, false};
static FRESULT raw_mount(void *ctx) {
    (void)ctx;
    if (mini_mounted) {
        return FR_OK;
    }
    if (mini_dead) {
        return FR_NOT_READY;
    }
    c64sd_disk_attach(&raw_dev);
    const FRESULT r = f_mount(&mini_fs, "", 1);
    mini_mounted = r == FR_OK;
    mini_generation++;
    return r;
}
static void raw_logged(void *ctx, const char *line) {
    (void)ctx;
    snprintf(r_line, sizeof(r_line), "%s", line);
    r_lines++;
}

static int r_request(dos_req_op_t op, const char *name) {
    dos_request_t r = {.op = op};
    dos_answer_t a = {0};
    snprintf(r.name, sizeof(r.name), "%s", name);
    int s = drive_card_mount(&dc, &r, true, &a);
    for (unsigned n = 0; s == DRIVE_CARD_BUSY && n < 5000; n++) {
        now += 1000;
        s = drive_card_mount(&dc, &r, false, &a);
    }
    CHECK(s != DRIVE_CARD_BUSY, "a request does not end");
    return s;
}

static void r_new_epoch(void) {
    memcpy(r_base, mini_disk(), image_len);
    r_first = r_last;
    memset(r_latest, 0, sizeof(r_latest));
    memset(r_early, 0, sizeof(r_early));
}

static void r_power_on(void) {
    writes_left = -1;
    mini_dead = mini_mounted = false;
    mini_generation = 1;
    f_unmount("");
    const bool busy = r_busy_card;
    r_busy_card = false;
    const drive_card_hooks_t hooks = {NULL, raw_mount, mini_failed, mini_gen, mini_in, h_now, raw_logged, mini_may_write};
    drive_card_init(&dc, &hooks, NULL);
    drive_card_raw(&dc, true);
    CHECK(drive_card_protected(&dc) && !drive_card_sector(&dc, 1, 0), "no disk");
    const int s = r_request(DOS_REQ_CD, "GAMES/RANDOM.D64");
    CHECK(s == DOS_OK && dc.raw.on, "CD: %d", s);
    r_new_epoch();
    CHECK(!memcmp(dc.data, r_base, image_len), "the image in RAM");
    r_busy_card = busy;
}

// Saves until it ends or cannot go on. Returns the status.
static int r_save(unsigned steps) {
    int s = DRIVE_CARD_BUSY;
    while (steps-- && s == DRIVE_CARD_BUSY) {
        now += 1000;
        s = drive_card_save(&dc);
    }
    return s;
}

// The card: whole sectors, and if write K is there, all before it are, but for
// those of sectors that were written once more after K. `doubt`: a block that may
// have anything, or -1.
static void r_order(const char *what, int doubt) {
    static uint32_t there[683], due[683];
    const uint8_t *img = mini_disk();
    uint32_t top = 0;
    for (unsigned i = 0; i < 683; i++) {
        uint8_t b[256];
        uint32_t n;
        const uint8_t *s = &img[256 * i];
        there[i] = due[i] = 0;
        if (!memcmp(s, &r_base[256 * i], 256)) {
            continue;
        }
        memcpy(&n, s + 0x90, 4);
        const bool known = n > r_first && n <= r_last && r_log[n] == i;
        if (known) {
            r_contents(n, i, b);
        }
        if ((int)(i / 2) == doubt) {
            continue;
        }
        CHECK(known && !memcmp(b, s, 256), "%s: sector %u is none that was written", what, i);
        there[i] = known ? n : 0;
        top = there[i] > top && !r_early[i] ? there[i] : top;
    }
    for (uint32_t n = r_first + 1; n <= top; n++) {
        due[r_log[n]] = n;
    }
    for (unsigned i = 0; i < 683; i++) {
        CHECK(there[i] >= due[i] || r_latest[i] > top || (int)(i / 2) == doubt,
              "%s: write %u is there, but sector %u is from %u, not %u", what, top, i, there[i], due[i]);
    }
}

static void r_all_there(const char *what) {
    r_busy_card = false;
    int s = r_save(20000);
    for (unsigned n = 0; n < 40 && s != DOS_OK; n++) {  // until it tries again
        now += 1000000;
        s = r_save(20000);
    }
    CHECK(s == DOS_OK && !drive_card_unsaved(&dc) && !drive_card_busy(&dc) && !drive_card_protected(&dc), "%s: status %d, %u left",
          what, s, drive_card_unsaved(&dc));
    CHECK(!memcmp(mini_disk(), dc.data, image_len), "%s: the card and the RAM differ", what);
    CHECK(!r_rubbish, "%s: a torn block", what);
    memset(r_early, 0, sizeof(r_early));
    for (unsigned i = 0; i < 683; i++) {
        uint32_t n;
        memcpy(&n, &dc.data[256 * i + 0x90], 4);
        CHECK(!r_latest[i] || n == r_latest[i], "%s: sector %u is not from its last write", what, i);
    }
}

static void raw_random(void) {
    enum { NONE, CUT, STOP, TORN, CHANGED, AGAIN, RELOAD, FAULTS };
    unsigned count[FAULTS] = {0}, writes = 0, most = 0, halted = 0;
    r_log = malloc(R_LOG * sizeof(*r_log));
    r_inside = r_torn = r_no_read = r_last = 0;
    step_hook = r_core1;  // also in the middle of a copy
    for (unsigned seed = 1; seed <= 150; seed++) {
        rnd_state = seed * 104729;
        format("RANDOM", "R1");
        add_file("GAME", 0x82, game, sizeof(game));
        memcpy(big, disk, D64_SIZE);
        memset(big + D64_SIZE, 1, 683);
        r_busy_card = false;
        mini_cluster = 512u << rnd(3);
        mini_start(big, seed % 3 ? D64_SIZE : D64_SIZE + 683);
        r_power_on();
        for (unsigned k = 0; k < 40 && failures < 20; k++) {
            char what[60];
            unsigned fault = rnd(2) ? NONE : rnd(FAULTS);
            if (fault == CUT && r_rubbish) {
                fault = STOP;  // nothing could help then
            }
            snprintf(what, sizeof(what), "seed %u, %u, fault %u", seed, k, fault);
            count[fault]++;
            r_busy_card = rnd(2);
            r_tear = fault == TORN;
            if (fault == CUT || fault == STOP || fault == TORN || (fault == CHANGED && rnd(2))) {
                writes_left = (int)rnd(12);
            }
            for (unsigned n = rnd(25); n; n--) {
                r_put(r_sector());
                if (rnd(2)) {
                    (void)r_save(1 + rnd(3));
                }
            }
            if (fault == TORN && rnd(2)) {  // back at once, and core 1 goes on meanwhile
                (void)r_save(3000);
                writes_left = -1;
                mini_dead = false;
                now += 1000000;
                (void)r_save(rnd(60));
            }
            const unsigned left = drive_card_unsaved(&dc);
            most = left > most ? left : most;
            if (rnd(2)) {
                (void)r_save(rnd(40));
            }
            int doubt = -1;
            for (unsigned i = 0; i < 342 && r_rubbish; i++) {
                doubt = mini_lba[i] == r_rubbish ? (int)i : doubt;
            }
            r_order(what, doubt);
            const bool stopped = mini_dead;
            if (fault == CUT) {
                r_power_on();
                continue;
            }
            if (stopped && drive_card_unsaved(&dc)) {  // still out: nothing is forgotten, and writes are refused
                r_busy_card = false;
                const int s = r_save(200);
                CHECK(s >= DOS_READ_ERROR && drive_card_protected(&dc) && !drive_card_busy(&dc), "%s: status %d", what, s);
                halted++;
            }
            writes_left = -1;
            if (fault == CHANGED) {  // a PC writes into the image, anywhere
                r_busy_card = false;
                unsigned at;
                do {
                    at = 256 * r_sector() + rnd(256);
                } while (at / 512 == dc.raw.doubt);
                uint8_t *p = &mini[512u * mini_lba[at / 512] + at % 512];
                const uint8_t bit = (uint8_t)(1u << rnd(8));
                *p ^= bit;
                mini_dead = mini_mounted = false;
                mini_generation++;
                if (!drive_card_unsaved(&dc)) {
                    r_put(r_sector());
                }
                const unsigned before = mini_writes;
                int s = 0;
                for (unsigned n = 0; n < 1000; n++) {  // also over the wait after the card was put in
                    s = r_save(1);
                }
                CHECK(s == DOS_ID_MISMATCH && mini_writes == before && drive_card_protected(&dc), "%s: changed at %u: status %d, %u writes",
                      what, at, s, mini_writes - before);
                // Not another disk either, the first time.
                CHECK(r_request(DOS_REQ_RELOAD, "") == DOS_ID_MISMATCH && drive_card_unsaved(&dc), "%s: the first request", what);
                if (rnd(3)) {
                    *p ^= bit;  // the right card is back
                } else if (at / 256 != 357 && !r_rubbish) {
                    const unsigned n = drive_card_unsaved(&dc), lost = dc.raw.lost;
                    CHECK(r_request(DOS_REQ_RELOAD, "") == DOS_OK && dc.raw.lost == lost + n && !drive_card_unsaved(&dc),
                          "%s: the second request", what);
                    r_new_epoch();
                    CHECK(!memcmp(dc.data, r_base, image_len), "%s: loaded again", what);
                } else {
                    *p ^= bit;
                }
                mini_mounted = false;
                mini_generation++;
                r_all_there(what);
            } else if (fault == AGAIN) {  // somebody else had an error and started the card again
                mini_failed(NULL);
            } else if (fault == RELOAD && !stopped) {
                r_busy_card = false;
                CHECK(r_request(DOS_REQ_RELOAD, "") == DOS_OK, "%s", what);
                CHECK(!memcmp(mini_disk(), dc.data, image_len), "%s: saved before it was loaded", what);
                r_all_there(what);
                r_new_epoch();
            }
            mini_dead = false;
            now += 300000;
            if (!rnd(4)) {
                r_all_there(what);
            }
        }
        writes_left = -1;
        mini_dead = false;
        r_all_there("the end");
        only_the_image("random");
        writes += dc.raw.saved;
        if (failures >= 20) {
            break;
        }
    }
    step_hook = NULL;
    mini_cluster = 512;
    r_busy_card = r_tear = false;
    printf("    %u sectors written, %u of them while core 0 was busy; at most %u waiting\n", r_last, r_inside, most);
    printf("    %u supply cuts, %u cards stopped, %u with torn blocks (%u, %u not readable), %u changed by a PC, %u started again, %u reloads; %u protected\n",
           count[CUT], count[STOP], count[TORN], r_torn, r_no_read, count[CHANGED], count[AGAIN], count[RELOAD], halted);
    CHECK(r_torn > 50 && r_no_read > 20 && halted > 100 && r_inside > 500, "the mix");
    CHECK(writes > 0, "nothing saved");
}

// A SAVE's sectors in the 1541's order (data, directory, data again, BAM), stopped
// after each single block.
static void raw_every_block(void) {
    static const unsigned order[] = {340, 341, 358, 350, 351, 352, 353, 358, 357, 700, 30, 31, 358, 357};
    unsigned cuts = 0;
    for (unsigned n = 0;; n++) {
        format("EVERY", "E1");
        add_file("GAME", 0x82, game, sizeof(game));
        mini_start(disk, D64_SIZE);
        r_power_on();
        writes_left = (int)n;
        for (unsigned i = 0; i < sizeof(order) / sizeof(order[0]); i++) {
            if (order[i] == 700) {
                (void)r_save(3);  // in between, some of it
            } else {
                r_put(order[i]);
            }
        }
        (void)r_save(100);
        r_order("every block", -1);
        only_the_image("every block");
        cuts++;
        if (!mini_dead) {
            r_all_there("every block");
            break;
        }
    }
    printf("    stopped after each of %u blocks\n", cuts - 1);
    CHECK(cuts > 10, "%u blocks", cuts);
}

// A card that is pulled out around a write, from a review.
static void r_out(void) {
    mini_dead = true;
    mini_mounted = false;
    mini_generation++;
}
static void r_back(void) {
    writes_left = -1;
    mini_dead = mini_mounted = false;
    mini_generation++;
    now += 1000000;
}
static void r_tear_next(unsigned index, bool unreadable) {
    r_tear = true;
    r_put(index);
    writes_left = 0;
    const int s = r_save(100);
    CHECK(s >= DOS_READ_ERROR && r_rubbish == mini_lba[index / 2], "sector %u: no torn block, status %d", index, s);
    r_tear = false;
    r_unreadable = unreadable ? r_rubbish : 0;
}
static void raw_pulled(void) {
    static const unsigned at[] = {0, 1, 7, 8, 356, 357, 681, 682};
    unsigned runs = 0;
    for (unsigned k = 0; k < 8 * 2 * 2 * 4; k++) {  // the block that was torn can, or cannot, be read
        const bool unreadable = k & 1, table = k & 2;
        const unsigned index = at[k / 4 % 8];
        char what[80];
        mini_cluster = 512u << k / 32;
        snprintf(what, sizeof(what), "sector %u torn, %s, clusters of %u%s", index, unreadable ? "unreadable" : "readable",
                 mini_cluster, table ? ", error table" : "");
        format("PULLED", "PU");
        memcpy(big, disk, D64_SIZE);
        memset(big + D64_SIZE, 1, 683);
        mini_start(big, table ? D64_SIZE + 683 : D64_SIZE);
        r_power_on();
        r_put(index);
        r_put(340);
        CHECK(r_save(100) == DOS_OK, "%s: before", what);
        r_tear_next(index, unreadable);
        r_put(200);
        r_out();
        (void)r_save(3);
        r_back();
        r_all_there(what);
        only_the_image(what);
        runs++;
    }
    mini_cluster = 512;
    printf("    %u torn blocks repaired\n", runs);

    // Written again, but pulled out before core 0 comes to it. Nothing is torn, so a
    // PC's change to that block has to be found. With large clusters FatFs has the
    // file's part of the FAT in RAM and asks the card for nothing but the block.
    for (unsigned k = 0; k < 8; k++) {
        mini_cluster = 512u << k / 2;
        format("PULLED", "PU");
        mini_start(disk, D64_SIZE);
        r_power_on();
        r_put(357);
        CHECK(r_save(100) == DOS_OK, "saved");
        r_put(357);
        mini_dead = true;  // and the card detect has not noticed yet
        const int out = r_save(10);  // some steps do nothing, as a rail is low
        CHECK(out >= DOS_READ_ERROR, "the card is out: status %d, state %d, doubt %u", out, dc.raw.state, dc.raw.doubt);
        uint8_t *pc = &mini[512u * mini_lba[178] + (k % 2 ? 5 : 256 + 0x98)];
        *pc ^= 1;
        r_back();
        const unsigned writes = mini_writes;
        for (unsigned n = 0; n < 1000; n++) {
            (void)r_save(1);
        }
        CHECK(dc.raw.status == DOS_ID_MISMATCH && mini_writes == writes, "a PC's change to the block: status %u, %u writes",
              dc.raw.status, mini_writes - writes);
        *pc ^= 1;
        r_back();
        r_all_there("the right card");
    }
    mini_cluster = 512;

    // The one exception to the order, as documented: the repair brings what is in
    // RAM, and here that is a BAM that is newer than data that still waits.
    format("PULLED", "PU");
    mini_start(disk, D64_SIZE);
    r_power_on();
    r_tear_next(357, false);
    r_put(340);
    r_put(341);
    r_put(357);
    r_out();
    (void)r_save(3);
    r_back();
    writes_left = 1;
    for (unsigned n = 0; n < 3000 && !mini_dead; n++) {
        (void)r_save(1);
    }
    uint8_t want[256];
    r_contents(r_latest[357], 357, want);
    CHECK(!memcmp(mini_disk() + 256 * 357, want, 256) && !memcmp(from_card + 256 * 340, r_base + 256 * 340, 512),
          "the repair comes first");
    r_back();
    r_all_there("the card is back for good");

    // Given up with a torn block: the log names it.
    r_tear_next(357, false);
    r_out();
    CHECK(r_request(DOS_REQ_RELOAD, "") == DOS_NOT_READY && strstr(r_line, "the next request drops them") &&
              strstr(r_line, "17/20 and the next may be damaged"), "refused: %s", r_line);
    (void)r_request(DOS_REQ_RELOAD, "");
    CHECK(strstr(r_line, "given up") && strstr(r_line, "1 sectors") && strstr(r_line, "17/20 and the next may be damaged"),
          "given up: %s", r_line);
    r_back();
    r_all_there("not given up, as there was no new disk");

    // A block of zeros that cannot be read has to be written too.
    static const uint8_t zeros[512];
    r_power_on();
    r_put(1);
    drive_card_write_sector(&dc, 1, 0, zeros);
    CHECK(r_save(100) == DOS_OK, "1/0");
    drive_card_write_sector(&dc, 1, 1, zeros);
    r_tear = true;
    writes_left = 0;
    CHECK(r_save(100) >= DOS_READ_ERROR && r_rubbish == mini_lba[0], "1/0 and 1/1 torn");
    r_tear = false;
    r_unreadable = r_rubbish;
    r_back();
    CHECK(r_save(3000) == DOS_OK && !r_unreadable && !memcmp(mini_disk(), zeros, 512), "a block of zeros: %u left",
          drive_card_unsaved(&dc));
}

static void raw_rules(void) {
    // Every sector of the three sizes, and the numbers of sectors.
    for (unsigned t = 0; t <= 44; t++) {
        for (unsigned s = 0; s < 24; s++) {
            static const unsigned sizes[] = {683, 768, 802};
            for (unsigned k = 0; k < 3; k++) {
                dc.raw.on = true;
                dc.size = sizes[k] * 256u;
                const int i = d64_index(t, s);
                CHECK(drive_card_sector(&dc, t, s) == (i < 0 || (unsigned)i >= sizes[k] ? NULL : &dc.data[256 * i]), "%u/%u", t, s);
            }
        }
    }
    // An error table: shown to the head; with a bad sector in it, write protected.
    for (unsigned k = 0; k < 2; k++) {
        format("ERRORS", "E1");
        memcpy(big, disk, D64_SIZE);
        memset(big + D64_SIZE, 1, 683);
        big[D64_SIZE + 5] = 0;
        big[D64_SIZE + 21] = k ? 5 : 1;  // 2/0
        mini_start(big, D64_SIZE + 683);
        r_power_on();
        CHECK(drive_card_sector_error(&dc, 2, 0) == (k ? 5 : 1) && drive_card_sector_error(&dc, 1, 5) == 1, "the error table");
        CHECK(drive_card_protected(&dc) == (k == 1), "an image with errors");
        uint8_t b[256] = {1};
        drive_card_write_sector(&dc, 3, 3, b);
        CHECK(drive_card_unsaved(&dc) == 1 - k, "%u sectors", drive_card_unsaved(&dc));
        CHECK(r_save(1000) == DOS_OK, "saved");
        only_the_image("errors");
        CHECK(!memcmp(mini_disk() + D64_SIZE, big + D64_SIZE, 683), "the error table on the card");
    }
    // The DOS of dos.c does not write into the emulation's disk, and the other way round.
    r_power_on();
    uint8_t b[256] = {1};
    CHECK(dc.loaded.write_sector(&dc, 1, 0, b) < 0, "write_sector()");
    disk_job_t job = {.op = DISK_VALIDATE};
    dos_request_t r = {.op = DOS_REQ_WRITE, .job = &job};
    dos_answer_t a;
    int s = drive_card_mount(&dc, &r, true, &a);
    while (s == DRIVE_CARD_BUSY) {
        s = drive_card_mount(&dc, &r, false, &a);
    }
    CHECK(s == DOS_WRITE_PROTECT, "a job: %d", s);
    drive_card_raw(&dc, false);
    CHECK(dc.raw.on && r_request(DOS_REQ_RELOAD, "") == DOS_OK && !dc.raw.on, "back to the DOS");
    drive_card_write_sector(&dc, 1, 0, b);
    CHECK(!drive_card_unsaved(&dc) && drive_card_protected(&dc) && drive_card_save(&dc) == DOS_OK, "not the emulation's");
    // A request for a disk that is not there keeps the old one and its sectors.
    format("KEEP", "K1");
    mini_start(disk, D64_SIZE);
    r_power_on();
    r_put(10);
    mini_dead = true;
    CHECK(r_request(DOS_REQ_CD, "NONE.D64") == DOS_NOT_READY && r_request(DOS_REQ_CD, "NONE.D64") == DOS_NOT_READY &&
              drive_card_unsaved(&dc) == 1 && dc.current == &dc.loaded, "no card, no disk");
    mini_dead = false;
    now += 1000000;
    r_all_there("the card is back");
}

// ---- With the driver and the model of a card ----

static bool spi_may;
static bool spi_may_write(void *ctx) { return !ctx && spi_may; }
static uint32_t spi_max_us;
static int spi_steps(unsigned n) {
    int s = DRIVE_CARD_BUSY;
    while (n-- && s == DRIVE_CARD_BUSY) {
        const uint64_t ns = slot.ns;
        launch_card_poll(&lcard, now / 1000u);
        s = drive_card_save(&dc);
        const uint32_t us = (uint32_t)((slot.ns - ns) / 1000u);
        spi_max_us = us > spi_max_us ? us : spi_max_us;
        now += 1000 + us;
    }
    return s;
}
static void spi_wait(unsigned ms) {
    while (ms--) {
        (void)spi_steps(1);
    }
}
static void spi_begin(const char *name) {
    for (unsigned i = 0; i < 2; i++) {
        memcpy(cards[i].mem, clean_card[i], 512u * cards[i].blocks);
        cards[i].kind = MODEL_SDHC;
    }
    start(0);
    tick_hook = NULL;
    const drive_card_hooks_t hooks = {NULL, h_mount, h_failed, h_generation, h_in, h_now, raw_logged, spi_may_write};
    drive_card_init(&dc, &hooks, NULL);
    drive_card_raw(&dc, true);
    spi_may = true;
    spi_max_us = 0;
    const int s = r_request(DOS_REQ_CD, name);
    CHECK(s == DOS_OK, "CD:%s: %d", name, s);
    memcpy(r_base, dc.data, D64_SIZE);
    r_first = r_last;
    memset(r_latest, 0, sizeof(r_latest));
}
static void spi_same(const char *what) {
    card_file("/Work.d64");
    CHECK(!memcmp(from_card, dc.data, D64_SIZE), "%s: the card and the RAM differ", what);
}

static void raw_spi(void) {
    spi_begin("WORK.D64");
    for (unsigned i = 0; i < 200; i++) {
        r_put(rnd(683));
    }
    const uint32_t t0 = now;
    const unsigned n = drive_card_unsaved(&dc);
    CHECK(drive_card_busy(&dc) && spi_steps(2000) == DOS_OK, "200 sectors");
    printf("    %u sectors in %u ms of core 0's loop; the longest step has %u us of card time\n", n, (now - t0) / 1000u, spi_max_us);
    CHECK(spi_max_us < 4000, "a step of %u us", spi_max_us);
    const uint64_t ns = slot.ns;
    r_put(357);
    CHECK(spi_steps(1) == DOS_OK, "one sector");
    printf("    one sector takes %u us\n", (unsigned)((slot.ns - ns) / 1000u));
    spi_same("200 sectors");

    // The supply drops: nothing is written, nothing is an error.
    spi_begin("WORK.D64");
    spi_may = false;
    r_put(5);
    unsigned written = slot.blocks_written;
    spi_wait(3000);
    CHECK(slot.blocks_written == written && drive_card_busy(&dc), "a write while the supply drops");
    spi_may = true;
    CHECK(spi_steps(10) == DOS_OK, "after it");

    // Errors of the card.
    for (unsigned k = 0; k < 4; k++) {
        static const char *const names[] = {"write error", "forgets", "read error", "stuck"};
        static const int want[] = {DOS_WRITE_ERROR, DOS_WRITE_ERROR, DOS_READ_ERROR, DOS_WRITE_ERROR};
        spi_begin("WORK.D64");
        *(k == 0 ? &slot.write_error : k == 1 ? &slot.forgets : k == 2 ? &slot.error_token : &slot.stuck_busy) = true;
        r_put(100);
        r_put(357);
        r_lines = 0;
        const int s = spi_steps(200);
        CHECK(s == want[k] || (k == 3 && s >= DOS_READ_ERROR), "%s: status %d", names[k], s);
        CHECK(drive_card_protected(&dc) && drive_card_unsaved(&dc) == 2 && r_lines == 1, "%s: %u sectors, %u lines", names[k],
              drive_card_unsaved(&dc), r_lines);
        const unsigned commands = slot.commands;
        spi_wait(20000);
        CHECK(slot.commands - commands < 40000, "%s: %u commands in 20 s", names[k], slot.commands - commands);
        slot.write_error = slot.forgets = slot.error_token = slot.stuck_busy = false;
        spi_wait(40000);
        CHECK(!drive_card_unsaved(&dc) && !drive_card_protected(&dc), "%s: saved later", names[k]);
        spi_same(names[k]);
    }

    // Pulled out with sectors waiting, another card, and the first one again.
    spi_begin("WORK.D64");
    for (unsigned i = 0; i < 30; i++) {
        r_put(rnd(683));
    }
    (void)spi_steps(3);
    take_out();
    spi_wait(200);
    CHECK(dc.raw.status == DOS_NOT_READY && drive_card_unsaved(&dc) > 10 && drive_card_protected(&dc), "the card is out: %u, %u left",
          dc.raw.status, drive_card_unsaved(&dc));
    insert(1);
    written = slot.blocks_written;
    spi_wait(3000);
    CHECK(dc.raw.status == DOS_ID_MISMATCH && slot.blocks_written == written, "another card: status %u", dc.raw.status);
    CHECK(!memcmp(cards[1].mem, clean_card[1], 512u * cards[1].blocks), "another card was changed");
    take_out();
    spi_wait(200);
    insert(0);
    spi_wait(3000);
    CHECK(!drive_card_unsaved(&dc), "the first card: status %u, %u left", dc.raw.status, drive_card_unsaved(&dc));
    spi_same("the first card");

    // Read-only: the file, and the card.
    change_card("/Work.d64", 0, 0, true);
    CHECK(r_request(DOS_REQ_CD, "WORK.D64") == DOS_OK && drive_card_protected(&dc), "a read-only file");
    drive_card_write_sector(&dc, 1, 0, r_base);
    CHECK(!drive_card_unsaved(&dc), "a write to a read-only file");
}

// ---- The ROM ----

static uint8_t rom[DRIVE_ROM_SIZE];
static const uint8_t *rom_there = rom;  // what is on the card

// Random bytes with the sums and a reset vector: nothing of a real ROM.
static void make_rom(void) {
    for (unsigned i = 0; i < DRIVE_ROM_SIZE; i++) {
        rom[i] = (uint8_t)rnd(256);
    }
    rom[0x3FFC] = 0x34;
    rom[0x3FFD] = 0xD2;
    for (unsigned h = 0; h < 2; h++) {
        unsigned sum = 0;
        rom[0x2000 * h + 77] = 0;
        for (unsigned i = 0; i < 0x2000; i++) {  // as the 6502 does it
            sum += rom[0x2000 * h + i];
            sum = (sum & 255) + (sum >> 8);
        }
        rom[0x2000 * h + 77] = (uint8_t)(((h ? 0xE0 : 0xC0) + 255 - sum % 255) % 255);
    }
}

static void rom_is(drive_rom_t want, const char *text) {
    static uint8_t to[DRIVE_ROM_SIZE + 1];
    for (unsigned k = 0; k < 2; k++) {
        char got[DRIVE_ROM_TEXT];
        memset(to, 0xAA, sizeof(to));
        const drive_rom_t r = drive_rom_load(&dc.hooks, k ? to : NULL, got, sizeof(got));
        CHECK(r == want && strstr(got, text), "%d \"%s\", expected %d \"%s\"", r, got, want, text);
        if (k) {
            CHECK(to[DRIVE_ROM_SIZE] == 0xAA, "behind the ROM");
            CHECK(r == DRIVE_ROM_OK ? !memcmp(to, rom_there, DRIVE_ROM_SIZE) : !to[0x3FFC] && !to[0x3FFD], "the buffer");
        }
    }
    CHECK(c64sd_lock_try(), "the lock");
    c64sd_unlock();
}

static void rom_file(const char *path, const void *data, unsigned len) {
    CHECK(raw_mount(NULL) == FR_OK, "mount");
    f_mkdir("/roms");
    if (data) {
        put(path, data, len);
    } else {
        f_unlink(path);
    }
}

static void t_rom(void) {
#define ONE "/roms/1541.bin"
#define LOW "/roms/1541-c000.bin"
#define HIGH "/roms/1541-e000.bin"
    format("ROM", "RO");
    mini_start(disk, D64_SIZE);
    memset(mine, 1, sizeof(mine));
    r_power_on();
    may = true;
    make_rom();
    rom_is(DRIVE_ROM_NONE, "no ROM on the SD card");
    rom_file(LOW, rom, 0x2000);
    rom_is(DRIVE_ROM_NONE, HIGH " is missing");
    rom_file(HIGH, rom + 0x2000, 0x2000);
    rom_is(DRIVE_ROM_OK, "1541-c000.bin and 1541-e000.bin");
    rom_file(LOW, NULL, 0);
    rom_is(DRIVE_ROM_NONE, LOW " is missing");
    rom_file(LOW, rom + 0x2000, 0x2000);
    rom_file(HIGH, rom, 0x2000);
    rom_is(DRIVE_ROM_WRONG, "swapped");
    rom_file(ONE, rom, 0x4000);  // it counts alone
    rom_is(DRIVE_ROM_OK, ONE);
    static uint8_t bad[0x8000];
    memcpy(bad, rom + 0x2000, 0x2000);
    memcpy(bad + 0x2000, rom, 0x2000);
    rom_file(ONE, bad, 0x4000);
    rom_is(DRIVE_ROM_WRONG, "swapped");
    rom_file(ONE, rom, 0x3FFF);
    rom_is(DRIVE_ROM_WRONG, "has 16383 bytes, not 16384");
    rom_file(ONE, bad, 0x8000);
    rom_is(DRIVE_ROM_WRONG, "has 32768 bytes, not 16384");
    rom_file(ONE, bad, 0);
    rom_is(DRIVE_ROM_WRONG, "has 0 bytes");
    for (unsigned k = 0; k < 40; k++) {  // one wrong bit anywhere
        const unsigned at = rnd(0x4000);
        memcpy(bad, rom, 0x4000);
        bad[at] ^= (uint8_t)(1u << rnd(8));
        rom_file(ONE, bad, 0x4000);
        rom_there = bad;  // taken, with a warning, unless it is the reset vector
        if (at == 0x3FFD && bad[at] < 0xC0) {
            rom_is(DRIVE_ROM_WRONG, "its reset vector");
        } else {
            rom_is(DRIVE_ROM_OK, at < 0x2000 ? ", not $C0; used anyway" : ", not $E0; used anyway");
            rom_is(DRIVE_ROM_OK, "WARNING: " ONE " is modified or damaged: checksum $");
        }
    }
    rom_file(ONE, NULL, 0);
    memcpy(bad, rom, 0x4000);
    bad[0x2100] ^= 0x10;
    rom_file(LOW, bad, 0x2000);
    rom_file(HIGH, bad + 0x2000, 0x2000);
    rom_is(DRIVE_ROM_OK, "WARNING: " HIGH " is modified");
    rom_there = rom;
    memcpy(bad, rom, 0x4000);
    memset(bad + 0x2000, 0xFF, 0x2000);
    rom_file(ONE, bad, 0x4000);
    rom_is(DRIVE_ROM_WRONG, "the same byte throughout");
    memcpy(bad, rom, 0x4000);
    bad[0x3FFD] = 0x12;
    bad[0x3FFB] = (uint8_t)((rom[0x3FFB] + 0xC0) % 255);
    rom_file(ONE, bad, 0x4000);
    rom_is(DRIVE_ROM_WRONG, "its reset vector is $1234");
    rom_file(ONE, rom, 0x4000);
    mini_dead = true;
    mini_mounted = true;
    rom_is(DRIVE_ROM_UNREADABLE, "");
    mini_mounted = false;
    rom_is(DRIVE_ROM_UNREADABLE, "no SD card");
    mini_dead = false;
    rom_is(DRIVE_ROM_OK, ONE);
    // Somebody else has the card: nothing that could run stays in the buffer.
    static uint8_t to[DRIVE_ROM_SIZE];
    char got[DRIVE_ROM_TEXT];
    memset(to, 0xAA, sizeof(to));
    pthread_t t;
    pthread_barrier_init(&held, NULL, 2);
    pthread_create(&t, NULL, hold_card, NULL);
    pthread_barrier_wait(&held);
    const drive_rom_t r = drive_rom_load(&dc.hooks, to, got, sizeof(got));
    pthread_barrier_wait(&held);
    pthread_join(t, NULL);
    pthread_barrier_destroy(&held);
    unsigned left = 0;
    for (unsigned i = 0; i < DRIVE_ROM_SIZE; i++) {
        left += to[i] != 0;
    }
    CHECK(r == DRIVE_ROM_UNREADABLE && !strcmp(got, "the SD card is busy") && !left, "locked: %d \"%s\", %u bytes left", r, got,
          left);
}

int main(void) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"the handover, in turns", t_turns},
        {"the handover, two threads", t_threads},
        {"a card that is away for long", t_limit},
        {"random sectors, stopped and changed at random", raw_random},
        {"stopped after every block", raw_every_block},
        {"pulled out around a write", raw_pulled},
        {"protected disks, the two drives", raw_rules},
        {"the card's times and errors", raw_spi},
        {"the drive's ROM", t_rom},
    };
    make_disk();
    make_cards();
    static FATFS fs;
    for (unsigned i = 0; i < 2; i++) {
        c64sd_blockdev_t d = {&cards[i], NULL, rd_read, rd_write, rd_blocks, false};
        c64sd_disk_attach(&d);
        CHECK(f_mount(&fs, "", 1) == FR_OK, "card %u", i);
        format(i ? "ANOTHER" : "WORK", i ? "AN" : "WO");
        add_file("GAME", 0x82, game, sizeof(game));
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
    printf("drive_1541_test: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
