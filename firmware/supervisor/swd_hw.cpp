// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See swd_hw.h.

#include "swd_hw.h"

#include <Arduino.h>
#include <hardware/gpio.h>
#include <initializer_list>

#include "hw.h"
#include "pins.h"

typedef struct {
    uint clk, dio;
    bool on;
} line_t;

static line_t lines[FW_UNITS] = {{SV_PIN_SWCLK_U1401, SV_PIN_SWDIO_U1401, false},
                                 {SV_PIN_SWCLK_CIA1, SV_PIN_SWDIO_CIA1, false},
                                 {SV_PIN_SWCLK_CIA2, SV_PIN_SWDIO_CIA2, false}};

// Half a clock: with the code around it below 1 MHz, which the series
// resistors and the traces allow easily.
static inline void half() {
    delayMicroseconds(1);
}

static void pin_write(void *ctx, uint32_t bits, unsigned n) {
    const line_t *l = (const line_t *)ctx;
    for (unsigned i = 0; i < n; i++) {
        gpio_put(l->dio, bits >> i & 1u);
        half();
        gpio_put(l->clk, true);  // the target samples here
        half();
        gpio_put(l->clk, false);
    }
}

static uint32_t pin_read(void *ctx, unsigned n) {
    const line_t *l = (const line_t *)ctx;
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        half();
        v |= (uint32_t)gpio_get(l->dio) << i;
        gpio_put(l->clk, true);  // the target changes SWDIO after this edge
        half();
        gpio_put(l->clk, false);
    }
    return v;
}

// The first drive(true) of a write takes the pins; the last drive(false)
// comes from c64swd_release(), after which release() gives them back.
static void pin_drive(void *ctx, bool on) {
    line_t *l = (line_t *)ctx;
    if (!l->on) {
        if (!on) {
            return;
        }
        l->on = true;
        for (const uint pin : {l->clk, l->dio}) {
            gpio_init(pin);  // an input, low once it is an output
            gpio_disable_pulls(pin);
        }
        gpio_pull_up(l->dio);  // as the target's: a missing target reads ones
        gpio_set_dir(l->clk, GPIO_OUT);
    }
    gpio_set_dir(l->dio, on);
}

static void pin_release(void *ctx) {
    line_t *l = (line_t *)ctx;
    for (const uint pin : {l->clk, l->dio}) {
        gpio_set_dir(pin, GPIO_IN);
        gpio_disable_pulls(pin);
        gpio_set_input_enabled(pin, false);
        gpio_deinit(pin);
    }
    l->on = false;
}

static uint32_t pin_millis(void *) {
    hw_watchdog_feed();
    return millis();
}

void swd_hw_pins(c64swd_pins_t pins[FW_UNITS]) {
    for (unsigned i = 0; i < FW_UNITS; i++) {
        pins[i] = {&lines[i], pin_write, pin_read, pin_drive, pin_millis, pin_release};
    }
}
