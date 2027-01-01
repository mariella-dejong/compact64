// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the CIA controllers' driver gate
// (firmware/libraries/Compact64Cia/src/cia_gate.c, #276).

#include "cia_gate.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int checks, failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        checks++;                                           \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("FAIL %s:%d: ", __FILE__, __LINE__);     \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

static cia_gate_config_t cfg;

static uint32_t rng = 1;
static uint32_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

// PHI2 at `hz` for `us`, in windows of `win_us` (+ up to `jitter_us`, as
// the watcher's returns vary), counted as core 0 does: whole cycles since
// the last window. Returns the time in us at which the gate first changed,
// 0 if it did not.
static double phase;  // cycles not yet counted
static uint32_t run(cia_gate_t *g, double hz, uint32_t us, uint32_t win_us, uint32_t jitter_us) {
    uint32_t t = 0, changed_at = 0;
    while (t < us) {
        const uint32_t w = win_us + (jitter_us ? next() % (jitter_us + 1) : 0);
        phase += hz * w / 1e6;
        const uint32_t cycles = (uint32_t)phase;
        phase -= cycles;
        t += w;
        if (cia_gate_step(g, &cfg, cycles, w) && !changed_at) {
            changed_at = t;
        }
    }
    return changed_at;
}

// Core 1's bus loop against PHI2, as the gate sees it: the passes it counts
// when the passes with ~RESET low take long. The samplers keep up to 8
// cycles for it and drop the rest; a pass begins when its cycle is there and
// the one before is done. In clocks at 300 MHz: `first` for a pass that does
// the whole reset (about 440: the bench once counted 677 passes per ms),
// `low` for the others with ~RESET low, HIGH_CLOCKS with it high and no
// access (both estimates from the disassembly). This is a model of
// cia_bus_run(), not its code.
typedef enum { RESET_LOW, RESET_HIGH, RESET_HUM, RESET_RANDOM, RESET_TOGGLES } reset_t;
#define FIFO_CYCLES 8u
#define HIGH_CLOCKS 200u

static uint32_t run_reset(cia_gate_t *g, reset_t how, double hz, uint32_t first, uint32_t low, uint32_t ms) {
    const double cycle = 300e6 / hz;
    double t = 0, end = 300e3;  // of the pass, of the window
    uint32_t passes = 0, done = 0;
    uint64_t n = 0;  // the cycle
    bool in_reset = false;
    while (done < ms) {
        const uint64_t in = (uint64_t)(t / cycle);  // cycles that have begun
        if (in < n) {
            t = (double)n * cycle;  // waits for the next one
        } else if (in - n > FIFO_CYCLES) {
            n = in - FIFO_CYCLES;  // dropped
        }
        const bool high = how == RESET_HIGH     ? true
                          : how == RESET_HUM    ? (n / 10000u) & 1u  // about 50 Hz
                          : how == RESET_RANDOM ? next() & 1u
                          : how == RESET_TOGGLES ? n & 1u
                                                 : false;
        t += high ? HIGH_CLOCKS : in_reset ? low : first;
        in_reset = !high;
        n++;
        while (t >= end && done < ms) {
            done++;
            end += 300e3;
            if (cia_gate_step(g, &cfg, passes, 1000)) {
                return done;
            }
            passes = 0;
        }
        passes++;
    }
    return 0;
}

static void test_opens(const char *what, double hz) {
    cia_gate_t g;
    cia_gate_init(&g);
    phase = 0;
    CHECK(!g.open, "%s: starts closed", what);
    const uint32_t at = run(&g, hz, 200000, 1000, 30);
    CHECK(g.open && at >= cfg.on_ms * 1000u && at <= cfg.on_ms * 1000u + 1100u,
          "%s (%.0f Hz): opens after %u ms, got %u us", what, hz, cfg.on_ms, at);
    CHECK(g.opens == 1 && g.closes == 0, "%s: one open", what);
    CHECK(g.rate + 2 >= (uint32_t)(hz / 1000) && g.rate <= (uint32_t)(hz / 1000) + 2, "%s: rate %u", what, g.rate);
    const uint32_t off = run(&g, 0, 10000, 1000, 30);
    CHECK(!g.open && off >= cfg.off_ms * 1000u && off <= cfg.off_ms * 1000u + 1100u,
          "%s: closes %u ms after PHI2 stops, got %u us", what, cfg.off_ms, off);
}

