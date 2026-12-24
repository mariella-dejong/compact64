// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// iCE40 slave SPI configuration; the sequence and its sources are in
// ice40_load.h.

#include "ice40_load.h"

#include "hardware/dma.h"
#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "hardware/timer.h"

// The synchronisation word, which icepack writes after a short comment.
static const uint8_t sync_word[4] = {0x7e, 0xaa, 0x99, 0x7e};
#define SYNC_SEARCH 256

// On the RP2350, a GPIO's SPI function is SPI0 or SPI1 in blocks of 8 pins,
// RX, CSn, SCK, TX in turn.
static bool spi_pin(const ice40_config_t *cfg, uint8_t gpio, unsigned role) {
    return gpio < NUM_BANK0_GPIOS && ((gpio >> 3) & 1u) == spi_get_index(cfg->spi) &&
           (gpio & 3u) == role;
}

static bool valid_gpio(uint8_t gpio) {
    return gpio < NUM_BANK0_GPIOS;
}

static bool has_sync(const uint8_t *image, size_t len) {
    const size_t end = len < SYNC_SEARCH ? len : SYNC_SEARCH;
    for (size_t i = 0; i + sizeof(sync_word) <= end; i++) {
        if (image[i] == sync_word[0] && image[i + 1] == sync_word[1] && image[i + 2] == sync_word[2] &&
            image[i + 3] == sync_word[3]) {
            return true;
        }
    }
    return false;
}

// n clocks, in whole bytes of zeros, by the processor.
static void clocks(spi_inst_t *spi, unsigned n) {
    static const uint8_t zeros[16] = {0};
    for (unsigned bytes = (n + 7u) / 8u; bytes;) {
        const unsigned chunk = bytes < sizeof(zeros) ? bytes : sizeof(zeros);
        spi_write_blocking(spi, zeros, chunk);
        bytes -= chunk;
    }
}

// Waits until the last bit has left the SPI block, then empties the receive
// FIFO, as spi_write_blocking() does. False on timeout.
static bool spi_finish(spi_inst_t *spi, uint32_t start, uint32_t timeout_us) {
    spi_hw_t *hw = spi_get_hw(spi);
    while (!(hw->sr & SPI_SSPSR_TFE_BITS) || (hw->sr & SPI_SSPSR_BSY_BITS)) {
        if (time_us_32() - start > timeout_us) {
            return false;
        }
    }
    while (spi_is_readable(spi)) {
        (void)hw->dr;
    }
    hw->icr = SPI_SSPICR_RORIC_BITS;
    return true;
}

// Sends the image without a pause: by DMA if a channel is free, otherwise by
// the processor (spi_write_blocking() keeps the FIFO full unless an
// interrupt takes longer than eight bytes).
static bool send_image(spi_inst_t *spi, const uint8_t *image, size_t len, uint32_t hz, bool *dma) {
    const uint32_t start = time_us_32();
    // Twice the time the image needs, and 2 ms for the rest.
    const uint32_t timeout_us = (uint32_t)(((uint64_t)len * 8u * 2000000u) / hz) + 2000u;
    const int ch = dma_claim_unused_channel(false);
    *dma = ch >= 0;
    if (ch < 0) {
        spi_write_blocking(spi, image, len);
        return true;
    }
    dma_channel_config c = dma_channel_get_default_config((uint)ch);
    channel_config_set_transfer_data_size(&c, DMA_SIZE_8);
    channel_config_set_read_increment(&c, true);
    channel_config_set_write_increment(&c, false);
    channel_config_set_dreq(&c, spi_get_dreq(spi, true));
    dma_channel_configure((uint)ch, &c, &spi_get_hw(spi)->dr, image, (uint32_t)len, true);
    bool ok = true;
    while (dma_channel_is_busy((uint)ch)) {
        if (time_us_32() - start > timeout_us) {
            dma_channel_abort((uint)ch);
            ok = false;
            break;
        }
    }
    dma_channel_unclaim((uint)ch);
    // The receive FIFO overflowed during the transfer; spi_finish() clears it.
    return spi_finish(spi, start, timeout_us) && ok;
}

void ice40_hold_reset(const ice40_config_t *cfg) {
    gpio_init(cfg->creset);
    gpio_put(cfg->creset, false);
    gpio_set_dir(cfg->creset, GPIO_OUT);
    gpio_init(cfg->ss);
    gpio_put(cfg->ss, false);
    gpio_set_dir(cfg->ss, GPIO_OUT);
}

bool ice40_cdone(const ice40_config_t *cfg) {
    return gpio_get(cfg->cdone);
}

static ice40_status_t finish(const ice40_config_t *cfg, ice40_result_t *r, ice40_status_t status,
                             uint32_t start) {
    if (status != ICE40_OK && status != ICE40_ERR_ARGS) {
        gpio_put(cfg->creset, false);
    }
    r->status = status;
    r->total_us = time_us_32() - start;
    return status;
}

