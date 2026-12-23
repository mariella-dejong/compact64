// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the virtual Datasette (#101): the deck (c64tape.c) feeds a
// model of the PIO state machine (pio_sim.h) that runs the real program
// (c64tape.pio.h), and the tests check the falling edges on CASS_RD against
// the .tap pulses, the motor pauses, the controls, and a model of the
// KERNAL's loader (kernal.h) that reads back a header block from the edges.
// Every .tap image is made here.

#define PICO_NO_HARDWARE 1

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64img.h"
#include "c64tape.h"
#include "c64tape.pio.h"
#include "check.h"
#include "kernal.h"
#include "pio_sim.h"

// ---- Images ---------------------------------------------------------------------------

typedef struct {
    uint8_t *file;
    uint32_t size;
    c64img_reader_t reader;
    c64img_tap_t tap;
} image_t;

static void image_make(image_t *im, uint8_t version, uint8_t platform, uint8_t video, const uint8_t *data,
                       uint32_t n) {
    im->file = calloc(1, 20 + n);
    memcpy(im->file, "C64-TAPE-RAW", 12);
    im->file[12] = version;
    im->file[13] = platform;
    im->file[14] = video;
    im->file[16] = (uint8_t)n;
    im->file[17] = (uint8_t)(n >> 8);
    im->file[18] = (uint8_t)(n >> 16);
    im->file[19] = (uint8_t)(n >> 24);
    memcpy(im->file + 20, data, n);
    im->size = 20 + n;
    c64img_reader_mem(&im->reader, im->file, im->size);
    CHECK_EQ(c64img_tap_open(&im->reader, &im->tap), C64IMG_OK);
}

static void image_free(image_t *im) {
    free(im->file);
}

// The pulses of the data, decoded here independently of the library.
static size_t expected_pulses(uint8_t version, const uint8_t *d, uint32_t n, uint64_t *out, size_t cap) {
    size_t k = 0;
    for (uint32_t i = 0; i < n && k < cap;) {
        uint64_t p;
        if (d[i]) {
            p = d[i++] * 8u;
        } else if (version == 0) {
            p = 2048;
            i++;
        } else {
            if (i + 4 > n) {
                break;
            }
            p = d[i + 1] | ((uint32_t)d[i + 2] << 8) | ((uint32_t)d[i + 3] << 16);
            if (!p) {
                p = 2048;
            }
            i += 4;
        }
        out[k++] = p;
    }
    return k;
}

// ---- The rig: the deck on the PIO model ---------------------------------------------------

typedef struct {
    pio_sim_t sim;
    c64tape_deck_t deck;
    c64tape_port_t port;
    uint32_t *ring;
    c64tape_mark_t *marks;
    uint32_t ring_words;
    bool sense_driven, sense_external;
    bool running;
    uint32_t stopped_played;
    uint32_t spin_steps;
    unsigned starts;
    // The DMA: it plays what it was given (sim.avail); the deck's words
    // reach it when it is idle, or from its interrupt when it has moved
    // the last ones, unless the interrupts are off (blackout).
    uint32_t written;
    bool blackout;
    unsigned handovers;
} rig_t;

static void r_refill(void *ctx) {
    rig_t *r = ctx;
    if (r->running && !r->blackout && r->written != r->sim.avail) {
        r->sim.avail = r->written;
        r->handovers++;
    }
}

static void r_start(void *ctx) {
    rig_t *r = ctx;
    sim_restart(&r->sim);
    r->sim.y = r->spin_steps;
    r->sim.ring = r->ring;
    r->sim.mask = r->ring_words - 1u;
    r->sim.refill = r_refill;
    r->sim.refill_ctx = r;
    r->written = 0;
    r->running = true;
    r->starts++;
}

static void r_stop(void *ctx) {
    rig_t *r = ctx;
    if (r->running) {
        r->stopped_played = r->sim.pulled;
    }
    r->running = false;
    sim_set_pindir(&r->sim, false);
}

static void r_written(void *ctx, uint32_t words) {
    rig_t *r = ctx;
    CHECK(words >= r->written);
    CHECK(words - r->sim.pulled <= r->ring_words);  // never overwrites what is not played
    r->written = words;
    if (r->sim.pulled == r->sim.avail) {
        r_refill(r);  // the DMA is idle: give it the words at once
    }
}

static uint32_t r_given(void *ctx) {
    return ((rig_t *)ctx)->sim.avail;
}

static uint32_t r_played(void *ctx) {
    rig_t *r = ctx;
    return r->running ? r->sim.pulled : r->stopped_played;
}

