// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors

#include "instrument_core.h"

void inst_counter_start(inst_counter_t *c, uint16_t raw) {
    c->last = raw;
    c->total = 0;
}

void inst_counter_update(inst_counter_t *c, uint16_t raw) {
    c->total += (uint16_t)(raw - c->last);
    c->last = raw;
}

uint64_t inst_hz_milli(uint64_t count, uint64_t gate_us) {
    if (!gate_us) {
        return 0;
    }
    // count * 1e9 overflows above 1.8e10 counts: 10 s at 1.8 GHz, far above
    // anything the counter takes.
    return (count * 1000000000ull + gate_us / 2) / gate_us;
}

bool inst_ratio(uint64_t a, uint64_t b, uint64_t *whole, uint32_t *nano) {
    if (!b) {
        return false;
    }
    *whole = a / b;
    const uint64_t rem = a % b;
    // rem < b < 1.8e10, so rem * 1e9 fits in 64 bits.
    *nano = (uint32_t)((rem * 1000000000ull + b / 2) / b);
    if (*nano >= 1000000000u) {
        *nano -= 1000000000u;
        *whole += 1;
    }
    return true;
}

uint64_t inst_pwm_settings(uint32_t clk_hz, uint32_t want_hz, uint32_t *div, uint32_t *wrap) {
    if (!want_hz || want_hz > clk_hz / 2) {
        return 0;
    }
    for (uint32_t d = 1; d <= 255; d++) {
        // period in counts, rounded
        const uint64_t period = ((uint64_t)clk_hz + (uint64_t)want_hz * d / 2) / ((uint64_t)want_hz * d);
        if (period >= 2 && period <= 65536) {
            *div = d;
            *wrap = (uint32_t)period - 1;
            return ((uint64_t)clk_hz * 1000ull + (d * period) / 2) / (d * period);
        }
    }
    return 0;
}

uint64_t inst_adc_divider(uint32_t rate_hz, uint32_t *div_8_8) {
    const uint64_t clk = 48000000ull;
    if (!rate_hz || rate_hz > 500000u) {
        return 0;
    }
    // A conversion takes (1 + div) ADC clocks, at least 96.
    uint64_t d = (clk * 256u + rate_hz / 2) / rate_hz;  // (1 + div) in 8.8
    if (d < 96u * 256u) {
        d = 96u * 256u;
    }
    d -= 256u;
    if (d > 0xFFFFFFull) {
        return 0;
    }
    *div_8_8 = (uint32_t)d;
    return (clk * 1000ull * 256u + (d + 256u) / 2) / (d + 256u);
}

size_t inst_transitions(const uint32_t *words, unsigned width, size_t samples, uint32_t mask,
                        inst_emit_fn emit, void *ctx, size_t max) {
    if (!samples) {
        return 0;
    }
    size_t found = 0;
    uint32_t prev = inst_sample(words, width, 0) & mask;
    for (size_t i = 1; i < samples; i++) {
        const uint32_t v = inst_sample(words, width, i) & mask;
        if (v != prev) {
            if (found < max && emit) {
                emit(ctx, i, v);
            }
            found++;
            prev = v;
        }
    }
    return found;
}
