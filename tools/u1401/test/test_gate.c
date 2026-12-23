// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of U1401's driver gate (firmware/u1401/gate.c, #258).

#include "gate.h"

#include <stdio.h>
#include <stdlib.h>

static int checks, failures;

#define CHECK(cond, ...)                         \
    do {                                         \
        checks++;                                \
        if (!(cond)) {                           \
            failures++;                          \
            printf("FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                 \
            printf("\n");                        \
        }                                        \
    } while (0)

static u1401_gate_config_t cfg;

// Feeds `n` windows of `edges`; returns the window (1-based) in which the
// gate first changed, 0 if it did not.
static unsigned feed(u1401_gate_t *g, unsigned n, uint32_t edges) {
    unsigned first = 0;
    for (unsigned i = 1; i <= n; i++) {
        if (u1401_gate_step(g, &cfg, edges) && !first) {
            first = i;
        }
    }
    return first;
}

static uint32_t rng = 1;
static uint32_t next(void) {
    rng ^= rng << 13;
    rng ^= rng >> 17;
    rng ^= rng << 5;
    return rng;
}

static void test_opens(const char *what, uint32_t edges) {
    u1401_gate_t g;
    u1401_gate_init(&g);
    CHECK(!g.open, "%s: starts closed", what);
    const unsigned at = feed(&g, 200, edges);
    CHECK(g.open && at == cfg.on_ms, "%s (%u per ms): opens after %u ms, got %u", what, edges, cfg.on_ms, at);
    CHECK(g.opens == 1 && g.closes == 0, "%s: one open", what);
    const unsigned off = feed(&g, 10, 0);
    CHECK(!g.open && off == cfg.off_ms, "%s: closes %u ms after ~CAS stops, got %u", what, cfg.off_ms, off);
}

int main(void) {
    cfg = u1401_gate_default_config();
    CHECK(cfg.on_ms == 50 && cfg.off_ms == 2, "defaults");

    // The board: two ~CAS per cycle.
    test_opens("PAL", 1970);
    test_opens("NTSC", 2045);
    test_opens("PAL at 110 %", 2167);
    // The bench exerciser: one per cycle.
    test_opens("bench", 985);
    test_opens("lower limit", cfg.min_edges);
    test_opens("upper limit", cfg.max_edges);

    // Never opens without a plausible rate.
    const uint32_t never[] = {0, 1, 100, cfg.min_edges - 1, cfg.max_edges + 1, 10000, 65535};
    for (unsigned i = 0; i < sizeof never / sizeof never[0]; i++) {
        u1401_gate_t g;
        u1401_gate_init(&g);
        CHECK(!feed(&g, 1000, never[i]) && !g.open, "%u per ms: stays closed", never[i]);
    }

    // Noise: random counts over the whole range never hold for 50 ms.
    {
        u1401_gate_t g;
        u1401_gate_init(&g);
        unsigned opened = 0;
        for (unsigned i = 0; i < 100000; i++) {
            u1401_gate_step(&g, &cfg, next() % 65536u);
            opened += g.open;
        }
        CHECK(!opened, "random counts: stays closed, open for %u ms", opened);
    }

    // A rate that drops out before 50 ms starts the count again.
    {
        u1401_gate_t g;
        u1401_gate_init(&g);
        feed(&g, cfg.on_ms - 1, 1970);
        feed(&g, 1, 0);
        CHECK(!g.open, "49 ms, then a gap: closed");
        const unsigned at = feed(&g, 100, 1970);
        CHECK(g.open && at == cfg.on_ms, "then opens 50 ms later, got %u", at);
        // One bad window does not close it (off_ms 2).
        feed(&g, 1, 0);
        CHECK(g.open, "one window without ~CAS: stays open");
        feed(&g, 1, 1970);
        feed(&g, 1, 0);
        CHECK(g.open, "bad windows not in a row: stays open");
        feed(&g, 1, 0);
        CHECK(!g.open && g.closes == 1, "two in a row: closed");
        // A rate out of range (a broken clock) closes it like a stop.
        feed(&g, 100, 1970);
        CHECK(g.open && g.opens == 2, "reopens");
        feed(&g, 2, 5000);
        CHECK(!g.open && g.closes == 2, "too many edges: closed");
    }

    // Power cycles: the rails come and go many times.
    {
        u1401_gate_t g;
        u1401_gate_init(&g);
        for (unsigned i = 0; i < 100; i++) {
            feed(&g, 500, 1970);
            feed(&g, 500, 0);
        }
        CHECK(g.opens == 100 && g.closes == 100 && !g.open, "100 power cycles: %u opens, %u closes", g.opens,
              g.closes);
        CHECK(g.last_edges == 0, "last count kept");
    }

    // Saturating counters.
    {
        u1401_gate_t g;
        u1401_gate_init(&g);
        g.bad = UINT32_MAX;
        u1401_gate_step(&g, &cfg, 0);
        CHECK(g.bad == UINT32_MAX, "bad saturates");
    }

    // Measured windows: scaled to 1 ms, and skipped once the 16-bit
    // counter may have wrapped (65536 edges, 25 ms at the upper limit).
    {
        uint32_t per = 0;
        CHECK(u1401_gate_window(1970, 1000, &per) && per == 1970, "1 ms: as counted, %u", per);
        CHECK(u1401_gate_window(3940, 2000, &per) && per == 1970, "2 ms: scaled, %u", per);
        CHECK(u1401_gate_window(39400, U1401_GATE_MAX_WINDOW_US, &per) && per == 1970, "20 ms: scaled, %u", per);
        per = 12345;
        CHECK(!u1401_gate_window(1970, U1401_GATE_MAX_WINDOW_US + 1, &per) && per == 12345, "longer: skipped");
        CHECK((uint64_t)U1401_GATE_MAX_EDGES * U1401_GATE_MAX_WINDOW_US / 1000u < 65536u,
              "no wrap within the longest window at the upper limit");
        // A stall in the middle of an open gate: the skipped window neither
        // closes it nor restarts the count. A wrapped count (here 30 ms of
        // 2167 per ms, mod 65536) would have looked like 2 per ms and closed it
        // after two such windows.
        u1401_gate_t g;
        u1401_gate_init(&g);
        feed(&g, 100, 2167);
        const uint32_t wrapped = (30u * 2167u) & 0xFFFFu;
        unsigned stepped = 0;
        for (unsigned i = 0; i < 3; i++) {
            if (u1401_gate_window(wrapped, 30000, &per)) {
                u1401_gate_step(&g, &cfg, per);
                stepped++;
            }
        }
        CHECK(g.open && !stepped && g.good == 100, "three stalls of 30 ms: still open, %u windows in a row", g.good);
    }

    printf("gate: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