static bool r_idle(void *ctx) {
    rig_t *r = ctx;
    return !r->running ||
           (r->sim.pulled == r->sim.avail && r->written == r->sim.avail && r->sim.pc == 0 && !r->sim.pindir);
}

static bool r_sense_low(void *ctx) {
    rig_t *r = ctx;
    return r->sense_external || r->sense_driven;
}

static void r_sense_drive(void *ctx, bool low) {
    ((rig_t *)ctx)->sense_driven = low;
}

static bool r_motor_on(void *ctx) {
    rig_t *r = ctx;
    return !sim_motor_off(&r->sim, r->sim.cycle);
}

static void rig_init(rig_t *r, uint32_t pio_hz, uint32_t target_hz, c64tape_timing_t timing, uint32_t ring_words,
                     size_t cap) {
    memset(r, 0, sizeof(*r));
    sim_init(&r->sim, c64tape_program_instructions, sizeof(c64tape_program_instructions) / 2, c64tape_wrap_target,
             c64tape_wrap, cap);
    r->ring_words = ring_words;
    r->ring = calloc(ring_words, 4);
    r->marks = calloc(ring_words / 2, sizeof(c64tape_mark_t));
    r->port = (c64tape_port_t){r,      r_start,     r_stop,        r_written,  r_played,
                               r_idle, r_sense_low, r_sense_drive, r_motor_on, r_given};
    c64tape_config_t cfg;
    c64tape_default_config(&cfg, pio_hz, target_hz);
    cfg.timing = timing;
    c64tape_deck_init(&r->deck, &r->port, &cfg, r->ring, r->marks, ring_words);
}

static void rig_free(rig_t *r) {
    sim_free(&r->sim);
    free(r->ring);
    free(r->marks);
}

// Plays (polling every `step` cycles) until the deck stops by itself or
// `until` cycles have passed. Returns the number of times the program ran
// dry.
static unsigned rig_run(rig_t *r, uint64_t until, uint64_t step) {
    unsigned dry = 0;
    while (r->deck.state == C64TAPE_PLAYING && r->sim.cycle < until) {
        c64tape_poll(&r->deck, 0);
        if (r->deck.state != C64TAPE_PLAYING) {
            break;
        }
        uint64_t to = r->sim.cycle + step;
        if (to > until) {
            to = until;
        }
        if (sim_run(&r->sim, to) && !r->deck.source_done) {
            dry++;
        }
    }
    return dry;
}

// ---- Tests --------------------------------------------------------------------------------

static void test_clocks(void) {
    CHECK_EQ(c64tape_recording_hz(0, 0), 985249);
    CHECK_EQ(c64tape_recording_hz(0, 1), 1022727);
    CHECK_EQ(c64tape_recording_hz(0, 2), 1022730);
    CHECK_EQ(c64tape_recording_hz(0, 3), 1023440);
    CHECK_EQ(c64tape_recording_hz(1, 0), 1108405);
    CHECK_EQ(c64tape_recording_hz(2, 0), 886724);
    CHECK_EQ(c64tape_recording_hz(9, 9), 985249);
}

static void test_counter(void) {
    CHECK(c64tape_counter(0) == 0);
    const double end = c64tape_counter(1800);
    CHECK(end > 440 && end < 480);
    double last = -1;
    for (double t = 0; t <= 3600; t += 7.5) {
        const double c = c64tape_counter(t);
        CHECK(c > last);
        CHECK(fabs(c64tape_counter_seconds(c) - t) < 1e-6);
        last = c;
    }
    // The counter runs slower at the end: the first 100 counts take less
    // time than the 100 after counter 300.
    CHECK(c64tape_counter_seconds(100) < c64tape_counter_seconds(400) - c64tape_counter_seconds(300));
    printf("counter: 30 minutes = %.0f, counter 100 = %.0f s\n", end, c64tape_counter_seconds(100));
}

// Pseudo-random pulses: mostly short ones, some long ones (00 + 24 bits in
// version 1), in the range of real tapes.
static uint32_t make_pulses(uint8_t *d, uint32_t cap, unsigned count, uint32_t seed, uint8_t version) {
    uint32_t n = 0;
    for (unsigned i = 0; i < count && n + 4 <= cap; i++) {
        seed = seed * 1664525u + 1013904223u;
        const unsigned kind = (seed >> 24) % 16u;
        if (kind == 0 && version != 0) {
            const uint32_t len = 3000u + (seed >> 8) % 200000u;  // up to 0.2 s
            d[n++] = 0;
            d[n++] = (uint8_t)len;
            d[n++] = (uint8_t)(len >> 8);
            d[n++] = (uint8_t)(len >> 16);
        } else if (kind == 1 && version == 0) {
            d[n++] = 0;
        } else {
            d[n++] = (uint8_t)(0x14 + (seed >> 10) % 0xe0u);
        }
    }
    return n;
}

