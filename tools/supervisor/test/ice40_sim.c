// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The Pico SDK calls of the iCE40 loader (Compact64Ice40), as declared in
// tools/ice40/test/stubs/sim.h, with a small model of U301's slave SPI
// configuration port, for u301_test.c. The full check of the loader's
// sequence and timing is tools/ice40/test; this model only answers as an
// iCE40 does: it takes the image after the reset and the dummy clocks, and
// raises CDONE about 100 clocks after the end of the image if the image was
// the expected one. The end of the image is its byte count, as in the iCE40.

#include "ice40_sim.h"

#include <string.h>

#include "ice40_load.h"

uint64_t sim_ns;

struct spi_inst {
    int index;
};
static struct spi_inst blocks[2] = {{0}, {1}};
spi_inst_t *const spi0 = &blocks[0];
spi_inst_t *const spi1 = &blocks[1];
static spi_hw_t regs = {SPI_SSPSR_TFE_BITS, 0, 0};
static uint32_t hz = 1000000;

static bool out[NUM_BANK0_GPIOS], dir[NUM_BANK0_GPIOS];
static int fn[NUM_BANK0_GPIOS];

ice40_model_t ice40;

static const struct {
    uint creset, ss, cdone;
} pins = {ICE40_U301_GPIO_CRESET, ICE40_U301_GPIO_SS, ICE40_U301_GPIO_CDONE};

static bool driven(uint gpio) {
    return dir[gpio] && fn[gpio] == GPIO_FUNC_SIO && out[gpio];
}

static void update(void) {
    const bool creset = driven(pins.creset);  // R307 pulls it down
    const bool ss = driven(pins.ss);
    if (ice40.creset && !creset) {
        ice40.state = ICE40_RESET;
        ice40.cdone = false;
    }
    if (!ice40.creset && creset) {
        ice40.state = ice40.ss_now ? ICE40_RESET : ICE40_CLEARING;  // SPI_SS high: master mode, not modelled
        ice40.received = 0;
        ice40.match = true;
        ice40.after = 0;
    }
    if (ice40.state == ICE40_CLEARING && !ice40.ss_now && ss) {
        ice40.state = ICE40_DUMMY;
    }
    if (ice40.state == ICE40_DUMMY && ice40.ss_now && !ss) {
        ice40.state = ICE40_IMAGE;
    }
    ice40.creset = creset;
    ice40.ss_now = ss;
}

jmp_buf ice40_sim_stopped;
static size_t stop_after;
static bool stops;

void ice40_sim_stop_after(size_t bytes) {
    stop_after = bytes;
    stops = true;
}

void ice40_sim_release_pins(bool high) {
    const bool creset = high && driven(pins.creset);
    memset(out, 0, sizeof(out));
    memset(dir, 0, sizeof(dir));
    memset(fn, 0, sizeof(fn));
    out[pins.creset] = dir[pins.creset] = creset;
    stops = false;
    update();
}

static void take(const uint8_t *data, size_t len) {
    const bool stop = stops && len > stop_after;
    if (stop) {
        len = stop_after;
        stops = false;
    } else if (stops) {
        stop_after -= len;
    }
    sim_ns += (uint64_t)len * 8u * 1000000000u / hz;
    size_t i = 0;
    if (ice40.state == ICE40_IMAGE) {
        for (; i < len && ice40.received < ice40.expect_len; i++, ice40.received++) {
            if (data[i] != ice40.expect[ice40.received]) {
                ice40.match = false;
            }
        }
        if (ice40.received == ice40.expect_len) {
            ice40.state = ICE40_AFTER;
            ice40.after = 0;
        }
    }
    if (ice40.state == ICE40_AFTER) {
        ice40.after += (unsigned)(len - i) * 8u;
        if (ice40.after >= 100 && ice40.match && ice40.received == ice40.expect_len && ice40.attempts_to_fail == 0) {
            if (!ice40.cdone) {
                ice40.loads++;
            }
            ice40.cdone = true;
        }
    }
    if (stop) {
        longjmp(ice40_sim_stopped, 1);
    }
}

void ice40_sim_reset(const uint8_t *expect, size_t len) {
    memset(&ice40, 0, sizeof(ice40));
    memset(out, 0, sizeof(out));
    memset(dir, 0, sizeof(dir));
    memset(fn, 0, sizeof(fn));
    stops = false;
    ice40.expect = expect;
    ice40.expect_len = len;
}