// Random counts in windows of 1 ms, as a floating PHI2 might give: `lo` to
// `hi` cycles. Returns true if the gate opened.
static bool noise(uint32_t lo, uint32_t hi, uint32_t ms) {
    cia_gate_t g;
    cia_gate_init(&g);
    for (uint32_t i = 0; i < ms; i++) {
        cia_gate_step(&g, &cfg, lo + next() % (hi - lo + 1), 1000);
    }
    return g.opens != 0;
}

int main(void) {
    cfg = cia_gate_default_config();
    CHECK(cfg.on_ms == 50 && cfg.off_ms == 2 && cfg.min_rate == 800 && cfg.max_rate == 1400 && cfg.max_jump == 32,
          "defaults");

    // The board: PAL, NTSC, 110 % PAL; the bench at 100 % between batches.
    test_opens("PAL", 985248);
    test_opens("NTSC", 1022727);
    test_opens("110 % PAL", 985248 * 1.1);
    test_opens("125 % PAL", 985248 * 1.25);

    // Outside the range: never opens.
    {
        static const double slow[] = {0, 1000, 500000, 790000, 1410000, 2000000, 10e6};
        for (unsigned i = 0; i < sizeof(slow) / sizeof(slow[0]); i++) {
            cia_gate_t g;
            cia_gate_init(&g);
            phase = 0;
            CHECK(run(&g, slow[i], 500000, 1000, 30) == 0 && !g.open, "%.0f Hz: stays closed", slow[i]);
        }
    }

    // The limits: 800 and 1400 per ms open, 799 and 1401 do not.
    {
        static const struct {
            uint32_t rate;
            bool opens;
        } lim[] = {{799, false}, {800, true}, {1400, true}, {1401, false}};
        for (unsigned i = 0; i < 4; i++) {
            cia_gate_t g;
            cia_gate_init(&g);
            for (unsigned k = 0; k < 100; k++) {
                cia_gate_step(&g, &cfg, lim[i].rate, 1000);
            }
            CHECK(g.open == lim[i].opens, "limit %u per ms: open %d", lim[i].rate, g.open);
        }
    }

    // One window short of on_ms, then a bad one: starts again.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        for (unsigned k = 0; k < cfg.on_ms - 1; k++) {
            cia_gate_step(&g, &cfg, 985, 1000);
        }
        CHECK(!g.open, "49 ms: still closed");
        cia_gate_step(&g, &cfg, 0, 1000);
        for (unsigned k = 0; k < cfg.on_ms - 1; k++) {
            cia_gate_step(&g, &cfg, 985, 1000);
        }
        CHECK(!g.open, "a gap at 49 ms: 49 ms more is not enough");
        cia_gate_step(&g, &cfg, 985, 1000);
        CHECK(g.open, "50 ms in a row: open");
    }

    // Steady: a jump of more than max_jump starts a new run of good windows.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        for (unsigned k = 0; k < 200; k++) {
            cia_gate_step(&g, &cfg, k & 1 ? 900 : 1100, 1000);
        }
        CHECK(!g.open, "alternating 900 and 1100 per ms: stays closed");
        cia_gate_init(&g);
        for (unsigned k = 0; k < 200; k++) {
            cia_gate_step(&g, &cfg, 985 + (k % 3) * 16, 1000);
        }
        CHECK(g.open, "985 to 1017 per ms (jumps of 16 and 32): opens");
    }

    // Noise: random counts over wide and narrow ranges, 10 s each.
    CHECK(!noise(0, 3000, 10000), "noise 0 to 3000: stays closed");
    CHECK(!noise(500, 1700, 10000), "noise 500 to 1700: stays closed");
    CHECK(!noise(800, 1400, 10000), "noise 800 to 1400: stays closed");
    CHECK(!noise(900, 1100, 10000), "noise 900 to 1100: stays closed");
    CHECK(noise(980, 1000, 1000), "985 +-10: opens (as steady as a crystal)");

    // The bench: 512-cycle batches (0.52 ms) with pauses between them.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        for (unsigned k = 0; k < 5000; k++) {
            const uint32_t pause = 200 + next() % 2000;
            cia_gate_step(&g, &cfg, 512, 520 + pause);
        }
        CHECK(!g.open, "bench batches with pauses: stays closed");
    }

    // Short glitches with the gate open: 1 ms without PHI2 does not close
    // it, 2 ms do.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        phase = 0;
        run(&g, 985248, 100000, 1000, 0);
        CHECK(g.open, "glitch: open");
        cia_gate_step(&g, &cfg, 0, 1000);
        CHECK(g.open, "1 ms without PHI2: still open");
        cia_gate_step(&g, &cfg, 985, 1000);
        cia_gate_step(&g, &cfg, 0, 1000);
        CHECK(g.open, "1 ms again after a good one: still open");
        cia_gate_step(&g, &cfg, 0, 1000);
        CHECK(!g.open && g.closes == 1, "2 ms in a row: closed");
    }

    // Long windows (core 0 was in the watcher while PHI2 ran): they never
    // open the gate, and close it only if the rate is not plausible.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        phase = 0;
        run(&g, 985248, 100000, 1000, 0);
        CHECK(g.open, "long window: open");
        CHECK(!cia_gate_step(&g, &cfg, 985248, 1000000u) && g.open && g.skipped == 1 && g.rate == 985,
              "a second at PAL: skipped, rate %u", g.rate);
        CHECK(!cia_gate_step(&g, &cfg, 984264, 1000000u) && g.open, "PHI2 stopped 1 ms before its end: skipped");
        CHECK(!cia_gate_step(&g, &cfg, 5, 0) && g.skipped == 3, "0 us: skipped");
        cia_gate_step(&g, &cfg, 0, 1000);
        cia_gate_step(&g, &cfg, 0, 1000);
        CHECK(!g.open, "then 2 ms without PHI2: closed");
        CHECK(!cia_gate_step(&g, &cfg, 0xFFFFFFFFu, 10000) && !g.open, "a count near 2^32: no overflow, closed");
        // Edges without a pause of 50 us keep the watcher from returning
        // before its 1 s: a floating PHI2 at 30 kHz, or 2 MHz.
        const uint32_t wrong[] = {30000, 799000, 1401000, 2000000};
        for (unsigned i = 0; i < sizeof(wrong) / sizeof(wrong[0]); i++) {
            cia_gate_init(&g);
            phase = 0;
            run(&g, 985248, 100000, 1000, 0);
            CHECK(g.open && cia_gate_step(&g, &cfg, wrong[i], 1000000u) && !g.open && g.closes == 1,
                  "a second at %u Hz: closed", wrong[i]);
        }
        cia_gate_init(&g);
        for (unsigned i = 0; i < 10; i++) {
            CHECK(!cia_gate_step(&g, &cfg, 985248, 1000000u) && !g.open, "long windows do not open it");
        }
    }

    // The watcher's own check of a long window (#385): yes where
    // cia_gate_step() would skip it, with the same rate and count, and no,
    // without a change, where that closes the gate. At the limits, to the
    // cycle, and for random windows.
    {
        cia_gate_t open, a, b;
        cia_gate_init(&open);
        phase = 0;
        run(&open, 985248, 100000, 1000, 0);
        unsigned yes = 0, no = 0;
        for (unsigned i = 0; i < 200000; i++) {
            const uint32_t us = i % 4 == 0 ? 1000000 : CIA_GATE_WINDOW_MAX_US + 1 + next() % 2500000;
            const uint32_t limit = (uint32_t)((uint64_t)us * (i & 1 ? cfg.min_rate : cfg.max_rate) / 1000);
            const uint32_t cycles = i % 3 == 0   ? limit - 2000 + next() % 4000
                                    : i % 3 == 1 ? limit - 3 + next() % 6
                                                 : next() % (3 * us);
            a = b = open;
            const bool keep = cia_gate_keep(&a, &cfg, cycles, us);
            const bool closes = cia_gate_step(&b, &cfg, cycles, us);
            yes += keep;
            no += !keep;
            CHECK(keep == !closes, "%u cycles in %u us: keep %d, closes %d", cycles, us, keep, closes);
            CHECK(!memcmp(&a, keep ? &b : &open, sizeof(a)), "%u cycles in %u us: the gate's state", cycles, us);
        }
        CHECK(yes > 40000 && no > 40000, "both answers: %u, %u", yes, no);
        a = open;
        CHECK(!cia_gate_keep(&a, &cfg, 0, 0) && !cia_gate_keep(&a, &cfg, 0, 1000000u) &&
                  !cia_gate_keep(&a, &cfg, 0xFFFFFFFFu, 1000000u) && !memcmp(&a, &open, sizeof(a)),
              "no time, no PHI2, a count near 2^32");
    }

    // Long windows with the gate closed. A wrong rate starts the 50 ms again;
    // a right one does not count, but the next window is compared with it.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        for (unsigned k = 0; k < cfg.on_ms - 1; k++) {
            cia_gate_step(&g, &cfg, 985, 1000);
        }
        CHECK(!cia_gate_step(&g, &cfg, 30000, 1000000u) && !g.open && g.skipped == 0, "49 ms, then a second at 30 kHz");
        for (unsigned k = 0; k < cfg.on_ms - 1; k++) {
            cia_gate_step(&g, &cfg, 985, 1000);
        }
        CHECK(!g.open && g.opens == 0, "49 ms more: still closed");
        cia_gate_step(&g, &cfg, 985, 1000);
        CHECK(g.open, "50 ms after the wrong rate: open");
        for (unsigned i = 0; i < 2; i++) {
            const uint32_t rate = i ? 1100 : 985;
            cia_gate_init(&g);
            for (unsigned k = 0; k < 30; k++) {
                cia_gate_step(&g, &cfg, 985, 1000);
            }
            cia_gate_step(&g, &cfg, rate * 20, 20000);
            CHECK(!g.open && g.skipped == 1 && g.rate == rate, "20 ms at %u per ms: not counted, rate %u", rate, g.rate);
            for (unsigned k = 0; k < cfg.on_ms - 30; k++) {
                cia_gate_step(&g, &cfg, 985, 1000);
            }
            CHECK(g.open == (i == 0), "30 ms, a long window at %u per ms, 20 ms: open %d", rate, g.open);
        }
    }

    // Power cycles: open and close again and again, counted.
    {
        cia_gate_t g;
        cia_gate_init(&g);
        phase = 0;
        for (unsigned k = 0; k < 20; k++) {
            run(&g, k & 1 ? 1022727 : 985248, 80000, 1000, 30);
            CHECK(g.open, "power cycle %u: open", k);
            run(&g, 0, 5000, 1000, 30);
            CHECK(!g.open, "power cycle %u: closed", k);
        }
        CHECK(g.opens == 20 && g.closes == 20, "power cycles: 20 opens and closes, got %u, %u", g.opens, g.closes);
    }

    // Rails that come up slowly: PHI2 ramps up from 0 to PAL over 30 ms
    // (as a VIC-II might while its clock starts): opens only 50 ms after the
    // rate is steady (within a window: 957 at 29 ms is already close enough).
    {
        cia_gate_t g;
        cia_gate_init(&g);
        uint32_t t = 0, at = 0;
        for (uint32_t ms = 1; ms <= 200 && !at; ms++) {
            const uint32_t rate = ms < 30 ? ms * 33 : 985;
            t += 1000;
            if (cia_gate_step(&g, &cfg, rate, 1000)) {
                at = t;
            }
        }
        CHECK(at >= 30000u + cfg.on_ms * 1000u - 2000u && at <= 30000u + cfg.on_ms * 1000u + 2000u,
              "ramp: opens 50 ms after the rate is steady, got %u us", at);
    }

    // ~RESET low, high or floating while PHI2 runs: the gate must open
    // before ~RESET rises. The supervisor keeps it low for 100 ms (#235). A
    // pass that does the whole reset takes longer than a cycle, so if each
    // one did, as they once did, the gate would stay closed until then.
    {
        static const struct {
            const char *name;
            reset_t how;
        } resets[] = {{"low", RESET_LOW},
                      {"high", RESET_HIGH},
                      {"floating with hum", RESET_HUM},
                      {"floating at random", RESET_RANDOM},
                      {"changing every cycle", RESET_TOGGLES}};
        static const double hz[] = {985248, 1000000, 1022727, 1083773};
        for (unsigned h = 0; h < sizeof(hz) / sizeof(hz[0]); h++) {
            for (unsigned r = 0; r < sizeof(resets) / sizeof(resets[0]); r++) {
                cia_gate_t g;
                cia_gate_init(&g);
                const uint32_t at = run_reset(&g, resets[r].how, hz[h], 440, 200, 100);
                CHECK(at >= cfg.on_ms && at <= cfg.on_ms + 3u, "~RESET %s, %.0f Hz: opens after 50 ms, got %u",
                      resets[r].name, hz[h], at);
            }
            cia_gate_t g;
            cia_gate_init(&g);
            CHECK(!run_reset(&g, RESET_LOW, hz[h], 440, 440, 1000) && g.rate < cfg.min_rate,
                  "the whole reset in every pass, %.0f Hz: stays closed, rate %u", hz[h], g.rate);
        }
    }

    printf("gate: %d checks, %d failed\n", checks, failures);
    return failures ? 1 : 0;
}