static void check_edges(const rig_t *r, const uint64_t *p, size_t np, uint32_t rec_hz, uint32_t pio_hz,
                        uint32_t max_low, double *worst) {
    CHECK_EQ(r->sim.nfalls, np);
    CHECK_EQ(r->sim.nrises, np);
    uint64_t f = 0;
    double w = 0;
    for (size_t k = 0; k < np && k < r->sim.nfalls; k++) {
        f += p[k];
        uint32_t low = k + 1 < np ? (uint32_t)(p[k + 1] / 2) : max_low;
        if (low > max_low) {
            low = max_low;
        }
        const double ef = (double)f * pio_hz / rec_hz;
        const double er = (double)(f + low) * pio_hz / rec_hz;
        const double df = fabs((double)r->sim.falls[k] - ef), dr = fabs((double)r->sim.rises[k] - er);
        if (df > w) {
            w = df;
        }
        if (dr > w) {
            w = dr;
        }
    }
    *worst = w;
    CHECK(w <= 2.0);  // two state machine cycles (one step), never adding up
}

static void test_timing(uint8_t version, uint32_t pio_hz, c64tape_timing_t timing, uint8_t platform, uint8_t video,
                        uint32_t target_hz) {
    static uint8_t d[40000];
    static uint64_t p[40000];
    const uint32_t n = make_pulses(d, sizeof(d), 6000, 1234u + version + platform, version);
    image_t im;
    image_make(&im, version, platform, video, d, n);
    const size_t np = expected_pulses(version, d, n, p, 40000);
    rig_t r;
    rig_init(&r, pio_hz, target_hz, timing, 4096, np + 10);
    CHECK_EQ(c64tape_insert(&r.deck, &im.tap), C64TAPE_OK);
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    CHECK(r.sense_driven);
    const unsigned dry = rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.state, C64TAPE_STOPPED);
    CHECK(r.deck.at_end);
    CHECK(!r.sense_driven);  // PLAY released at the end
    CHECK(!r.sim.pindir);
    CHECK_EQ(r.deck.underruns, 0);
    const uint32_t rec_hz = timing == C64TAPE_TARGET_CYCLES ? target_hz : c64tape_recording_hz(platform, video);
    const uint32_t max_low = (uint32_t)(((uint64_t)C64TAPE_MAX_LOW_US * rec_hz + 500000u) / 1000000u);
    double worst;
    check_edges(&r, p, np, rec_hz, pio_hz, max_low, &worst);
    uint64_t total = 0;
    for (size_t k = 0; k < np; k++) {
        total += p[k];
    }
    CHECK_EQ(c64tape_position(&r.deck), total);
    printf("v%u %s platform %u video %u at %u MHz: %zu edges, %.1f s, worst %.2f cycles (%.1f ns)\n", version,
           timing == C64TAPE_TARGET_CYCLES ? "target cycles" : "real time", platform, video, pio_hz / 1000000u, np,
           (double)total / rec_hz, worst, worst * 1e9 / pio_hz);
    rig_free(&r);
    image_free(&im);
}

// The fast path of the model gives the same edges as cycle-by-cycle.
static void test_model_fast_path(void) {
    uint8_t d[400];
    const uint32_t n = make_pulses(d, sizeof(d), 80, 99, 1);
    image_t im;
    image_make(&im, 1, 0, 0, d, n);
    uint64_t falls[2][200];
    size_t nf[2];
    for (unsigned fast = 0; fast < 2; fast++) {
        rig_t r;
        rig_init(&r, 12000000u, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 64, 200);
        r.sim.fast = fast;
        const uint64_t off[] = {300000, 2000000, 2000001, 2400000};  // a pause, and a 1-cycle glitch later
        r.sim.toggles = off;
        r.sim.ntoggles = 4;
        r.spin_steps = 1000;
        c64tape_insert(&r.deck, &im.tap);
        c64tape_play(&r.deck);
        rig_run(&r, UINT64_MAX, 20000);
        nf[fast] = r.sim.nfalls;
        memcpy(falls[fast], r.sim.falls, sizeof(uint64_t) * r.sim.nfalls);
        rig_free(&r);
    }
    CHECK_EQ(nf[0], nf[1]);
    CHECK(!memcmp(falls[0], falls[1], nf[0] * sizeof(uint64_t)));
    image_free(&im);
}

