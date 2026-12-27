// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301 mode of the exerciser: the tests. See u301.h. Plain C on top of the
// u301_hw_*() functions, so that tools/bench/sim runs it too.

#include "u301.h"

#include <string.h>

// The "Exerciser header" of #271 (the iCE40 test board). Where the
// bench already had a GPIO for a signal (c64bus_pins.h), it is the same.
const uint8_t u301_in_gpio[U301_N_INPUTS] = {
    [U301_N_CAS] = 47,    [U301_N_LORAM] = 3, [U301_N_HIRAM] = 2, [U301_N_CHAREN] = 4, [U301_N_VA14] = 33,
    [U301_A15] = 23,      [U301_A14] = 22,    [U301_A13] = 21,    [U301_A12] = 20,     [U301_BA] = 5,
    [U301_AEC] = 35,      [U301_R_W] = 29,    [U301_N_EXROM] = 0, [U301_N_GAME] = 1,   [U301_VA5] = 31,
    [U301_VA4] = 30,      [U301_A8] = 16,     [U301_A9] = 17,     [U301_A10] = 18,     [U301_A11] = 19,
    [U301_N_DMA] = 6,
};

const uint8_t u301_out_gpio[U301_N_OUTPUTS] = {
    [U301_O_N_CASRAM] = 24,  [U301_O_N_BASIC] = 25, [U301_O_N_KERNAL] = 26, [U301_O_N_CHAROM] = 27,
    [U301_O_GR_W] = 32,      [U301_O_N_ROML] = 11,  [U301_O_N_ROMH] = 12,   [U301_O_N_VIC] = 10,
    [U301_O_N_SID] = 15,     [U301_O_N_CIA1] = 8,   [U301_O_N_CIA2] = 9,    [U301_O_N_IO1] = 13,
    [U301_O_N_IO2] = 14,     [U301_O_N_COLORAM] = 28, [U301_O_N_AEC] = 38,  [U301_O_CAEC] = 36,
    [U301_O_RDY] = 37,       [U301_O_AEC_N_OE] = 39, [U301_O_N_BUF_OE] = 40,
};

int32_t u301_cal_clocks;

// u301_gpio_of() in three steps of 7 vector bits.
static uint64_t gpio_part[3][128];
static bool ready;

static void init(void) {
    if (ready) {
        return;
    }
    u301_ref_init();
    for (unsigned part = 0; part < 3; part++) {
        for (unsigned x = 0; x < 128; x++) {
            uint64_t g = 0;
            for (unsigned b = 0; b < 7; b++) {
                if (x & (1u << b)) {
                    g |= 1ull << u301_in_gpio[part * 7 + b];
                }
            }
            gpio_part[part][x] = g;
        }
    }
    ready = true;
}

uint64_t u301_gpio_of(uint32_t v) {
    init();
    return gpio_part[0][v & 127u] | gpio_part[1][(v >> 7) & 127u] | gpio_part[2][(v >> 14) & 127u];
}

uint32_t u301_outputs_of(uint64_t gpio) {
    uint32_t o = 0;
    for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
        o |= (uint32_t)((gpio >> u301_out_gpio[k]) & 1u) << k;
    }
    return o;
}

static bool enable_of(uint64_t gpio) {
    return (gpio >> U301_GPIO_ENABLE) & 1u;
}

int32_t u301_tenths_ns(int32_t clocks) {
    return (int32_t)((int64_t)clocks * 10000000000ll / (int64_t)u301_hw_sys_hz());
}

static uint32_t clocks_of_ns(uint32_t ns) {
    const uint32_t c = (uint32_t)(((uint64_t)ns * u301_hw_sys_hz() + 999999999u) / 1000000000u);
    return c ? c : 1u;
}

void u301_logic(uint32_t first, uint32_t count, uint32_t settle_ns, u301_logic_t *r) {
    init();
    memset(r, 0, sizeof(*r));
    r->first = first & (U301_VECTORS - 1u);
    r->count = count ? count : U301_VECTORS;
    r->enable = enable_of(u301_hw_get());
    for (uint32_t n = 0; n < r->count; n++) {
        const uint32_t v = (r->first + n) & (U301_VECTORS - 1u);
        u301_hw_put(u301_gpio_of(v));
        u301_hw_wait_ns(settle_ns);
        const uint64_t g = u301_hw_get();
        const bool en = enable_of(g);
        r->enable_changed += en != r->enable;
        const uint32_t got = u301_outputs_of(g), exp = u301_ref(v, en);
        const uint32_t diff = got ^ exp;
        r->vectors++;
        if (diff) {
            r->errors++;
            for (unsigned k = 0; k < U301_N_OUTPUTS; k++) {
                r->err[k] += (diff >> k) & 1u;
            }
            if (r->n_fail < U301_MAX_FAILS) {
                r->fail[r->n_fail].v = v;
                r->fail[r->n_fail].got = got;
                r->fail[r->n_fail].exp = exp;
                r->n_fail++;
            }
        }
    }
}

