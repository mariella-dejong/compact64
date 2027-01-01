// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the supervisor's settings store (firmware/supervisor/
// settings.c, #111) against a model of NOR flash: an erase sets a sector to
// 0xFF, programming can only clear bits. The power is cut at every point of
// a write, with the sector in the states an interrupted erase can leave
// (untouched, partly erased, random), and the next start must find the old
// or the new settings, never anything else.

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "settings.h"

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

// ---- Flash model ----

static uint8_t mem[SV_FLASH_SLOTS][SV_FLASH_SLOT_SIZE];
static long budget = -1;  // byte operations until the power goes; -1: never
enum { CUT_RANDOM, CUT_UNTOUCHED, CUT_PARTLY };
static int cut_mode;
static bool torn_page;     // a cut leaves the whole page half done, not the bytes up to it
static bool dead;          // the power went: every later call fails
static unsigned erases, programs;
static bool refuse_page;   // no program after the erase
static bool stuck_bit;     // programming leaves bit 0 of byte 13 (payload) set
static uint32_t rng = 1;

static uint8_t rnd(void) {
    rng = rng * 1664525u + 1013904223u;
    return (uint8_t)(rng >> 24);
}

static int f_read(void *ctx, unsigned slot, uint32_t off, void *buf, size_t len) {
    (void)ctx;
    if (slot >= SV_FLASH_SLOTS || off + len > SV_FLASH_SLOT_SIZE) {
        return -1;
    }
    memcpy(buf, &mem[slot][off], len);
    return 0;
}

static int f_erase(void *ctx, unsigned slot) {
    (void)ctx;
    if (dead || slot >= SV_FLASH_SLOTS) {
        return -1;
    }
    erases++;
    if (budget >= 0 && budget < (long)SV_FLASH_SLOT_SIZE) {
        // Cut during the erase: the sector is in an undefined state.
        for (unsigned i = 0; i < SV_FLASH_SLOT_SIZE; i++) {
            if (cut_mode == CUT_RANDOM) {
                mem[slot][i] = rnd();
            } else if (cut_mode == CUT_PARTLY && i < (unsigned)budget) {
                mem[slot][i] = 0xFF;
            } else if (cut_mode == CUT_PARTLY) {
                mem[slot][i] |= rnd();  // bits on their way to 1
            }
        }
        dead = true;
        return -1;
    }
    if (budget >= 0) {
        budget -= SV_FLASH_SLOT_SIZE;
    }
    memset(mem[slot], 0xFF, SV_FLASH_SLOT_SIZE);
    return 0;
}

static int f_program(void *ctx, unsigned slot, uint32_t off, const void *data, size_t len) {
    (void)ctx;
    if (dead || refuse_page || slot >= SV_FLASH_SLOTS || off % SV_FLASH_PAGE + len > SV_FLASH_PAGE) {
        return -1;
    }
    programs++;
    const uint8_t *d = data;
    if (torn_page && budget >= 0 && budget < (long)len) {
        // The chip programs all bytes of a page at the same time.
        for (size_t i = 0; i < len; i++) {
            const uint8_t keep = budget % 3 == 0 ? rnd() : budget % 3 == 1 ? rnd() & rnd() & rnd() : rnd() | rnd() | rnd();
            mem[slot][off + i] &= (uint8_t)(d[i] | keep);
        }
        dead = true;
        return -1;
    }
    for (size_t i = 0; i < len; i++) {
        if (budget == 0) {
            mem[slot][off + i] &= (uint8_t)(d[i] | rnd());  // this byte half done
            dead = true;
            return -1;
        }
        if (budget > 0) {
            budget--;
        }
        mem[slot][off + i] &= d[i];
        if (stuck_bit && off + i == 13) {
            mem[slot][off + i] |= 1;
        }
    }
    return 0;
}

static const sv_flash_t flash = {NULL, f_read, f_erase, f_program};

static void blank(void) {
    memset(mem, 0xFF, sizeof(mem));
    budget = -1;
    dead = false;
    stuck_bit = torn_page = false;
    erases = programs = 0;
}