static void test_v0_overflow(void) {
    // Version 0: a zero is an overflow of unknown length, played as 2048 cycles.
    const uint8_t d[] = {0x30, 0x00, 0x30, 0x00, 0x00, 0x42};
    image_t im;
    image_make(&im, 0, 0, 0, d, sizeof(d));
    rig_t r;
    rig_init(&r, 985249u * 2, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 16, 16);  // 2 PIO cycles per C64 cycle
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, 1000);
    CHECK_EQ(r.sim.nfalls, 6);
    const uint64_t want[] = {384, 384 + 2048, 384 + 2048 + 384, 384 + 4096 + 384, 384 + 6144 + 384,
                             384 + 6144 + 384 + 528};
    for (unsigned k = 0; k < 6; k++) {
        CHECK(llabs((long long)r.sim.falls[k] - (long long)(want[k] * 2)) <= 2);
    }
    // The same bytes in version 1: 00 then three bytes of count.
    image_free(&im);
    const uint8_t d1[] = {0x30, 0x00, 0x10, 0x27, 0x00, 0x30};  // 10000 cycles
    image_make(&im, 1, 0, 0, d1, sizeof(d1));
    rig_free(&r);
    rig_init(&r, 985249u * 2, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 16, 16);
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, 1000);
    CHECK_EQ(r.sim.nfalls, 3);
    CHECK(llabs((long long)r.sim.falls[1] - (384 + 10000) * 2) <= 2);
    CHECK(llabs((long long)r.sim.falls[2] - (384 + 10000 + 384) * 2) <= 2);
    // The low time after the long gap's edge is half the next pulse; the
    // one before it is capped (500 us = 493 cycles, not 5000).
    CHECK(llabs((long long)(r.sim.rises[0] - r.sim.falls[0]) - 493 * 2) <= 2);
    CHECK(llabs((long long)(r.sim.rises[1] - r.sim.falls[1]) - 192 * 2) <= 2);
    rig_free(&r);
    image_free(&im);
}

static void test_v2_half_waves(void) {
    // Version 2: pairs of half waves; released for the first, low for the second.
    const uint8_t d[] = {0x20, 0x30, 0x40, 0x10, 0x00, 0x00, 0x01, 0x00, 0x30, 0x55};
    image_t im;
    image_make(&im, 2, 2, 0, d, sizeof(d));  // C16 PAL
    rig_t r;
    const uint32_t pio_hz = 886724u * 4;
    rig_init(&r, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 16, 16);
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, 1000);
    // Half waves: 256, 384 | 512, 128 | 256 (00, then 00 01 00), 384 | 0x55 left over: dropped.
    CHECK_EQ(r.sim.nfalls, 3);
    const uint64_t fall[] = {256, 256 + 384 + 512, 256 + 384 + 512 + 128 + 256};
    const uint64_t low[] = {384, 128, 384};
    for (unsigned k = 0; k < 3 && k < r.sim.nfalls; k++) {
        CHECK(llabs((long long)r.sim.falls[k] - (long long)fall[k] * 4) <= 2);
        CHECK(llabs((long long)(r.sim.rises[k] - r.sim.falls[k]) - (long long)low[k] * 4) <= 2);
    }
    rig_free(&r);
    image_free(&im);
}

