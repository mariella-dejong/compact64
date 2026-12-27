// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Loading U301 in the start-up, see u301.h.

#include "u301.h"

#include "hardware/gpio.h"
#include "hardware/spi.h"

// SPI_SCK and SPI_SDI become plain outputs, high as the SPI block left
// them; then SPI1 is switched off. The design does not use the
// configuration pins (u301.pcf), so U301 does not drive them. SPI_SO is not
// read after the load, so the loader's pull-down on it comes off.
static void release_spi(const ice40_config_t *cfg) {
    const uint8_t pins[] = {cfg->sck, cfg->sdi};
    for (unsigned i = 0; i < sizeof(pins); i++) {
        gpio_init(pins[i]);
        gpio_put(pins[i], true);
        gpio_set_dir(pins[i], true);
    }
    spi_deinit(cfg->spi);
    if (cfg->sdo != ICE40_NO_GPIO) {
        gpio_disable_pulls(cfg->sdo);
    }
}

sv_result_t sv_u301_load(sv_u301_t *u, const ice40_config_t *cfg, const uint8_t *image, size_t len) {
    u->loads++;
    const ice40_status_t s = ice40_load_retry(cfg, image, len, SV_U301_ATTEMPTS, &u->last, &u->failed);
    if (s == ICE40_OK && ice40_cdone(cfg)) {
        release_spi(cfg);
        return SV_PASS;
    }
    if (s == ICE40_OK) {
        // The library saw CDONE high, but it is low now: treat it as a
        // failure, and leave U301 in reset.
        ice40_hold_reset(cfg);
    }
    u->failures++;
    return SV_FAIL;
}