void u301_heartbeat(uint32_t edges, uint32_t settle_ns, u301_heartbeat_t *r) {
    init();
    memset(r, 0, sizeof(*r));
    const uint64_t low = u301_gpio_of(0), high = u301_gpio_of(1u << U301_N_CAS);
    u301_hw_put(high);
    u301_hw_wait_ns(settle_ns);
    bool hb = (u301_hw_get() >> U301_GPIO_HEARTBEAT) & 1u;
    uint32_t last = 0;
    for (uint32_t e = 1; e <= edges; e++) {
        u301_hw_put(low);
        u301_hw_wait_ns(settle_ns);
        u301_hw_put(high);  // rising edge e
        u301_hw_wait_ns(settle_ns);
        const bool now = (u301_hw_get() >> U301_GPIO_HEARTBEAT) & 1u;
        if (now != hb) {
            hb = now;
            r->changes++;
            if (r->changes > 1) {
                const uint32_t interval = e - last;
                if (interval == U301_HB_EDGES) {
                    r->good++;
                } else {
                    r->bad++;
                }
                if (r->changes == 2 || interval < r->min) {
                    r->min = interval;
                }
                if (interval > r->max) {
                    r->max = interval;
                }
            }
            last = e;
        }
        r->edges = e;
    }
}

// Vector bits other than `input`, spread out around it.
static uint32_t with_input(uint32_t other, unsigned input) {
    const uint32_t low = other & ((1u << input) - 1u);
    return low | ((other & ~((1u << input) - 1u)) << 1);
}

static uint32_t xorshift(uint32_t *s) {
    uint32_t x = *s;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return *s = x;
}

static uint32_t u301_glitches(const u301_tout_t *t) {
    return t->glitch_low + t->glitch_high + t->glitch_steps;
}

// The output changed first at sample `from` and last at sample `to`.
static void glitch(const u301_timing_t *r, u301_tout_t *t, int32_t from, int32_t to) {
    const int32_t end = to + 2 - r->cal;
    if (!u301_glitches(t) || end > t->glitch_end) {
        t->glitch_end = end;
    }
    if ((uint32_t)(to - from) > t->glitch_len) {
        t->glitch_len = (uint32_t)(to - from);
    }
}

// The samples of one output after an edge from level a to level b.
static void analyse(u301_timing_t *r, unsigned o, const uint64_t *s, uint32_t window, unsigned shift, unsigned a,
                    unsigned b) {
    u301_tout_t *t = &r->o[o];
    if (a == b) {
        int32_t from = -1, to = -1;
        for (uint32_t j = 0; j < window; j++) {
            if (((s[j] >> shift) & 1u) != a) {
                from = from < 0 ? (int32_t)j : from;
                to = (int32_t)j + 1;
            }
        }
        if (from < 0) {
            return;
        }
        if (o == U301_O_N_CASRAM && a) {
            r->casram_low++;
        }
        if (to == (int32_t)window) {
            t->late++;  // it did not come back
            return;
        }
        glitch(r, t, from, to);
        if (a) {
            t->glitch_low++;
        } else {
            t->glitch_high++;
        }
        return;
    }
    int32_t last_wrong = -1;
    for (uint32_t j = 0; j < window; j++) {
        if (((s[j] >> shift) & 1u) != b) {
            last_wrong = (int32_t)j;
        }
    }
    if (last_wrong == (int32_t)window - 1) {
        t->late++;
        return;
    }
    if (last_wrong < 0) {
        t->early++;  // at the new level from the first sample on: at most this delay
    }
    for (int32_t j = 0; j < last_wrong; j++) {
        if (((s[j] >> shift) & 1u) == b) {
            glitch(r, t, j, last_wrong + 1);  // showed the new level, and then the old one again
            t->glitch_steps++;
            break;
        }
    }
    const int32_t d = last_wrong + 1 + 2 - r->cal;  // sample j is taken at clock j + 2
    if (!t->n[b] || d < t->min[b]) {
        t->min[b] = d;
    }
    if (!t->n[b] || d > t->max[b]) {
        t->max[b] = d;
    }
    t->n[b]++;
}