static void test_motor(void) {
    uint8_t d[3000];
    for (unsigned i = 0; i < sizeof(d); i++) {
        d[i] = (uint8_t)(0x30 + (i * 7) % 0x30);
    }
    uint64_t p[3000];
    const size_t np = expected_pulses(1, d, sizeof(d), p, 3000);
    image_t im;
    image_make(&im, 1, 0, 0, d, sizeof(d));
    const uint32_t pio_hz = 150000000u;
    // Reference: no pauses.
    rig_t ref;
    rig_init(&ref, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 4096, 4000);
    c64tape_insert(&ref.deck, &im.tap);
    c64tape_play(&ref.deck);
    rig_run(&ref, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(ref.sim.nfalls, np);

    // Off at power-up for 50 ms, then off twice while playing: once in a
    // high phase, once in a low phase (just after the 1000th edge).
    rig_t r;
    rig_init(&r, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 4096, 4000);
    r.spin_steps = pio_hz / 10u / 2u;  // 100 ms
    const uint64_t spin = 2ull * r.spin_steps;
    const uint64_t t1 = pio_hz / 2u;  // 0.5 s into the tape
    const uint64_t in_low = ref.sim.falls[1000] + 50u;
    CHECK(in_low < ref.sim.rises[1000]);
    uint64_t toggles[6] = {0, pio_hz / 20u, 0, 0, 0, 0};
    // Times shift with each pause; work out when the 1000th edge comes.
    const uint64_t shift0 = pio_hz / 20u + spin;
    toggles[2] = t1 + shift0;
    toggles[3] = toggles[2] + pio_hz / 5u;  // 200 ms
    const uint64_t shift1 = shift0 + pio_hz / 5u + spin;
    toggles[4] = in_low + shift1;
    toggles[5] = toggles[4] + pio_hz / 10u;
    const uint64_t shift2 = shift1 + pio_hz / 10u + spin;
    r.sim.toggles = toggles;
    r.sim.ntoggles = 6;
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(r.sim.nfalls, np);  // no edge lost, none added
    CHECK_EQ(r.deck.underruns, 0);
    double worst = 0;
    for (size_t k = 0; k < np && k < r.sim.nfalls; k++) {
        const uint64_t shift = ref.sim.falls[k] < t1 ? shift0 : k <= 1000 ? shift1 : shift2;
        const double e = fabs((double)r.sim.falls[k] - (double)(ref.sim.falls[k] + shift));
        if (e > worst) {
            worst = e;
        }
    }
    // A pause costs a few cycles of the program (13) on top of its length
    // and the spin-up.
    CHECK(worst <= 16);
    // The 1000th edge's low phase ends at the pause (released), not later.
    CHECK(llabs((long long)r.sim.rises[1000] - (long long)toggles[4]) <= 2);
    printf("motor: 3 pauses with 100 ms spin-up, %zu edges, all within %.0f cycles of the expected time\n", np,
           worst);
    rig_free(&ref);
    rig_free(&r);
    image_free(&im);
}

static void kernal_tape(image_t *im, uint8_t video, uint8_t *hdr) {
    static uint8_t buf[60000];
    kenc_t k = {buf, 0, sizeof(buf)};
    kenc_header(hdr, "COMPACT 64 TEST", 0x0801, 0x1234);
    // A long gap first, as after a rewind (00 + 24 bits: 0.25 s).
    kenc_pulse(&k, 0);
    kenc_pulse(&k, 0x90);
    kenc_pulse(&k, 0xc1);
    kenc_pulse(&k, 0x03);
    kenc_block(&k, hdr, 192, 1500);
    image_make(im, 1, 0, video, buf, k.len);
}

static void test_kernal(uint32_t target_hz, c64tape_timing_t timing, uint8_t video, bool pause) {
    image_t im;
    uint8_t hdr[192];
    kernal_tape(&im, video, hdr);
    const uint32_t pio_hz = 300000000u;
    rig_t r;
    rig_init(&r, pio_hz, target_hz, timing, 2048, 20000);
    r.spin_steps = pio_hz / 10u / 2u;
    const uint64_t toggles[] = {pio_hz / 2u, pio_hz};  // motor off 0.5 s into the leader, for 0.5 s
    if (pause) {
        r.sim.toggles = toggles;
        r.sim.ntoggles = 2;
    }
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    // What the C64 measures: the time between falling edges in its PHI2 cycles.
    double *iv = calloc(r.sim.nfalls, sizeof(double));
    for (size_t i = 1; i < r.sim.nfalls; i++) {
        iv[i - 1] = (double)(r.sim.falls[i] - r.sim.falls[i - 1]) * target_hz / pio_hz;
    }
    kdec_t k;
    CHECK_EQ(kdec_run(&k, iv, r.sim.nfalls - 1), 2);
    CHECK_EQ(k.parity_errors, 0);
    for (unsigned c = 0; c < 2; c++) {
        CHECK_EQ(k.len[c], 193);
        CHECK(!memcmp(k.data[c], hdr, 192));
        uint8_t sum = 0;
        for (unsigned i = 0; i < 192; i++) {
            sum ^= k.data[c][i];
        }
        CHECK_EQ(k.data[c][192], sum);
        for (unsigned i = 0; i < 9; i++) {
            CHECK_EQ(k.countdown[c][i], (c ? 0x00 : 0x80) | (9 - i));
        }
    }
    CHECK(!memcmp(k.data[0] + 5, "COMPACT 64 TEST ", 16));
    CHECK_EQ(k.data[0][1] | (k.data[0][2] << 8), 0x0801);
    printf("KERNAL loader model, %s tape on a %s C64, %s%s: header \"%.16s\" read, both copies, checksum ok\n",
           video ? "NTSC" : "PAL", target_hz == C64TAPE_PAL_PHI2_HZ ? "PAL" : "NTSC",
           timing == C64TAPE_TARGET_CYCLES ? "target cycles" : "real time", pause ? ", motor paused in the leader" : "",
           (const char *)k.data[0] + 5);
    free(iv);
    rig_free(&r);
    image_free(&im);
}

// Interrupts off on all cores for a while (a flash erase, #243): the
// supervisor asks c64tape_unattended_us() first and waits until it covers
// the blackout. The tape must still load, without a gap.
static void test_blackout(void) {
    image_t im;
    uint8_t hdr[192];
    kernal_tape(&im, 0, hdr);
    const uint32_t pio_hz = 300000000u;
    const uint32_t blackout_us = 100000;  // more than a typical 4 KB erase (45 ms)
    rig_t r;
    rig_init(&r, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 2048, 20000);
    c64tape_insert(&r.deck, &im.tap);
    CHECK_EQ(c64tape_unattended_us(&r.deck), UINT32_MAX);  // not playing
    c64tape_play(&r.deck);
    const uint64_t step = pio_hz / 1000u;
    uint64_t next = pio_hz / 4u;
    unsigned blackouts = 0, dry = 0;
    uint32_t most = 0, wait_most = 0;
    while (r.deck.state == C64TAPE_PLAYING) {
        c64tape_poll(&r.deck, 0);
        if (r.deck.state != C64TAPE_PLAYING) {
            break;
        }
        const uint32_t u = c64tape_unattended_us(&r.deck);
        if (u != UINT32_MAX && u > most) {
            most = u;
        }
        if (r.sim.cycle >= next && u >= blackout_us) {
            // Nothing runs but the PIO and the DMA: no poll, no interrupt.
            const uint32_t waited = (uint32_t)((r.sim.cycle - next) / (pio_hz / 1000000u));
            if (waited > wait_most) {
                wait_most = waited;
            }
            r.blackout = true;
            if (sim_run(&r.sim, r.sim.cycle + (uint64_t)blackout_us * (pio_hz / 1000000u))) {
                dry++;
            }
            r.blackout = false;
            blackouts++;
            next = r.sim.cycle + pio_hz / 3u;
            continue;
        }
        if (sim_run(&r.sim, r.sim.cycle + step) && !r.deck.source_done) {
            dry++;
        }
    }
    CHECK_EQ(dry, 0);
    CHECK_EQ(r.deck.underruns, 0);
    CHECK(blackouts >= 10);
    CHECK(most >= 300000);  // the KERNAL's format: about 0.4 s in the ring
    double *iv = calloc(r.sim.nfalls, sizeof(double));
    for (size_t i = 1; i < r.sim.nfalls; i++) {
        iv[i - 1] = (double)(r.sim.falls[i] - r.sim.falls[i - 1]) * C64TAPE_PAL_PHI2_HZ / pio_hz;
    }
    kdec_t k;
    CHECK_EQ(kdec_run(&k, iv, r.sim.nfalls - 1), 2);
    CHECK_EQ(k.parity_errors, 0);
    CHECK(!memcmp(k.data[0], hdr, 192));
    CHECK(!memcmp(k.data[1], hdr, 192));
    printf("blackouts: %u of %u ms with interrupts off, each after c64tape_unattended_us() allowed it "
           "(waited up to %u ms, up to %u ms unattended): tape read, no gap\n",
           blackouts, blackout_us / 1000u, wait_most / 1000u, most / 1000u);
    // The answer is a lower bound wherever it is asked: a blackout of
    // exactly that long never runs the ring dry.
    c64tape_rewind(&r.deck);
    c64tape_play(&r.deck);
    unsigned exact = 0, polls = 0;
    dry = 0;
    while (r.deck.state == C64TAPE_PLAYING) {
        c64tape_poll(&r.deck, 0);
        if (r.deck.state != C64TAPE_PLAYING) {
            break;
        }
        const uint32_t u = c64tape_unattended_us(&r.deck);
        if (++polls % 5u == 0 && u != UINT32_MAX) {
            r.blackout = true;
            if (sim_run(&r.sim, r.sim.cycle + (uint64_t)u * (pio_hz / 1000000u))) {
                dry++;
            }
            r.blackout = false;
            exact++;
        }
        if (sim_run(&r.sim, r.sim.cycle + step) && !r.deck.source_done) {
            dry++;
        }
    }
    CHECK_EQ(dry, 0);
    CHECK(exact >= 10);
    printf("blackouts exactly as long as c64tape_unattended_us() said, at %u places: never dry\n", exact);
    // Without asking: a blackout longer than the ring runs it dry.
    c64tape_rewind(&r.deck);
    c64tape_play(&r.deck);
    rig_run(&r, r.sim.cycle + pio_hz / 2u, step);
    r.blackout = true;
    CHECK(sim_run(&r.sim, r.sim.cycle + pio_hz));
    r.blackout = false;
    free(iv);
    rig_free(&r);
    image_free(&im);
}

static void test_controls(void) {
    uint8_t d[2000];
    for (unsigned i = 0; i < sizeof(d); i++) {
        d[i] = (uint8_t)(0x28 + (i * 13) % 0x40);
    }
    uint64_t p[2000];
    const size_t np = expected_pulses(1, d, sizeof(d), p, 2000);
    image_t im;
    image_make(&im, 1, 0, 0, d, sizeof(d));
    const uint32_t pio_hz = 20000000u;
    rig_t r;
    rig_init(&r, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 256, 4000);

    // No tape.
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_ERR_NO_TAPE);
    CHECK_EQ(c64tape_rewind(&r.deck), C64TAPE_ERR_NO_TAPE);
    CHECK_EQ(c64tape_insert(&r.deck, &im.tap), C64TAPE_OK);
    // A real Datasette holds PLAY down: the virtual one stays out of the way.
    r.sense_external = true;
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_ERR_BUSY);
    CHECK(!r.sense_driven);
    CHECK_EQ(r.starts, 0);
    r.sense_external = false;

    // Play part of it, stop, play on: the edges continue where they were.
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    CHECK(r.sense_driven);
    rig_run(&r, pio_hz / 4u, pio_hz / 1000u);  // 0.25 s
    const size_t first = r.sim.nfalls;
    CHECK(first > 100 && first < np);
    c64tape_stop(&r.deck);
    CHECK(!r.sense_driven);
    CHECK(!r.sim.pindir);
    CHECK_EQ(r.deck.state, C64TAPE_STOPPED);
    const uint64_t pos = c64tape_position(&r.deck);
    // The position is the start of the pulse that was playing.
    uint64_t f = 0;
    size_t k = 0;
    while (k < np && f + p[k] <= pos) {
        f += p[k++];
    }
    CHECK_EQ(f, pos);
    CHECK(k == first || k + 1 == first);  // at most the edge that was due again
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(r.sim.nfalls, np - k);
    // The first edge after the restart comes one pulse after the start.
    CHECK(llabs((long long)r.sim.falls[0] - (long long)((double)p[k] * pio_hz / C64TAPE_PAL_PHI2_HZ)) <= 2);
    CHECK(r.deck.at_end);
    CHECK(!r.sense_driven);
    uint64_t total = 0;
    for (size_t i = 0; i < np; i++) {
        total += p[i];
    }
    CHECK_EQ(c64tape_position(&r.deck), total);

    // Rewind: from the start again, all edges.
    CHECK_EQ(c64tape_rewind(&r.deck), C64TAPE_OK);
    CHECK_EQ(c64tape_position(&r.deck), 0);
    CHECK(!r.deck.at_end);
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(r.sim.nfalls, np);

    // Wind to a time and to a counter value: the position is the start of
    // the pulse that holds it, and playing from there gives the rest.
    const double half = (double)total / 2 / C64TAPE_PAL_PHI2_HZ;
    CHECK_EQ(c64tape_wind_seconds(&r.deck, half), C64TAPE_OK);
    const uint64_t at = c64tape_position(&r.deck);
    f = 0;
    k = 0;
    while (k < np && f + p[k] <= (uint64_t)(half * C64TAPE_PAL_PHI2_HZ + 0.5)) {
        f += p[k++];
    }
    CHECK_EQ(at, f);
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(r.sim.nfalls, np - k);
    const double counter = c64tape_counter(half / 2);
    CHECK_EQ(c64tape_wind_counter(&r.deck, counter), C64TAPE_OK);
    CHECK(fabs(c64tape_position_seconds(&r.deck) - half / 2) < 0.001);  // within a pulse
    // Winding while playing stops first; past the end winds to the end.
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    rig_run(&r, r.sim.cycle + pio_hz / 100u, pio_hz / 1000u);
    CHECK_EQ(c64tape_wind_seconds(&r.deck, 1e6), C64TAPE_OK);
    CHECK_EQ(r.deck.state, C64TAPE_STOPPED);
    CHECK(!r.sense_driven);
    CHECK(r.deck.at_end);
    CHECK_EQ(c64tape_position(&r.deck), total);
    CHECK_EQ(c64tape_wind_seconds(&r.deck, -1), C64TAPE_ERR_ARGS);
    // Playing at the end gives no edges and stops at once.
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_OK);
    rig_run(&r, UINT64_MAX, pio_hz / 1000u);
    CHECK_EQ(r.sim.nfalls, 0);
    CHECK_EQ(r.deck.state, C64TAPE_STOPPED);
    // Eject while playing: both lines released.
    c64tape_rewind(&r.deck);
    c64tape_play(&r.deck);
    rig_run(&r, r.sim.cycle + pio_hz / 100u, pio_hz / 1000u);
    c64tape_eject(&r.deck);
    CHECK(!r.sense_driven);
    CHECK(!r.sim.pindir);
    CHECK_EQ(r.deck.state, C64TAPE_EMPTY);
    CHECK_EQ(c64tape_play(&r.deck), C64TAPE_ERR_NO_TAPE);
    // Not a .tap the deck plays.
    c64img_tap_t bad = im.tap;
    bad.version = 3;
    CHECK_EQ(c64tape_insert(&r.deck, &bad), C64TAPE_ERR_FORMAT);
    CHECK_EQ(c64tape_insert(&r.deck, NULL), C64TAPE_ERR_FORMAT);
    rig_free(&r);
    image_free(&im);
}

