// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bench loader for U301 (#86): loads the embedded u301.bin into an iCE40 over
// slave SPI with the Compact64Ice40 library, on the supervisor's pins, and
// reports CDONE and the timing over USB serial. For a WeAct RP2350B board
// wired to the iCE40 test board (#225); bench/README.md has the wiring.
//
// At start-up it loads the image once, with up to three attempts, as the
// supervisor will. PLA_ENABLE stays low until `enable 1`.
//
// Commands (one per line):
//   info               firmware, embedded image (size, SHA-256, build ID,
//                      origin), pins, SPI clock, CDONE, last result
//   load [n]           load the image n times (default 1), one line each,
//                      then a summary
//   bad                load a copy of the image with one bit flipped in its
//                      middle: CDONE must stay low (no-cdone)
//   spi <hz>           SPI clock to ask for, 1000000 to 25000000
//   reset              hold CRESET_B low: the iCE40 drops its configuration
//   enable 0|1         PLA_ENABLE; 1 only while CDONE is high
//   cdone              CDONE and SPI_SO now

#include <Compact64Ice40.h>
#include <stdlib.h>
#include <string.h>

#include "hardware/gpio.h"

#if __has_include("u301_image.h")
#include "u301_image.h"
#else
#error "u301_image.h is missing: build with firmware/build.sh ice40-loader, which makes it (firmware/README.md)"
#endif

static ice40_config_t cfg = ICE40_CONFIG_U301;
static ice40_result_t last;
static unsigned last_failed;
static bool loaded_once;
static uint8_t bad_image[U301_IMAGE_SIZE];

static void print_result(const char *what, const ice40_result_t *r) {
    Serial.printf("%s %s spi_hz=%lu dma=%d clear_us=%lu image_us=%lu cdone_clocks=%lu total_us=%lu",
                  what, ice40_status_name(r->status), (unsigned long)r->spi_hz, r->dma ? 1 : 0,
                  (unsigned long)r->clear_us, (unsigned long)r->image_us,
                  (unsigned long)r->cdone_clocks, (unsigned long)r->total_us);
    if (r->sdo_valid) {
        Serial.printf(" sdo_reset=%d sdo_clear=%d", r->sdo_in_reset ? 1 : 0, r->sdo_after_clear ? 1 : 0);
    }
    Serial.printf(" cdone=%d\n", ice40_cdone(&cfg) ? 1 : 0);
}

static void set_enable(bool on) {
    gpio_put(ICE40_U301_GPIO_ENABLE, on);
}

static void print_info() {
    Serial.printf("info firmware=ice40-loader sys_hz=%lu image_size=%u build_id=%s\n",
                  (unsigned long)rp2040.f_cpu(), (unsigned)U301_IMAGE_SIZE, U301_BUILD_ID);
    Serial.printf("info sha256=%s\n", U301_IMAGE_SHA256);
    Serial.printf("info origin=%s\n", U301_IMAGE_ORIGIN);
    Serial.printf("info pins sck=%u sdi=%u sdo=%u ss=%u creset=%u cdone=%u enable=%u spi_ask_hz=%lu\n",
                  cfg.sck, cfg.sdi, cfg.sdo, cfg.ss, cfg.creset, cfg.cdone, ICE40_U301_GPIO_ENABLE,
                  (unsigned long)cfg.spi_hz);
    Serial.printf("info enable=%d\n", gpio_get_out_level(ICE40_U301_GPIO_ENABLE) ? 1 : 0);
    if (loaded_once) {
        Serial.printf("info start-up failed_attempts=%u\n", last_failed);
        print_result("info last", &last);
    }
}

static void load(unsigned n) {
    unsigned ok = 0;
    uint32_t min_us = UINT32_MAX, max_us = 0;
    set_enable(false);  // never on while the iCE40 loads
    for (unsigned i = 0; i < n; i++) {
        ice40_load(&cfg, u301_image, U301_IMAGE_SIZE, &last);
        print_result("load", &last);
        if (last.status == ICE40_OK) {
            ok++;
            min_us = last.total_us < min_us ? last.total_us : min_us;
            max_us = last.total_us > max_us ? last.total_us : max_us;
        }
    }
    if (n > 1) {
        Serial.printf("summary loads=%u ok=%u total_us_min=%lu total_us_max=%lu\n", n, ok,
                      (unsigned long)(ok ? min_us : 0), (unsigned long)max_us);
    }
}

static void load_bad() {
    memcpy(bad_image, u301_image, U301_IMAGE_SIZE);
    bad_image[U301_IMAGE_SIZE / 2] ^= 0x10;
    set_enable(false);
    ice40_load(&cfg, bad_image, U301_IMAGE_SIZE, &last);
    print_result(last.status == ICE40_ERR_NO_CDONE ? "bad expected" : "bad UNEXPECTED", &last);
}

static void handle_command(char *line) {
    char *cmd = strtok(line, " \t");
    char *arg = strtok(nullptr, " \t");
    if (!cmd) {
        return;
    }
    if (!strcmp(cmd, "info")) {
        print_info();
    } else if (!strcmp(cmd, "load")) {
        const unsigned long n = arg ? strtoul(arg, nullptr, 0) : 1;
        load(n ? (unsigned)n : 1u);
    } else if (!strcmp(cmd, "bad")) {
        load_bad();
    } else if (!strcmp(cmd, "spi") && arg) {
        const unsigned long hz = strtoul(arg, nullptr, 0);
        if (hz < ICE40_SPI_HZ_MIN || hz > ICE40_SPI_HZ_MAX) {
            Serial.println("error spi: 1000000 to 25000000");
        } else {
            cfg.spi_hz = (uint32_t)hz;
            Serial.println("ok");
        }
    } else if (!strcmp(cmd, "reset")) {
        set_enable(false);
        ice40_hold_reset(&cfg);
        Serial.println("ok");
    } else if (!strcmp(cmd, "enable") && arg) {
        const bool on = strtoul(arg, nullptr, 0) != 0;
        if (on && !ice40_cdone(&cfg)) {
            Serial.println("error enable: CDONE is low");
        } else {
            set_enable(on);
            Serial.println("ok");
        }
    } else if (!strcmp(cmd, "cdone")) {
        Serial.printf("cdone=%d sdo=%d\n", ice40_cdone(&cfg) ? 1 : 0, gpio_get(cfg.sdo) ? 1 : 0);
    } else {
        Serial.println("error: info, load [n], bad, spi <hz>, reset, enable 0|1, cdone");
    }
}

void setup() {
    // PLA_ENABLE low before anything else, as on the supervisor.
    gpio_init(ICE40_U301_GPIO_ENABLE);
    gpio_put(ICE40_U301_GPIO_ENABLE, false);
    gpio_set_dir(ICE40_U301_GPIO_ENABLE, GPIO_OUT);
    ice40_load_retry(&cfg, u301_image, U301_IMAGE_SIZE, 3, &last, &last_failed);
    loaded_once = true;
    Serial.begin(115200);
}

void loop() {
    static char line[64];
    static size_t len = 0;

    while (Serial.available()) {
        const int c = Serial.read();
        if (c == '\n' || c == '\r') {
            line[len] = '\0';
            if (len) {
                handle_command(line);
            }
            len = 0;
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
}
