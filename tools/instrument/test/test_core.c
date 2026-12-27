// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the bench instrument's arithmetic
// (firmware/bench/instrument/instrument_core.c, #254).

#include "instrument_core.h"

#include <stdio.h>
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

typedef struct {
    size_t n;
    size_t index[64];
    uint32_t value[64];
} rec_t;

static void rec_emit(void *ctx, size_t index, uint32_t value) {
    rec_t *r = ctx;
    if (r->n < 64) {
        r->index[r->n] = index;
        r->value[r->n] = value;
    }
    r->n++;
}

static void test_counter(void) {
    inst_counter_t c;
    inst_counter_start(&c, 65000);
    inst_counter_update(&c, 65500);
    inst_counter_update(&c, 100);  // wrapped
    CHECK(c.total == 500 + 136, "wrap: %llu", (unsigned long long)c.total);
    // 17.734475 MHz for 1 s, read every 3000 edges.
    inst_counter_start(&c, 0);
    uint32_t raw = 0;
    uint64_t left = 17734475;
    while (left) {
        const uint32_t step = left > 3000 ? 3000 : (uint32_t)left;
        raw += step;
        left -= step;
        inst_counter_update(&c, (uint16_t)raw);
    }
    CHECK(c.total == 17734475, "colour clock in 1 s: %llu", (unsigned long long)c.total);
}

static void test_hz(void) {
    CHECK(inst_hz_milli(985249, 1000000) == 985249000ull, "PHI0 1 s");
    CHECK(inst_hz_milli(98525, 100000) == 985250000ull, "PHI0 0.1 s");
    CHECK(inst_hz_milli(177344750, 10000000) == 17734475000ull, "colour clock 10 s");
    CHECK(inst_hz_milli(1000, 999999) == 1000001ull, "rounding: %llu",
          (unsigned long long)inst_hz_milli(1000, 999999));
    CHECK(inst_hz_milli(5, 0) == 0, "no gate");
}

static void test_ratio(void) {
    uint64_t w;
    uint32_t n;
    // PAL: PHI0 is the colour clock / 18; 985249 is PHI0 rounded to 1 Hz.
    CHECK(inst_ratio(17734475, 985249, &w, &n) && w == 17 && n == 999992895u, "colour / PHI0: %llu.%09u",
          (unsigned long long)w, n);
    CHECK(inst_ratio(4, 9, &w, &n) && w == 0 && n == 444444444u, "4/9");
    CHECK(inst_ratio(2, 3, &w, &n) && w == 0 && n == 666666667u, "2/3 rounds");
    CHECK(inst_ratio(1999999999ull, 2000000000ull, &w, &n) && w == 1 && n == 0, "rounds up to 1");
    CHECK(inst_ratio(177344750ull, 9852486ull, &w, &n) && w == 18 && n < 300u, "10 s gate: %llu.%09u",
          (unsigned long long)w, n);
    CHECK(!inst_ratio(1, 0, &w, &n), "b = 0");
}

static void test_pwm(void) {
    uint32_t d, wrap;
    uint64_t f = inst_pwm_settings(300000000u, 1000000u, &d, &wrap);
    CHECK(f == 1000000000ull && d == 1 && wrap == 299, "1 MHz at 300 MHz: %llu d=%u wrap=%u",
          (unsigned long long)f, d, wrap);
    f = inst_pwm_settings(300000000u, 1000u, &d, &wrap);
    CHECK(f == 1000000ull && d * (wrap + 1) == 300000u && wrap <= 65535, "1 kHz: d=%u wrap=%u", d, wrap);
    f = inst_pwm_settings(300000000u, 985249u, &d, &wrap);
    CHECK(f > 984000000ull && f < 987000000ull, "near PHI0: %llu", (unsigned long long)f);
    CHECK(inst_pwm_settings(300000000u, 150000000u, &d, &wrap) == 150000000000ull, "clk/2");
    CHECK(!inst_pwm_settings(300000000u, 150000001u, &d, &wrap), "above clk/2");
    CHECK(!inst_pwm_settings(300000000u, 10u, &d, &wrap), "too slow");
    CHECK(!inst_pwm_settings(300000000u, 0, &d, &wrap), "0 Hz");
}

static void test_adc(void) {
    uint32_t d;
    CHECK(inst_adc_divider(500000, &d) == 500000000ull && d == 95u * 256u, "500 kS/s");
    CHECK(inst_adc_divider(48000, &d) == 48000000ull && d == 999u * 256u, "48 kS/s");
    const uint64_t r = inst_adc_divider(300000, &d);
    CHECK(r == 300000000ull && d == 159u * 256u, "300 kS/s: %llu %u", (unsigned long long)r, d);
    CHECK(inst_adc_divider(1000, &d) == 1000000ull, "1 kS/s");
    CHECK(inst_adc_divider(733, &d) == 733000ull || (inst_adc_divider(733, &d) > 732990ull && inst_adc_divider(733, &d) < 733010ull), "fraction");
    CHECK(!inst_adc_divider(500001, &d), "above 500 kS/s");
    CHECK(!inst_adc_divider(0, &d), "0");
    CHECK(!inst_adc_divider(700, &d), "below 48 MHz / 65536");
}

