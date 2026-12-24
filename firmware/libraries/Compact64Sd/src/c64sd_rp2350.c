// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// SPI0 bus of the SD card slot; see c64sd_rp2350.h. Only built for the
// RP2350 (the host tests use their own bus).

#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_PLATFORM)

#include "c64sd_rp2350.h"

#include "hardware/gpio.h"
#include "hardware/spi.h"
#include "pico/time.h"

static void bus_select(void *ctx, bool on) {
    (void)ctx;
    gpio_put(C64SD_GPIO_DAT3, !on);
}

static uint8_t bus_xfer(void *ctx, uint8_t out) {
    (void)ctx;
    uint8_t in = 0xff;
    spi_write_read_blocking(spi0, &out, &in, 1);
    return in;
}

static void bus_read(void *ctx, uint8_t *buf, size_t n) {
    (void)ctx;
    spi_read_blocking(spi0, 0xff, buf, n);
}

static void bus_write(void *ctx, const uint8_t *buf, size_t n) {
    (void)ctx;
    spi_write_blocking(spi0, buf, n);
}

static uint32_t bus_clock(void *ctx, uint32_t hz) {
    (void)ctx;
    return spi_set_baudrate(spi0, hz);
}

static uint32_t bus_millis(void *ctx) {
    (void)ctx;
    return to_ms_since_boot(get_absolute_time());
}

void c64sd_rp2350_init(c64sd_bus_t *bus) {
    gpio_init(C64SD_GPIO_DAT3);
    gpio_put(C64SD_GPIO_DAT3, true);
    gpio_set_dir(C64SD_GPIO_DAT3, GPIO_OUT);
    static const unsigned inputs[] = {C64SD_GPIO_DET, C64SD_GPIO_DAT1, C64SD_GPIO_DAT2};
    for (unsigned i = 0; i < sizeof(inputs) / sizeof(inputs[0]); i++) {
        gpio_init(inputs[i]);
        gpio_disable_pulls(inputs[i]);
    }
    spi_init(spi0, C64SD_INIT_HZ);
    spi_set_format(spi0, 8, SPI_CPOL_0, SPI_CPHA_0, SPI_MSB_FIRST);
    static const unsigned spi_pins[] = {C64SD_GPIO_SCK, C64SD_GPIO_CMD, C64SD_GPIO_DAT0};
    for (unsigned i = 0; i < sizeof(spi_pins) / sizeof(spi_pins[0]); i++) {
        gpio_set_function(spi_pins[i], GPIO_FUNC_SPI);
        gpio_disable_pulls(spi_pins[i]);
    }
    gpio_disable_pulls(C64SD_GPIO_DAT3);
    bus->ctx = NULL;
    bus->select = bus_select;
    bus->xfer = bus_xfer;
    bus->read = bus_read;
    bus->write = bus_write;
    bus->clock = bus_clock;
    bus->millis = bus_millis;
}

bool c64sd_rp2350_card_in(void) {
    return gpio_get(C64SD_GPIO_DET) == (C64SD_DET_CARD_LEVEL != 0);
}

#endif