void u301_timing(unsigned input, uint32_t count, uint32_t seed, uint32_t window, uint32_t settle_ns,
                 u301_timing_t *r) {
    init();
    memset(r, 0, sizeof(*r));
    if (input >= U301_N_INPUTS) {
        return;
    }
    window = (window + 3u) & ~3u;
    if (window < 4u) {
        window = 4u;
    }
    if (window > U301_MAX_WINDOW) {
        window = U301_MAX_WINDOW;
    }
    r->input = input;
    r->window = window;
    r->cal = u301_cal_clocks;
    const uint32_t settle = clocks_of_ns(settle_ns);
    const unsigned gpio = u301_in_gpio[input];
    const uint32_t bases = count ? count : (U301_VECTORS >> 1);
    r->bases = bases;
    r->enable = enable_of(u301_hw_get());
    r->synced = u301_hw_sync();
    if (!r->synced) {
        return;
    }
    uint32_t rng = seed ? seed : 1u;
    u301_hw_edge_begin(gpio);
    for (uint32_t n = 0; n < bases; n++) {
        const uint32_t other = count ? (xorshift(&rng) & ((U301_VECTORS >> 1) - 1u)) : n;
        const uint32_t v0 = with_input(other, input);
        const bool en = enable_of(u301_hw_get());
        r->enable_changed += en != r->enable;
        for (unsigned e = 0; e < 2; e++) {
            const unsigned level = 1u - e;  // rising, then falling
            const uint32_t va = v0 | ((uint32_t)(level ^ 1u) << input);
            const uint32_t vb = v0 | ((uint32_t)level << input);
            const uint32_t ea = u301_ref(va, en), eb = u301_ref(vb, en);
            u301_hw_put(u301_gpio_of(va));
            uint64_t s[U301_MAX_WINDOW];
            for (uint32_t k = 0; k < window; k += 4) {
                u301_hw_edge(level, settle, (int32_t)k, &s[k]);
                r->trials++;
            }
            for (unsigned o = 0; o < U301_N_OUTPUTS; o++) {
                analyse(r, o, s, window, u301_out_gpio[o], (ea >> o) & 1u, (eb >> o) & 1u);
            }
            r->edges++;
        }
    }
    u301_hw_edge_end();
}

bool u301_cal(uint32_t reps, uint32_t *min, uint32_t *max, bool *at_most) {
    init();
    const uint32_t settle = clocks_of_ns(100);
    bool ok = true;
    *min = ~0u;
    *max = 0;
    *at_most = false;
    if (!u301_hw_sync()) {
        return false;
    }
    // From before the edge if the samplers can: u301_timing()'s first sample
    // is at clock 2, and the edge may come through the wire sooner.
    const int32_t first = u301_hw_first_k();
    u301_hw_edge_begin(U301_GPIO_CAL_OUT);
    for (uint32_t rep = 0; rep < reps && ok; rep++) {
        for (unsigned e = 0; e < 2; e++) {
            const unsigned level = 1u - e;
            uint64_t s[16];
            for (uint32_t k = 0; k < 16; k += 4) {
                u301_hw_edge(level, settle, first + (int32_t)k, &s[k]);
            }
            uint32_t d = 0;
            while (d < 16 && ((s[d] >> U301_GPIO_CAL_IN) & 1u) != level) {
                d++;
            }
            // A wire: from the first sample that shows the edge on, all do.
            bool steady = d < 16 && first + (int32_t)d + 2 >= 0;  // not before the edge
            for (uint32_t j = d; j < 16 && steady; j++) {
                steady = ((s[j] >> U301_GPIO_CAL_IN) & 1u) == level;
            }
            if (!steady) {
                ok = false;
                break;
            }
            *at_most |= d == 0;
            d = (uint32_t)(first + (int32_t)d + 2);
            if (d < *min) {
                *min = d;
            }
            if (d > *max) {
                *max = d;
            }
        }
    }
    u301_hw_edge_end();
    if (ok) {
        u301_cal_clocks = (int32_t)*min;
    }
    return ok;
}