// GPIO
void gpio_init(uint gpio) {
    dir[gpio] = false;
    out[gpio] = false;
    fn[gpio] = GPIO_FUNC_SIO;
    update();
}
void gpio_put(uint gpio, bool value) {
    out[gpio] = value;
    // A failed attempt ends with CRESET_B low; count it for attempts_to_fail.
    if (gpio == pins.creset && !value && ice40.creset && ice40.state == ICE40_AFTER && ice40.attempts_to_fail) {
        ice40.attempts_to_fail--;
    }
    update();
}
bool ice40_sim_driven_high(uint gpio) {
    return driven(gpio);
}
bool gpio_get(uint gpio) {
    if (gpio == pins.cdone) {
        return ice40.cdone_stuck || (ice40.cdone && !ice40.cdone_lost);  // R306 pull-up when released
    }
    return out[gpio];
}
void gpio_set_dir(uint gpio, bool o) {
    dir[gpio] = o;
    update();
}
void gpio_set_function(uint gpio, enum gpio_function f) {
    fn[gpio] = f;
    update();
}
void gpio_disable_pulls(uint gpio) {
    (void)gpio;
}
void gpio_pull_down(uint gpio) {
    (void)gpio;
}

// SPI
uint spi_get_index(const spi_inst_t *spi) {
    return (uint)spi->index;
}
uint spi_init(spi_inst_t *spi, uint baudrate) {
    (void)spi;
    ice40.spi_released = false;
    hz = 150000000u / ((150000000u + baudrate - 1) / baudrate);
    return hz;
}
void spi_deinit(spi_inst_t *spi) {
    (void)spi;
    ice40.spi_released = true;
}
void spi_set_format(spi_inst_t *spi, uint bits, spi_cpol_t cpol, spi_cpha_t cpha, spi_order_t order) {
    (void)spi;
    (void)bits;
    (void)cpol;
    (void)cpha;
    (void)order;
}
int spi_write_blocking(spi_inst_t *spi, const uint8_t *src, size_t len) {
    (void)spi;
    take(src, len);
    return (int)len;
}
bool spi_is_readable(const spi_inst_t *spi) {
    (void)spi;
    return false;
}
spi_hw_t *spi_get_hw(spi_inst_t *spi) {
    (void)spi;
    return &regs;
}
uint spi_get_dreq(spi_inst_t *spi, bool is_tx) {
    (void)spi;
    (void)is_tx;
    return 0;
}

// DMA: the transfer happens at once.
int dma_claim_unused_channel(bool required) {
    (void)required;
    ice40.dma_claimed++;
    return 0;
}
void dma_channel_unclaim(uint channel) {
    (void)channel;
    ice40.dma_claimed--;
}
dma_channel_config dma_channel_get_default_config(uint channel) {
    (void)channel;
    return (dma_channel_config){0};
}
void channel_config_set_transfer_data_size(dma_channel_config *c, enum dma_channel_transfer_size size) {
    (void)c;
    (void)size;
}
void channel_config_set_read_increment(dma_channel_config *c, bool incr) {
    (void)c;
    (void)incr;
}
void channel_config_set_write_increment(dma_channel_config *c, bool incr) {
    (void)c;
    (void)incr;
}
void channel_config_set_dreq(dma_channel_config *c, uint dreq) {
    (void)c;
    (void)dreq;
}
void dma_channel_configure(uint channel, const dma_channel_config *config, volatile void *write_addr,
                           const volatile void *read_addr, uint32_t transfer_count, bool trigger) {
    (void)channel;
    (void)config;
    (void)write_addr;
    if (trigger) {
        take((const uint8_t *)read_addr, transfer_count);
    }
}
bool dma_channel_is_busy(uint channel) {
    (void)channel;
    return false;
}
void dma_channel_abort(uint channel) {
    (void)channel;
}

// Timer: each read moves time on, so that the loader's waits end.
uint32_t time_us_32(void) {
    sim_ns += 100;
    return (uint32_t)(sim_ns / 1000u);
}
void busy_wait_us_32(uint32_t us) {
    sim_ns += (uint64_t)us * 1000u;
}
void tight_loop_contents(void) {
}