static sv_settings_t make(unsigned i) {
    sv_settings_t s;
    s.standard = (uint8_t)(i & 1);
    s.drive_device = (uint8_t)(4 + i % 27);
    s.bringup_skip = (uint8_t)(i % 4);
    s.bringup_run = (uint8_t)(7 - i % 8);
    s.bringup_hold = (uint8_t)(i / 2 % 2);
    s.bringup_stubs = (uint8_t)(i / 3 % 2);
    s.drive_mode = (uint8_t)(i / 4 % 2);
    return s;
}

static bool same(const sv_settings_t *a, const sv_settings_t *b) {
    return a->standard == b->standard && a->drive_device == b->drive_device && a->bringup_skip == b->bringup_skip &&
           a->bringup_run == b->bringup_run && a->bringup_hold == b->bringup_hold &&
           a->bringup_stubs == b->bringup_stubs && a->drive_mode == b->drive_mode;
}

// ---- Tests ----

static void t_blank_and_garbage(void) {
    sv_store_t st;
    blank();
    CHECK(sv_store_load(&st, &flash) == -1, "a blank flash has no copy");
    sv_settings_t d;
    sv_settings_default(&d);
    CHECK(same(&st.cur, &d) && d.standard == 0 && d.drive_device == 8, "defaults: PAL, device 8");
    for (unsigned i = 0; i < sizeof(mem); i++) {
        ((uint8_t *)mem)[i] = rnd();
    }
    CHECK(sv_store_load(&st, &flash) == -1 && same(&st.cur, &d), "random flash: defaults");
    // A save from there works.
    const sv_settings_t s = make(3);
    CHECK(sv_store_save(&st, &s) == 0, "save on garbage");
    CHECK(sv_store_load(&st, &flash) >= 0 && same(&st.cur, &s), "and loads");
}

static void t_alternating(void) {
    sv_store_t st;
    blank();
    sv_store_load(&st, &flash);
    int last_slot = -1;
    for (unsigned i = 1; i <= 10; i++) {
        const sv_settings_t s = make(i);
        CHECK(sv_store_save(&st, &s) == 0, "save %u", i);
        CHECK(st.slot != last_slot, "save %u went to the other slot", i);
        last_slot = st.slot;
        sv_store_t again;
        CHECK(sv_store_load(&again, &flash) == st.slot && same(&again.cur, &s) && again.seq == i,
              "load after save %u: slot %d seq %lu", i, again.slot, (unsigned long)again.seq);
    }
    // Unchanged: no write.
    const unsigned e = erases;
    const sv_settings_t s = st.cur;
    CHECK(sv_store_save(&st, &s) == 0 && erases == e, "the same settings again: no erase");
}

static void t_power_cut(void) {
    // For a few saves in a row, cut the power at every point of the next.
    unsigned cuts = 0, bad = 0, got_new = 0;
    const long erase_points[] = {0, 1, 7, 100, 2048, 4000, 4095};
    for (int mode = CUT_RANDOM; mode <= CUT_PARTLY; mode++) {
        for (unsigned before = 1; before <= 3; before++) {
            for (long k = 0; k < (long)(SV_FLASH_SLOT_SIZE + SV_FLASH_PAGE + 1); k++) {
                // Only a sample of the erase; every byte of the page.
                if (k < (long)SV_FLASH_SLOT_SIZE) {
                    bool sample = false;
                    for (size_t j = 0; j < sizeof(erase_points) / sizeof(erase_points[0]); j++) {
                        sample |= erase_points[j] == k;
                    }
                    if (!sample) {
                        continue;
                    }
                }
                blank();
                sv_store_t st;
                sv_store_load(&st, &flash);
                for (unsigned i = 1; i <= before; i++) {
                    const sv_settings_t s = make(i);
                    sv_store_save(&st, &s);
                }
                const sv_settings_t old = st.cur, neu = make(100 + before);
                cut_mode = mode;
                budget = k;
                (void)sv_store_save(&st, &neu);
                cuts++;
                // The next start.
                budget = -1;
                dead = false;
                sv_store_t next;
                sv_store_load(&next, &flash);
                const bool is_old = same(&next.cur, &old), is_new = same(&next.cur, &neu);
                if (!is_old && !is_new) {
                    bad++;
                    if (bad < 5) {
                        printf("    mode %d, %u saves before, cut at %ld: neither old nor new\n", mode, before, k);
                    }
                }
                got_new += is_new;
                // And the store works on from there.
                const sv_settings_t after = make(200);
                sv_store_save(&next, &after);
                sv_store_t last;
                sv_store_load(&last, &flash);
                if (!same(&last.cur, &after)) {
                    bad++;
                }
            }
        }
    }
    printf("    %u power cuts: %u gave the new settings, the rest the old\n", cuts, got_new);
    CHECK(bad == 0, "%u cuts lost both copies", bad);
    CHECK(got_new > 0 && got_new < cuts, "the cut points cover both outcomes");
}