static void test_transitions(void) {
    uint32_t w16[4] = {0x00010000u, 0x00010001u, 0x00030003u, 0x00020003u};  // samples 0 1 1 1 3 3 3 2
    CHECK(inst_sample(w16, 16, 0) == 0 && inst_sample(w16, 16, 1) == 1 && inst_sample(w16, 16, 7) == 2,
          "16-bit order: first sample lowest");
    rec_t r = {0};
    size_t n = inst_transitions(w16, 16, 8, 0xFFFF, rec_emit, &r, 100);
    CHECK(n == 3 && r.index[0] == 1 && r.value[0] == 1 && r.index[1] == 4 && r.value[1] == 3 && r.index[2] == 7 &&
              r.value[2] == 2,
          "16-bit transitions: n=%zu", n);
    memset(&r, 0, sizeof r);
    n = inst_transitions(w16, 16, 8, 0x2, rec_emit, &r, 100);
    CHECK(n == 1 && r.index[0] == 4 && r.value[0] == 2, "masked to input 1");
    memset(&r, 0, sizeof r);
    n = inst_transitions(w16, 16, 8, 0xFFFF, rec_emit, &r, 2);
    CHECK(n == 3 && r.n == 2, "max: found 3, sent 2");
    uint32_t w8[2] = {0x80800000u, 0x00000080u};  // samples 00 00 80 80 80 00 00 00
    memset(&r, 0, sizeof r);
    n = inst_transitions(w8, 8, 8, 0xFF, rec_emit, &r, 100);
    CHECK(n == 2 && r.index[0] == 2 && r.value[0] == 0x80 && r.index[1] == 5 && r.value[1] == 0, "8-bit");
    CHECK(inst_transitions(w8, 8, 0, 0xFF, rec_emit, &r, 100) == 0, "no samples");
}

static void test_level(void) {
    CHECK(inst_level_crossed(100, 2048, 2048, true), "rise at level");
    CHECK(!inst_level_crossed(2048, 3000, 2048, true), "already above");
    CHECK(inst_level_crossed(2048, 2047, 2048, false), "fall");
    CHECK(!inst_level_crossed(100, 200, 2048, false), "below, no fall");
}

// The recorder's trigger as run_rec() steps it: one value per frame, armed
// from frame `pre` on. Returns the trigger frame, or -1.
static int trigger_frame(const uint16_t *v, int frames, int pre, uint16_t level, bool rising) {
    inst_trigger_t t = {false, 0};
    for (int f = 0; f < frames; f++) {
        if (inst_trigger_step(&t, v[f], level, rising, f >= pre)) {
            return f;
        }
    }
    return -1;
}

static void test_trigger(void) {
    // A pin that rises at frame 3 (before pre = 5), falls at 7, rises at 9:
    // the trigger is the rise at 9, not frame 5 (the rise at 3 seen late).
    const uint16_t pin[12] = {0, 0, 0, 1, 1, 1, 1, 0, 0, 1, 1, 1};
    CHECK(trigger_frame(pin, 12, 5, 1, true) == 9, "pin rise in the part before the trigger is not the trigger");
    CHECK(trigger_frame(pin, 12, 5, 1, false) == 7, "pin fall after pre");
    // An edge between frames pre - 1 and pre fires at pre.
    const uint16_t at_pre[8] = {0, 0, 0, 0, 0, 1, 1, 1};
    CHECK(trigger_frame(at_pre, 8, 5, 1, true) == 5, "edge right at pre");
    // Level trigger: a rail above the level from the start never fires; one
    // that crosses during pre and again after it fires at the second.
    const uint16_t high[6] = {3000, 3000, 3000, 3000, 3000, 3000};
    CHECK(trigger_frame(high, 6, 2, 2048, true) == -1, "already above the level");
    const uint16_t twice[8] = {100, 3000, 3000, 100, 100, 2500, 2600, 2700};
    CHECK(trigger_frame(twice, 8, 3, 2048, true) == 5, "level crossing after pre");
    CHECK(trigger_frame(twice, 8, 0, 2048, true) == 1, "level crossing with no pre");
}

int main(void) {
    test_counter();
    test_hz();
    test_ratio();
    test_pwm();
    test_adc();
    test_transitions();
    test_level();
    test_trigger();
    printf("instrument core: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