// A tiny ring that wraps all the time, and a main loop that is late.
static void test_ring(void) {
    uint8_t d[3000];
    for (unsigned i = 0; i < sizeof(d); i++) {
        d[i] = (uint8_t)(0x20 + (i * 5) % 0x60);
    }
    uint64_t p[3000];
    const size_t np = expected_pulses(1, d, sizeof(d), p, 3000);
    image_t im;
    image_make(&im, 1, 0, 0, d, sizeof(d));
    const uint32_t pio_hz = 50000000u;
    rig_t r;
    rig_init(&r, pio_hz, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 16, 4000);  // 8 edges
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    // Polled every 0.5 ms: 8 edges of at least 0.25 ms always last.
    CHECK_EQ(rig_run(&r, UINT64_MAX, pio_hz / 2000u), 0);
    double worst;
    check_edges(&r, p, np, C64TAPE_PAL_PHI2_HZ, pio_hz, 493, &worst);
    CHECK_EQ(r.deck.underruns, 0);
    // Polled every 5 ms: the ring runs dry, and the deck counts it.
    c64tape_rewind(&r.deck);
    c64tape_play(&r.deck);
    const unsigned dry = rig_run(&r, UINT64_MAX, pio_hz / 200u);
    CHECK(dry > 0);
    CHECK(r.deck.underruns > 0);
    CHECK_EQ(r.sim.nfalls, np);  // late, but every edge still comes, in order
    printf("ring of 8 edges: exact when polled every 0.5 ms; polled every 5 ms it ran dry %u times (counted %u)\n",
           dry, r.deck.underruns);
    rig_free(&r);
    image_free(&im);
}