// Many starts of the supervisor one after the other, each with a few saves, and
// the power goes in most of them: in an erase, in a page or between the two. Each
// start must find the last settings whose save was reported as good, or those
// of the save that was cut off.
static void t_cuts_in_a_row(void) {
    unsigned cuts = 0, in_a_row = 0, most = 0, bad = 0, got_new = 0, untouched = 0;
    sv_settings_t good, tried;
    blank();
    sv_settings_default(&good);
    tried = good;
    bool cut = false;
    for (unsigned start = 0; start < 20000; start++) {
        budget = -1;
        dead = false;
        sv_store_t st;
        sv_store_load(&st, &flash);
        const bool is_good = same(&st.cur, &good), is_tried = cut && same(&st.cur, &tried);
        bad += !is_good && !is_tried;
        got_new += is_tried && !is_good;
        good = st.cur;
        // A cut one after the other, without a whole save in between, as well.
        cut = false;
        const unsigned saves = rnd() % 3u;
        const unsigned cut_in = rnd() % 4u ? rnd() % 3u : 99u;
        for (unsigned i = 0; i <= saves && !cut; i++) {
            tried = make(((unsigned)rnd() << 8 | rnd()) % 9973u);
            const unsigned was = erases;
            if (i == cut_in) {
                const unsigned r = (unsigned)rnd() << 8 | rnd();
                torn_page = rnd() & 1;
                cut_mode = (int)(rnd() % 3u);
                budget = rnd() & 1 ? (long)(SV_FLASH_SLOT_SIZE + r % SV_FLASH_PAGE) : (long)(r % SV_FLASH_SLOT_SIZE);
            }
            const int r = sv_store_save(&st, &tried);
            budget = -1;
            if (dead) {
                cut = true;
                bad += r == 0;  // not reported as good
            } else if (r == 0) {
                good = tried;
                untouched += erases == was;
            } else {
                bad++;
            }
        }
        cuts += cut;
        in_a_row = cut ? in_a_row + 1 : 0;
        most = in_a_row > most ? in_a_row : most;
    }
    printf("    %u power cuts in 20000 starts, up to %u in a row: %u gave the new settings\n", cuts, most, got_new);
    CHECK(bad == 0, "%u starts found something else", bad);
    CHECK(cuts > 5000 && most >= 5 && got_new > 0, "enough cuts");
    CHECK(untouched > 0, "the same settings again: not written");
}

// The rails dropped during the erase: hw.cpp refuses the page after it.
static void t_refused_page(void) {
    sv_store_t st;
    blank();
    sv_store_load(&st, &flash);
    const sv_settings_t a = make(1), b = make(2);
    sv_store_save(&st, &a);
    refuse_page = true;
    CHECK(sv_store_save(&st, &b) == -1 && same(&st.cur, &a), "reported, and the old copy stays in use");
    refuse_page = false;
    sv_store_t next;
    sv_store_load(&next, &flash);
    CHECK(same(&next.cur, &a), "also at the next start");
    CHECK(sv_store_save(&st, &b) == 0, "and the next save works");
    sv_store_load(&next, &flash);
    CHECK(same(&next.cur, &b), "and is found");
}

static void t_corrupt_newest(void) {
    sv_store_t st;
    blank();
    sv_store_load(&st, &flash);
    const sv_settings_t a = make(1), b = make(2);
    sv_store_save(&st, &a);
    sv_store_save(&st, &b);
    mem[st.slot][13] ^= 0x10;  // a bit flips in the newest copy
    sv_store_t next;
    sv_store_load(&next, &flash);
    CHECK(same(&next.cur, &a), "a bad CRC falls back to the older copy");
}

