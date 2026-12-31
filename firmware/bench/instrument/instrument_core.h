// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The arithmetic of the bench instrument (#254), in plain C without the
// Pico SDK, so that tools/instrument/test runs it on the host: the counter's
// 16-bit accumulation, frequencies and ratios in fixed point, the settings
// of the test output, the sampler's transitions and the recorder's trigger.

#ifndef INSTRUMENT_CORE_H
#define INSTRUMENT_CORE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// A 16-bit hardware counter read often enough (less than 65536 counts
// between reads), extended to 64 bits.
typedef struct {
    uint16_t last;
    uint64_t total;
} inst_counter_t;

void inst_counter_start(inst_counter_t *c, uint16_t raw);

// Inline, so that it runs from RAM inside the counter's gate loop.
static inline void inst_counter_update(inst_counter_t *c, uint16_t raw) {
    c->total += (uint16_t)(raw - c->last);
    c->last = raw;
}

// `count` edges in `gate_us` microseconds, in millihertz (0 if gate_us is 0).
uint64_t inst_hz_milli(uint64_t count, uint64_t gate_us);

// a / b as an integer part and nine decimals (false if b is 0), for b below
// 1.8e10: more than any count of the counter.
bool inst_ratio(uint64_t a, uint64_t b, uint64_t *whole, uint32_t *nano);

// PWM settings for a square wave near `want_hz` from `clk_hz`: an integer
// divider 1 to 255 and a wrap value; the duty is half. Returns the frequency
// it gives in millihertz, 0 if want_hz is out of range (above clk_hz / 2 or
// below what divider 255 and wrap 65535 give).
uint64_t inst_pwm_settings(uint32_t clk_hz, uint32_t want_hz, uint32_t *div, uint32_t *wrap);

// Sample `i` of a capture of `width` bits (8 or 16) per sample, packed
// first sample lowest, as the PIO's right shift leaves them.
static inline uint32_t inst_sample(const uint32_t *words, unsigned width, size_t i) {
    if (width == 16) {
        return (words[i >> 1] >> ((i & 1u) * 16u)) & 0xFFFFu;
    }
    return (words[i >> 2] >> ((i & 3u) * 8u)) & 0xFFu;
}

// Calls `emit(ctx, i, value)` for every sample i > 0 whose value, masked by
// `mask`, differs from the sample before, up to `max` times. Returns the
// number of transitions found (which may be more than max).
typedef void (*inst_emit_fn)(void *ctx, size_t index, uint32_t value);
size_t inst_transitions(const uint32_t *words, unsigned width, size_t samples, uint32_t mask,
                        inst_emit_fn emit, void *ctx, size_t max);

// The recorder's level trigger: true when `cur` crosses `level` from `prev`
// in the given direction (rising: prev below level, cur at or above it).
static inline bool inst_level_crossed(uint16_t prev, uint16_t cur, uint16_t level, bool rising) {
    return rising ? (prev < level && cur >= level) : (prev >= level && cur < level);
}

// The recorder's trigger, one step per frame. `value` is the trigger
// channel's code for `rise` and `fall` (level: the trigger level), or the
// sampler input's level 0 or 1 for `gpio_rise` and `gpio_fall` (level: 1).
// The value before is kept in every frame, also in the part before the
// trigger, so that an edge there does not show up at the first frame where a
// trigger may fire. Returns true when `armed` and the value crosses `level`
// in the given direction since the frame before.
typedef struct {
    bool have_prev;
    uint16_t prev;
} inst_trigger_t;

static inline bool inst_trigger_step(inst_trigger_t *t, uint16_t value, uint16_t level, bool rising, bool armed) {
    const bool hit = armed && t->have_prev && inst_level_crossed(t->prev, value, level, rising);
    t->prev = value;
    t->have_prev = true;
    return hit;
}

// The ADC divider for `rate_hz` conversions per second from the 48 MHz ADC
// clock: a conversion every 1 + div clocks, at least 96 (500 kS/s), div up
// to 65535 + 255/256. Returns the rate it gives in millihertz and div as 8.8
// fixed point; 0 if the rate is 0, above 500 kS/s or below 48 MHz / 65536.
uint64_t inst_adc_divider(uint32_t rate_hz, uint32_t *div_8_8);

#ifdef __cplusplus
}
#endif

#endif