ice40_status_t ice40_load(const ice40_config_t *cfg, const uint8_t *image, size_t len,
                          ice40_result_t *result) {
    ice40_result_t scratch;
    ice40_result_t *r = result ? result : &scratch;
    const uint32_t start = time_us_32();
    *r = (ice40_result_t){0};

    if (!cfg || !cfg->spi || !spi_pin(cfg, cfg->sck, 2) || !spi_pin(cfg, cfg->sdi, 3) ||
        !valid_gpio(cfg->ss) || !valid_gpio(cfg->creset) || !valid_gpio(cfg->cdone) ||
        (cfg->sdo != ICE40_NO_GPIO && !valid_gpio(cfg->sdo)) || cfg->spi_hz < ICE40_SPI_HZ_MIN ||
        cfg->spi_hz > ICE40_SPI_HZ_MAX) {
        r->status = ICE40_ERR_ARGS;
        return ICE40_ERR_ARGS;
    }
    if (!image || !has_sync(image, len)) {
        r->status = ICE40_ERR_IMAGE;
        return ICE40_ERR_IMAGE;
    }

    // Step 1: CRESET_B low, SPI_SS low, SPI_SCK high (mode 3 idles high).
    ice40_hold_reset(cfg);
    gpio_init(cfg->cdone);
    gpio_disable_pulls(cfg->cdone);  // R306 pulls it up
    if (cfg->sdo != ICE40_NO_GPIO) {
        // SPI_SO is not driven before the iCE40 has cleared its memory; the
        // pull-down shows that. A plain input: the loader only reads it.
        gpio_init(cfg->sdo);
        gpio_pull_down(cfg->sdo);
        r->sdo_valid = true;
    }
    r->spi_hz = spi_init(cfg->spi, cfg->spi_hz);
    if (r->spi_hz > ICE40_SPI_HZ_MAX) {
        // spi_init() rounds down, so this does not happen; kept as a guard.
        return finish(cfg, r, ICE40_ERR_ARGS, start);
    }
    spi_set_format(cfg->spi, 8, SPI_CPOL_1, SPI_CPHA_1, SPI_MSB_FIRST);
    gpio_set_function(cfg->sck, GPIO_FUNC_SPI);
    gpio_set_function(cfg->sdi, GPIO_FUNC_SPI);
    busy_wait_us_32(ICE40_RESET_US);
    if (r->sdo_valid) {
        r->sdo_in_reset = gpio_get(cfg->sdo);
    }

    // Step 2 and 3: release the reset with SPI_SS low, wait while the iCE40
    // clears its memory.
    gpio_put(cfg->creset, true);
    const uint32_t rise = time_us_32();
    // One more: rise is rounded down to the microsecond, so ICE40_CLEAR_US
    // ticks of the timer could be up to 1 us short.
    while (time_us_32() - rise < ICE40_CLEAR_US + 1u) {
        tight_loop_contents();
    }
    if (r->sdo_valid) {
        r->sdo_after_clear = gpio_get(cfg->sdo);
    }
    if (gpio_get(cfg->cdone)) {
        r->clear_us = time_us_32() - rise;
        return finish(cfg, r, ICE40_ERR_CDONE_HIGH, start);
    }

    // Step 4: 8 dummy clocks with SPI_SS high.
    gpio_put(cfg->ss, true);
    r->clear_us = time_us_32() - rise;
    clocks(cfg->spi, 8);
    gpio_put(cfg->ss, false);

    // Step 5: the image, with SPI_SS held low.
    const uint32_t image_start = time_us_32();
    const bool sent = send_image(cfg->spi, image, len, r->spi_hz, &r->dma);
    r->image_us = time_us_32() - image_start;
    if (!sent) {
        gpio_put(cfg->ss, true);
        return finish(cfg, r, ICE40_ERR_TIMEOUT, start);
    }

    // Step 6: at least 100 clocks with SPI_SS still low, then SPI_SS high
    // and CDONE must be high; more clocks until it is.
    clocks(cfg->spi, ICE40_CDONE_CLOCKS);
    r->cdone_clocks = ICE40_CDONE_CLOCKS;
    gpio_put(cfg->ss, true);
    const uint32_t wait = time_us_32();
    while (!gpio_get(cfg->cdone)) {
        if (time_us_32() - wait > ICE40_CDONE_US) {
            return finish(cfg, r, ICE40_ERR_NO_CDONE, start);
        }
        clocks(cfg->spi, 8);
        r->cdone_clocks += 8;
    }

    // Step 7: at least 49 clocks for the I/O.
    clocks(cfg->spi, ICE40_IO_CLOCKS);
    return finish(cfg, r, ICE40_OK, start);
}

ice40_status_t ice40_load_retry(const ice40_config_t *cfg, const uint8_t *image, size_t len,
                                unsigned attempts, ice40_result_t *result, unsigned *failed) {
    ice40_result_t scratch;
    ice40_result_t *r = result ? result : &scratch;
    unsigned fails = 0;
    ice40_status_t status = ICE40_ERR_ARGS;
    for (unsigned i = 0; i < (attempts ? attempts : 1u); i++) {
        status = ice40_load(cfg, image, len, r);
        if (status == ICE40_OK) {
            break;
        }
        fails++;
        // A bad argument or image does not get better by trying again.
        if (status == ICE40_ERR_ARGS || status == ICE40_ERR_IMAGE) {
            break;
        }
    }
    if (failed) {
        *failed = fails;
    }
    return status;
}

const char *ice40_status_name(ice40_status_t status) {
    switch (status) {
    case ICE40_OK:
        return "ok";
    case ICE40_ERR_ARGS:
        return "args";
    case ICE40_ERR_IMAGE:
        return "image";
    case ICE40_ERR_CDONE_HIGH:
        return "cdone-high";
    case ICE40_ERR_TIMEOUT:
        return "timeout";
    case ICE40_ERR_NO_CDONE:
        return "no-cdone";
    }
    return "unknown";
}