// A record as settings.c writes it, with `len` bytes of payload.
static void put_record(unsigned slot, uint32_t seq, const uint8_t *payload, uint8_t len) {
    uint8_t rec[SV_FLASH_PAGE];
    const uint32_t magic = 0x53343643u;
    memset(rec, 0xFF, sizeof(rec));
    memcpy(rec, &magic, 4);  // the host is little-endian, as the RP2350
    memcpy(&rec[4], &seq, 4);
    rec[8] = len;
    rec[9] = 0;
    rec[10] = 1;
    rec[11] = 0;
    memcpy(&rec[12], payload, len);
    const uint32_t crc = sv_crc32(rec, 12u + len);
    memcpy(&rec[12 + len], &crc, 4);
    memset(mem[slot], 0xFF, SV_FLASH_SLOT_SIZE);
    memcpy(mem[slot], rec, sizeof(rec));
}

static void t_wrap(void) {
    // Two copies just before the sequence number wraps, as after about
    // 4 billion writes.
    blank();
    const uint8_t p0[2] = {0, 9}, p1[2] = {1, 10};
    put_record(0, 0xFFFFFFFCu, p0, 2);
    put_record(1, 0xFFFFFFFDu, p1, 2);
    sv_store_t st;
    CHECK(sv_store_load(&st, &flash) == 1 && st.cur.drive_device == 10, "the newer of the two");
    for (unsigned i = 2; i <= 6; i++) {
        const sv_settings_t s = make(i);
        CHECK(sv_store_save(&st, &s) == 0, "save %u", i);
        sv_store_t next;
        sv_store_load(&next, &flash);
        CHECK(same(&next.cur, &s), "the newest wins across the wrap: save %u, seq %lu", i,
              (unsigned long)next.seq);
        CHECK(next.seq != 0 && next.seq != 0xFFFFFFFFu, "never 0 or all ones: %lu", (unsigned long)next.seq);
    }
}

static void t_short_record(void) {
    // A record of an older firmware with only the standard: the rest from
    // the defaults.
    blank();
    const uint8_t ntsc = 1;
    put_record(1, 5, &ntsc, 1);
    sv_store_t st;
    CHECK(sv_store_load(&st, &flash) == 1, "the short record is found");
    CHECK(st.cur.standard == 1 && st.cur.drive_device == 8, "NTSC from it, device 8 by default: %u %u",
          st.cur.standard, st.cur.drive_device);
    CHECK(st.cur.bringup_skip == 0 && st.cur.bringup_run == 7 && st.cur.bringup_hold == 0 &&
              st.cur.bringup_stubs == 0,
          "no bring-up options from a record without them: %u %u %u", st.cur.bringup_skip, st.cur.bringup_run,
          st.cur.bringup_hold);
    CHECK(st.cur.drive_mode == 0, "the drive's own DOS from a record without the mode");
    // The record of #111's firmware: standard and device only.
    const uint8_t two[2] = {0, 9};
    put_record(0, 6, two, 2);
    CHECK(sv_store_load(&st, &flash) == 0 && st.cur.drive_device == 9 && st.cur.bringup_run == 7,
          "a two-byte record: device %u, RUN %u", st.cur.drive_device, st.cur.bringup_run);
    CHECK(sv_crc32("123456789", 9) == 0xCBF43926u, "CRC-32 check value");
}

static void t_read_back(void) {
    sv_store_t st;
    blank();
    sv_store_load(&st, &flash);
    const sv_settings_t a = make(1), b = make(2);
    sv_store_save(&st, &a);
    stuck_bit = true;
    CHECK(sv_store_save(&st, &b) == -2, "a copy that does not read back is an error");
    CHECK(same(&st.cur, &a), "and the old copy stays in use");
    sv_store_t next;
    sv_store_load(&next, &flash);
    CHECK(same(&next.cur, &a), "also at the next start");
    blank();
    sv_store_load(&st, &flash);
    dead = true;
    CHECK(sv_store_save(&st, &a) == -1, "a flash error is reported");
}

int main(void) {
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"blank and random flash", t_blank_and_garbage},
        {"two copies, alternating", t_alternating},
        {"power cut at every point of a write", t_power_cut},
        {"power cuts at random, one start after the other", t_cuts_in_a_row},
        {"a page refused after the erase", t_refused_page},
        {"a bad newest copy", t_corrupt_newest},
        {"sequence number wrap", t_wrap},
        {"a record of an older firmware", t_short_record},
        {"read-back check", t_read_back},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int f = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures == f) {
            printf("  ok\n");
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