// A long pulse cut off by the end of the file: the edges before it play,
// then the deck stops and reports it.
static void test_truncated(void) {
    const uint8_t d[] = {0x30, 0x30, 0x42, 0x00, 0x10};
    image_t im;
    image_make(&im, 1, 0, 0, d, sizeof(d));
    rig_t r;
    rig_init(&r, 10000000u, C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 16, 16);
    c64tape_insert(&r.deck, &im.tap);
    c64tape_play(&r.deck);
    rig_run(&r, UINT64_MAX, 10000);
    CHECK_EQ(r.sim.nfalls, 3);
    CHECK_EQ(r.deck.state, C64TAPE_STOPPED);
    CHECK_EQ(r.deck.error, C64TAPE_ERR_IO);
    CHECK(!r.sense_driven);
    rig_free(&r);
    image_free(&im);
}

int main(void) {
    test_clocks();
    test_counter();
    test_model_fast_path();
    test_timing(1, 150000000u, C64TAPE_REALTIME, 0, 0, C64TAPE_PAL_PHI2_HZ);
    test_timing(1, 300000000u, C64TAPE_REALTIME, 0, 0, C64TAPE_NTSC_PHI2_HZ);
    test_timing(1, 300000000u, C64TAPE_REALTIME, 0, 1, C64TAPE_PAL_PHI2_HZ);
    test_timing(0, 150000000u, C64TAPE_REALTIME, 0, 0, C64TAPE_PAL_PHI2_HZ);
    test_timing(1, 150000000u, C64TAPE_TARGET_CYCLES, 0, 0, C64TAPE_NTSC_PHI2_HZ);
    test_timing(1, 133000000u, C64TAPE_REALTIME, 1, 0, C64TAPE_PAL_PHI2_HZ);
    test_v0_overflow();
    test_v2_half_waves();
    test_motor();
    test_kernal(C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 0, false);
    test_kernal(C64TAPE_NTSC_PHI2_HZ, C64TAPE_REALTIME, 0, true);
    test_kernal(C64TAPE_NTSC_PHI2_HZ, C64TAPE_TARGET_CYCLES, 0, false);
    test_kernal(C64TAPE_PAL_PHI2_HZ, C64TAPE_REALTIME, 1, false);
    test_blackout();
    test_controls();
    test_ring();
    test_truncated();
    return check_report("test_tape");
}
