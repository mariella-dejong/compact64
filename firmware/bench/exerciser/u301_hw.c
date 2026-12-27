// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301 mode of the exerciser: the hardware side of u301.h. The inputs of
// U301 are SIO outputs; for a timing trial the input under test goes to
// PIO2 (u301_edge, u301.pio), which the bus engine does not use. Other parts
// of the exerciser may (a UART to the DUT), so U301 mode only takes it when it
// is free, and gives everything back at the end. Every other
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
#define SYNC_GPIO 20u  // A12: an input that all three PIOs see

// The samplers: PIO0 (GPIO base 0) for GPIO0 to GPIO31, PIO1 (base 16) for
// GPIO32 to GPIO47. The bus engine leaves an SM free on each.
static const PIO aux_pio[2] = {pio0, pio1};
static int aux_sm[2] = {-1, -1};
static uint32_t aux_bypass[2];  // the engine's input_sync_bypass, given back at u301_hw_leave()
// The sampler's k' for samples at clocks k + 2 to k + 5: k + aux_add[i]
// (u301_hw_sync()).
static int32_t aux_add[2];
static int aux_offset[2];

static uint64_t in_mask;
static int edge_offset, edge_sm = -1;
static uint32_t edge_base;  // PIO2's GPIO base, given back at u301_hw_leave()
#define EDGE_SM ((uint)edge_sm)
static unsigned edge_gpio;

uint32_t u301_hw_sys_hz(void) {
    return clock_get_hz(clk_sys);
}

void u301_hw_wait_ns(uint32_t ns) {
    busy_wait_at_least_cycles((uint32_t)(((uint64_t)ns * u301_hw_sys_hz() + 999999999u) / 1000000000u));
}

static void aux_init(unsigned i) {
    PIO p = aux_pio[i];
    pio_sm_config c = u301_sample_program_get_default_config((uint)aux_offset[i]);
    sm_config_set_in_pins(&c, i ? 16u : 0u);  // the whole GPIO window: PIO1 sees GPIO16 to GPIO47
    sm_config_set_in_shift(&c, false, true, 32);
    sm_config_set_out_shift(&c, true, false, 32);
    sm_config_set_clkdiv_int_frac8(&c, 1, 0);
    pio_sm_init(p, (uint)aux_sm[i], (uint)aux_offset[i], &c);
    aux_bypass[i] = p->input_sync_bypass;
    p->input_sync_bypass = 0xFFFFFFFFu;
    p->irq = 1u << 3;
    pio_sm_clear_fifos(p, (uint)aux_sm[i]);
    pio_sm_restart(p, (uint)aux_sm[i]);
    pio_sm_set_enabled(p, (uint)aux_sm[i], true);
}

// A state machine and the program on each of the three PIOs, or none.
const char *u301_hw_claim(void) {
    for (uint sm = 0; sm < 4; sm++) {
        if (pio_sm_is_claimed(EDGE_PIO, sm)) {
            return "PIO2 is in use: `mode u1401` ends the DUT's console";
        }
    }
    // The link's master (I2C0, GPIO40 and GPIO41) would go on on core 1, on
    // an output of the iCE40 and on PLA_ENABLE.
    if (gpio_get_function(40) == GPIO_FUNC_I2C || gpio_get_function(41) == GPIO_FUNC_I2C) {
        return "I2C is in use: `i2c 0` stops it";
    }
    if (!pio_can_add_program(EDGE_PIO, &u301_edge_program) || !pio_can_add_program(pio0, &u301_sample_program) ||
        !pio_can_add_program(pio1, &u301_sample_program)) {
        return "no room for the PIO programs: reset the exerciser";
    }
    edge_sm = pio_claim_unused_sm(EDGE_PIO, false);
    for (unsigned i = 0; i < 2; i++) {
        aux_sm[i] = pio_claim_unused_sm(aux_pio[i], false);
    }
    if (edge_sm < 0 || aux_sm[0] < 0 || aux_sm[1] < 0) {
        if (edge_sm >= 0) {
            pio_sm_unclaim(EDGE_PIO, EDGE_SM);
        }
        for (unsigned i = 0; i < 2; i++) {
            if (aux_sm[i] >= 0) {
                pio_sm_unclaim(aux_pio[i], (uint)aux_sm[i]);
            }
        }
        return "no free PIO state machine: reset the exerciser";
    }
    edge_base = EDGE_PIO->gpiobase;
    edge_offset = pio_add_program(EDGE_PIO, &u301_edge_program);
    for (unsigned i = 0; i < 2; i++) {
        aux_offset[i] = pio_add_program(aux_pio[i], &u301_sample_program);
    }
    return NULL;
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
    // Idle: ~CAS high, the other inputs low.
    u301_hw_put(u301_gpio_of(1u << U301_N_CAS));
    gpio_set_dir_masked64(in_mask, in_mask);
    aux_init(0);
    aux_init(1);
}

