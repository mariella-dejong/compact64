// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301 mode of the exerciser: the hardware side of u301.h. The inputs of
// U301 are SIO outputs; for a timing trial the input under test goes to
// PIO2 (u301_edge, u301.pio), which the bus engine does not use. Every other
// pin is an input without pulls: the iCE40 drives its outputs, and the
// configuration board drives PLA_ENABLE.

#include "hardware/clocks.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/structs/sio.h"
#include "pico/stdlib.h"
#include "u301.h"
#include "u301.pio.h"

#define EDGE_PIO pio2
#define EDGE_SM 0u

static uint64_t in_mask;
static int edge_offset = -1;
static unsigned edge_gpio;

uint32_t u301_hw_sys_hz(void) {
    return clock_get_hz(clk_sys);
}

void u301_hw_wait_ns(uint32_t ns) {
    busy_wait_at_least_cycles((uint32_t)(((uint64_t)ns * u301_hw_sys_hz() + 999999999u) / 1000000000u));
}

void u301_hw_enter(void) {
    in_mask = 0;
    for (unsigned i = 0; i < U301_N_INPUTS; i++) {
        in_mask |= 1ull << u301_in_gpio[i];
    }
    for (uint g = 0; g < 48; g++) {
        gpio_init(g);  // SIO, input, output value low
        gpio_disable_pulls(g);
        gpio_set_input_enabled(g, true);
        gpio_set_slew_rate(g, GPIO_SLEW_RATE_FAST);
        gpio_set_drive_strength(g, GPIO_DRIVE_STRENGTH_8MA);
    }
    // Idle: ~CAS high, the rest low (a VIC-II cycle with nothing selected
    // but RAM on the board; here only levels).
    u301_hw_put(u301_gpio_of(1u << U301_N_CAS));
    gpio_set_dir_masked64(in_mask, in_mask);
    if (edge_offset < 0) {
        edge_offset = pio_add_program(EDGE_PIO, &u301_edge_program);
        pio_sm_claim(EDGE_PIO, EDGE_SM);
    }
}

void u301_hw_leave(void) {
    pio_sm_set_enabled(EDGE_PIO, EDGE_SM, false);
    for (uint g = 0; g < 48; g++) {
        gpio_init(g);
        gpio_disable_pulls(g);
    }
}

void u301_hw_put(uint64_t gpio) {
    const uint32_t lo = (uint32_t)in_mask, hi = (uint32_t)(in_mask >> 32);
    sio_hw->gpio_togl = (sio_hw->gpio_out ^ (uint32_t)gpio) & lo;
    sio_hw->gpio_hi_togl = (sio_hw->gpio_hi_out ^ (uint32_t)(gpio >> 32)) & hi;
}

uint64_t u301_hw_get(void) {
    const uint32_t lo = sio_hw->gpio_in;
    const uint32_t hi = sio_hw->gpio_hi_in;
    return ((uint64_t)hi << 32) | lo;
}

void u301_hw_edge_begin(unsigned gpio, unsigned base) {
    pio_sm_set_enabled(EDGE_PIO, EDGE_SM, false);
    // pio_set_gpio_base() refuses once a program is loaded; the register
    // may change while the state machine is off, and pio_sm_init() below
    // reads it back to place the pins.
    EDGE_PIO->gpiobase = base;
    pio_sm_config c = u301_edge_program_get_default_config((uint)edge_offset);
    sm_config_set_out_pins(&c, gpio, 1);
    sm_config_set_in_pins(&c, base);
    sm_config_set_in_shift(&c, false, true, 32);  // autopush
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(EDGE_PIO, EDGE_SM, (uint)edge_offset, &c);
    // The pin's level and direction in the PIO first, then the pin to PIO,
    // so that it does not move.
    const uint64_t bit = 1ull << gpio;
    const bool level = gpio < 32 ? (sio_hw->gpio_out >> gpio) & 1u : (sio_hw->gpio_hi_out >> (gpio - 32)) & 1u;
    pio_sm_set_pins_with_mask64(EDGE_PIO, EDGE_SM, level ? bit : 0, bit);
    pio_sm_set_pindirs_with_mask64(EDGE_PIO, EDGE_SM, bit, bit);
    pio_gpio_init(EDGE_PIO, gpio);
    gpio_set_slew_rate(gpio, GPIO_SLEW_RATE_FAST);
    gpio_set_drive_strength(gpio, GPIO_DRIVE_STRENGTH_8MA);
    // Samples exact to the clock (bits relative to the GPIO base).
    EDGE_PIO->input_sync_bypass = 0xFFFFFFFFu;
    edge_gpio = gpio;
    pio_sm_set_enabled(EDGE_PIO, EDGE_SM, true);
}

void u301_hw_edge(bool level, uint32_t settle, uint32_t k, uint32_t s[4]) {
    pio_sm_put_blocking(EDGE_PIO, EDGE_SM, level);
    pio_sm_put_blocking(EDGE_PIO, EDGE_SM, settle);
    pio_sm_put_blocking(EDGE_PIO, EDGE_SM, k);
    for (unsigned i = 0; i < 4; i++) {
        s[i] = pio_sm_get_blocking(EDGE_PIO, EDGE_SM);
    }
}

void u301_hw_edge_end(void) {
    const unsigned g = edge_gpio;
    const bool level = gpio_get(g);  // as the PIO left it
    pio_sm_set_enabled(EDGE_PIO, EDGE_SM, false);
    EDGE_PIO->input_sync_bypass = 0;
    gpio_put(g, level);
    gpio_set_dir(g, true);
    gpio_set_function(g, GPIO_FUNC_SIO);
}
