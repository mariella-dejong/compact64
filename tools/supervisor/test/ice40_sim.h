// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A small model of U301's configuration port behind the Pico SDK stand-ins
// of tools/ice40/test/stubs, see ice40_sim.c.

#ifndef ICE40_SIM_H
#define ICE40_SIM_H

#include <setjmp.h>
#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "sim.h"

typedef enum { ICE40_RESET, ICE40_CLEARING, ICE40_DUMMY, ICE40_IMAGE, ICE40_AFTER } ice40_state_t;

typedef struct {
    // Faults to put in
    unsigned attempts_to_fail;  // that many loads end without CDONE
    bool cdone_stuck;           // CDONE always high (wiring)
    bool cdone_lost;            // CDONE never reads high (a bad connection)
    // State
    ice40_state_t state;
    bool creset, ss_now, cdone, match;
    const uint8_t *expect;
    size_t expect_len, received;
    unsigned after;             // clocks after the end of the image
    unsigned loads;             // successful configurations
    int dma_claimed;            // channels held now
    bool spi_released;          // spi_deinit() since the last spi_init()
} ice40_model_t;

extern ice40_model_t ice40;

// Power-up of the model: unconfigured, all pins released; `expect` is the
// image it accepts.
void ice40_sim_reset(const uint8_t *expect, size_t len);

// The supervisor stops after this many more bytes to the iCE40: a jump to
// ice40_sim_stopped. Once.
extern jmp_buf ice40_sim_stopped;
void ice40_sim_stop_after(size_t bytes);
// All pins released, as in the supervisor's reset; U301 keeps its supply. R307
// pulls CRESET_B low then. With `high` it does not, as if the reset was too short.
void ice40_sim_release_pins(bool high);

// The pin is a plain GPIO output, driven high.
bool ice40_sim_driven_high(uint gpio);

#endif
