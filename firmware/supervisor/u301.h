// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Loading U301 in the supervisor's start-up (#86, #257): the `u301` step
// calls sv_u301_load() through sv_hw_u301_load(), before POWER_ON and
// before the controllers run, so that nothing ever sees U301's
// unconfigured pins. Plain C on top of the Compact64Ice40 library, so that
// the host tests (tools/supervisor/test/u301_test.c) run it against a model
// of the iCE40.
//
// After a successful load, the library keeps CRESET_B (PLA_RESET) and
// SPI_SS driven high, and releases its DMA channel. sv_u301_load() then
// releases SPI1 too: SPI_SCK and SPI_SDI stay driven high as plain GPIO
// outputs. PLA_ENABLE stays the start-up's business. After a failed load, CRESET_B
// is driven low, so U301 stays unconfigured, with its pins as inputs.

#ifndef SV_U301_H
#define SV_U301_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "ice40_load.h"
#include "startup.h"

#ifdef __cplusplus
extern "C" {
#endif

// Attempts per start-up, each from the reset (about 15 ms each).
#define SV_U301_ATTEMPTS 3u

typedef struct {
    ice40_result_t last;      // of the last attempt
    unsigned failed;          // attempts that failed in the last load
    uint32_t loads;           // loads since the supervisor started
    uint32_t failures;        // loads that failed in the end
} sv_u301_t;

// Loads `image` into U301 with up to SV_U301_ATTEMPTS attempts. SV_PASS
// only if the library reports success and CDONE reads high; SV_FAIL
// otherwise (the start-up then stops with code 31).
sv_result_t sv_u301_load(sv_u301_t *u, const ice40_config_t *cfg, const uint8_t *image, size_t len);

#ifdef __cplusplus
}
#endif

#endif