void u301_hw_leave(void) {
    pio_sm_set_enabled(EDGE_PIO, EDGE_SM, false);
    pio_remove_program_and_unclaim_sm(&u301_edge_program, EDGE_PIO, EDGE_SM, (uint)edge_offset);
    EDGE_PIO->gpiobase = edge_base;
    for (unsigned i = 0; i < 2; i++) {
        pio_sm_set_enabled(aux_pio[i], (uint)aux_sm[i], false);
        pio_remove_program_and_unclaim_sm(&u301_sample_program, aux_pio[i], (uint)aux_sm[i], (uint)aux_offset[i]);
        aux_pio[i]->input_sync_bypass = aux_bypass[i];
    }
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

void u301_hw_edge_begin(unsigned gpio) {
    const unsigned base = gpio < 32 ? 0u : 16u;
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

// One trial: the samplers' k' first (they wait for the edge program's
// flag), then the edge program's words. own: its own samples.
static void trial(bool level, uint32_t settle, const uint32_t kk[2], uint32_t own[4], uint32_t aux[2][4]) {
    for (unsigned i = 0; i < 2; i++) {
        pio_sm_put_blocking(aux_pio[i], (uint)aux_sm[i], kk[i]);
    }
    pio_sm_put_blocking(EDGE_PIO, EDGE_SM, level);
    pio_sm_put_blocking(EDGE_PIO, EDGE_SM, settle);
    for (unsigned j = 0; j < 4; j++) {
        own[j] = pio_sm_get_blocking(EDGE_PIO, EDGE_SM);
    }
    for (unsigned i = 0; i < 2; i++) {
        for (unsigned j = 0; j < 4; j++) {
            aux[i][j] = pio_sm_get_blocking(aux_pio[i], (uint)aux_sm[i]);
        }
    }
}

int32_t u301_hw_first_k(void) {
    return aux_add[0] >= 4 && aux_add[1] >= 4 ? -4 : 0;  // k' cannot be below 0
}

void u301_hw_edge(bool level, uint32_t settle, int32_t k, uint64_t s[4]) {
    uint32_t own[4], aux[2][4];
    const uint32_t kk[2] = {(uint32_t)(k + aux_add[0]), (uint32_t)(k + aux_add[1])};
    trial(level, settle, kk, own, aux);
    for (unsigned j = 0; j < 4; j++) {
        s[j] = (uint64_t)aux[0][j] | ((uint64_t)(aux[1][j] >> 16) << 32);
    }
}

// Where SYNC_GPIO first shows `level` after the edge: in the edge
// program's own samples (at[0]: 0 to 3, clocks 1 to 4) and in each
// sampler's, with k' = 0, 4, 8 and 12 (at[1], at[2]: 1 to 15). False if one
// does not show it there, or shows it go back.
static bool first_new(bool level, int32_t at[3]) {
    const uint32_t settle = 64;
    uint32_t own[4], aux[2][16];
    for (uint32_t k = 0; k < 16; k += 4) {
        uint32_t o[4], a[2][4];
        const uint32_t kk[2] = {k, k};
        trial(level, settle, kk, o, a);
        for (unsigned j = 0; j < 4; j++) {
            if (k == 0) {
                own[j] = o[j];
            }
            aux[0][k + j] = a[0][j];
            aux[1][k + j] = a[1][j];
        }
    }
    const unsigned shift[3] = {SYNC_GPIO, SYNC_GPIO, SYNC_GPIO - 16u};
    const uint32_t *w[3] = {own, aux[0], aux[1]};
    const int32_t n[3] = {4, 16, 16};
    for (unsigned i = 0; i < 3; i++) {
        int32_t d = 0;
        while (d < n[i] && ((w[i][d] >> shift[i]) & 1u) != level) {
            d++;
        }
        if (d == n[i] || (i > 0 && d == 0)) {
            return false;  // not seen, or a sampler not soon enough to see it change
        }
        for (int32_t j = d; j < n[i]; j++) {
            if (((w[i][j] >> shift[i]) & 1u) != level) {
                return false;
            }
        }
        at[i] = d;
    }
    return true;
}

bool u301_hw_sync(void) {
    u301_hw_edge_begin(SYNC_GPIO);
    bool ok = true;
    int32_t add[2] = {0, 0};
    for (unsigned rep = 0; rep < 8 && ok; rep++) {
        for (unsigned e = 0; e < 2 && ok; e++) {
            int32_t at[3];
            ok = first_new(e == 0, at);
            // The pin shows the edge at clock at[0] + 1 (the edge program
            // samples at clock 1 first: an output reaches the input no
            // sooner). A sampler's index at[i] is that clock, so with
            // k' = k + 1 + at[i] - at[0] its samples are at clocks k + 2 to
            // k + 5.
            for (unsigned i = 0; i < 2 && ok; i++) {
                const int32_t a = 1 + at[1 + i] - at[0];
                if (rep == 0 && e == 0) {
                    add[i] = a;
                } else if (a != add[i]) {
                    ok = false;  // not the same every time
                }
            }
        }
    }
    u301_hw_edge_end();
    for (unsigned i = 0; i < 2 && ok; i++) {
        if (add[i] < 0) {
            ok = false;  // a sampler would have to start before its flag
        }
        aux_add[i] = add[i];
    }
    return ok;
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
