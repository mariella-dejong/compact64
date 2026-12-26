// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's hardware for the start-up state machine (sv_hw.h): its
// pins (pins.h), the clock synthesizer (Compact64Clock), U301's loader
// (Compact64Ice40, u301.c), a PIO edge counter for PHI0 and PHI2, and the
// hooks for the pieces that come later.

#include <Arduino.h>
#include <Compact64Clock.h>
#include <Compact64Ice40.h>

#include <stdarg.h>

#include "edge_count.pio.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/watchdog.h"
#include "pico/time.h"
#include "hw.h"
#include "pins.h"
#include "sv_hw.h"
#include "u301.h"

// u301.bin as a C array, made by firmware/build.sh (u301_image.py) in the
// build's output folder; it is not in the repository (#93).
#if __has_include("u301_image.h")
#include "u301_image.h"
#else
#error "u301_image.h is missing: build with firmware/build.sh supervisor, which makes it (firmware/README.md)"
#endif

// In the order of sv_out_t and sv_in_t (startup.h).
static const uint8_t out_pins[] = {
    SV_PIN_RESET_HOLD, SV_PIN_POWER_ON, SV_PIN_PLA_ENABLE, SV_PIN_RUN_U1401, SV_PIN_RUN_CIA1,
    SV_PIN_RUN_CIA2,   SV_PIN_LED_RDY,  SV_PIN_LED_ACT,    SV_PIN_LED_ERR,   SV_PIN_HEARTBEAT,
};
static const uint8_t in_pins[] = {
    SV_PIN_RESET_LINE, SV_PIN_PGOOD,     SV_PIN_CAN5V, SV_PIN_9V,
    SV_PIN_PLA_CDONE,  SV_PIN_RESET_REQ, SV_PIN_PHI0,  SV_PIN_PHI2,
};
static_assert(sizeof(out_pins) == SV_OUT_COUNT && sizeof(in_pins) == SV_IN_COUNT, "pin tables and startup.h differ");
static_assert(SV_OUT_HEARTBEAT == 9 && SV_IN_PHI2 == 7, "pin tables and startup.h differ");

static PIO count_pio = pio0;
static int count_sm = -1;
static uint count_offset;

static int clock_standard = C64CLOCK_STANDARD_DEFAULT;

// The last log lines, for `log`: the start-up runs before a terminal is
// open.
#define LOG_LINES 32
static char log_ring[LOG_LINES][120];
static unsigned log_next, log_count;

static void output(uint pin, bool level) {
    gpio_init(pin);  // SIO, input, output latch low
    gpio_put(pin, level);
    gpio_set_dir(pin, GPIO_OUT);
}

static void input(uint pin) {
    gpio_init(pin);
    gpio_disable_pulls(pin);
}

void hw_init(void) {
    // RP2350 erratum E9: GPIO11 and GPIO12 low first, so that U1602 leaves
    // the serial bus released (README, Serial port).
    output(SV_PIN_SER_CLK_IN, false);
    output(SV_PIN_SER_DATA_IN, false);
    // The safe state (startup.c sets it again in SV_BOOT): ~RESET held,
    // rails off, U301 in reset with its outputs off, controllers in reset.
    output(SV_PIN_RESET_HOLD, true);
    output(SV_PIN_POWER_ON, false);
    output(SV_PIN_PLA_ENABLE, false);
    output(SV_PIN_PLA_RESET, false);  // #86's loader takes it over
    output(SV_PIN_RUN_U1401, false);
    output(SV_PIN_RUN_CIA1, false);
    output(SV_PIN_RUN_CIA2, false);
    output(SV_PIN_LED_RDY, false);
    output(SV_PIN_LED_ACT, false);
    output(SV_PIN_LED_ERR, false);
    output(SV_PIN_HEARTBEAT, false);
    // Inputs, never driven, without pulls: the probes have their own
    // dividers or pull-ups, and GPIO1 and GPIO15 need them off (E9).
    for (unsigned i = 0; i < SV_IN_COUNT; i++) {
        input(in_pins[i]);
    }

    c64clock_bus_init(i2c0, 400000);

    count_sm = pio_claim_unused_sm(count_pio, true);
    count_offset = pio_add_program(count_pio, &edge_count_program);
}

void hw_set_standard(int standard) {
    clock_standard = standard;
}

int hw_standard(void) {
    return clock_standard;
}

uint32_t hw_phi0_hz(int standard) {
    const c64clock_frequencies_t *f = c64clock_frequencies((c64clock_standard_t)standard);
    return f ? f->phi0.hz : 0;
}

static repeating_timer_t watch_timer;

static bool watch_cb(repeating_timer_t *t) {
    sv_watch_tick(static_cast<sv_t *>(t->user_data));
    return true;
}

void hw_watch_start(sv_t *sv) {
    // A negative delay: from the start of one call to the next.
    add_repeating_timer_us(-(int64_t)SV_WATCH_TICK_US, watch_cb, sv, &watch_timer);
}

void hw_watchdog_start(void) {
    watchdog_enable(HW_WATCHDOG_MS, true);
}

void hw_watchdog_feed(void) {
    watchdog_update();
}

#define USB_PIECE 128u
static bool usb_stalled;
static uint32_t usb_dropped;

// The length of a line that snprintf() made in buf, from its return value. A
// line that was cut still ends with a newline, or the next would follow it on
// the same line.
static size_t line_length(char *buf, size_t size, int n) {
    if ((size_t)n < size) {
        return (size_t)n;
    }
    buf[size - 2] = '\n';
    return size - 1;
}

// Writes a whole line, or nothing.
static void usb_line(const char *text, size_t n, uint32_t wait_ms) {
    if (!Serial) {
        return;  // no terminal open: nothing is lost
    }
    const uint32_t t0 = millis();
    while (n) {
        const int room = Serial.availableForWrite();
        // A line longer than USB_PIECE goes out in pieces; arduino-pico's
        // CDC transmit buffer holds 256 bytes.
        const size_t need = n < USB_PIECE ? n : USB_PIECE;
        if (room > 0 && (size_t)room >= need) {
            const size_t w = Serial.write(reinterpret_cast<const uint8_t *>(text), need);
            text += w;
            n -= w;
            usb_stalled = false;
            if (w == need) {
                continue;
            }
        }
        if (usb_stalled || millis() - t0 >= wait_ms) {
            usb_stalled = true;
            usb_dropped++;
            return;
        }
    }
}

void hw_printf(const char *fmt, ...) {
    char line[256];
    va_list ap;
    va_start(ap, fmt);
    const int n = vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    if (n > 0) {
        usb_line(line, line_length(line, sizeof(line), n), HW_REPLY_WAIT_MS);
    }
}

uint32_t hw_usb_dropped(void) {
    return usb_dropped;
}

void hw_print_log(void) {
    const unsigned n = log_count < LOG_LINES ? log_count : LOG_LINES;
    for (unsigned i = 0; i < n; i++) {
        hw_watchdog_feed();  // a host that reads slowly may take 50 ms per line
        hw_printf("log %s\n", log_ring[(log_next + LOG_LINES - n + i) % LOG_LINES]);
    }
}

extern "C" {

uint32_t sv_hw_now_ms(void) {
    return millis();
}

void sv_hw_set(sv_out_t out, bool level) {
    gpio_put(out_pins[out], level);
}

bool sv_hw_get(sv_in_t in) {
    return gpio_get(in_pins[in]);
}

uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us) {
    pio_sm_set_enabled(count_pio, count_sm, false);
    pio_sm_config c = edge_count_program_get_default_config(count_offset);
    sm_config_set_in_pins(&c, in_pins[in]);
    pio_sm_init(count_pio, count_sm, count_offset, &c);
    pio_sm_exec(count_pio, count_sm, pio_encode_set(pio_x, 0));
    pio_sm_set_enabled(count_pio, count_sm, true);
    busy_wait_us(window_us);
    pio_sm_set_enabled(count_pio, count_sm, false);
    pio_sm_clear_fifos(count_pio, count_sm);
    pio_sm_exec(count_pio, count_sm, pio_encode_mov(pio_isr, pio_x));
    pio_sm_exec(count_pio, count_sm, pio_encode_push(false, false));
    return 0u - pio_sm_get(count_pio, count_sm);
}

static void log_report(const char *what, c64clock_error_t e, const c64clock_report_t &r) {
    char line[120];
    snprintf(line, sizeof(line), "%s result=%s reg=%u expected=0x%02x got=0x%02x mismatches=%u status=0x%02x lock_us=%lu",
             what, c64clock_error_name(e), r.reg, r.expected, r.got, r.mismatches, r.status,
             (unsigned long)r.lock_us);
    sv_hw_log(line);
}

sv_result_t sv_hw_clock_program(int standard) {
    hw_watchdog_feed();  // one attempt takes up to about 210 ms
    c64clock_report_t r;
    const c64clock_error_t e = c64clock_program(i2c0, (c64clock_standard_t)standard, &r);
    log_report("synth program", e, r);
    return e == C64CLOCK_OK ? SV_PASS : SV_FAIL;
}

sv_result_t sv_hw_clock_outputs(bool on) {
    c64clock_report_t r;
    const c64clock_error_t e = c64clock_set_outputs(i2c0, on, &r);
    log_report(on ? "synth outputs on" : "synth outputs off", e, r);
    return e == C64CLOCK_OK ? SV_PASS : SV_FAIL;
}

// U301 (#86, #257): the embedded u301.bin over SPI1, up to three attempts
// of about 15 ms each. On success PLA_RESET stays high.
static const ice40_config_t u301_cfg = ICE40_CONFIG_U301;
static sv_u301_t u301;

sv_result_t sv_hw_u301_load(void) {
    static_assert(ICE40_U301_GPIO_CRESET == SV_PIN_PLA_RESET && ICE40_U301_GPIO_CDONE == SV_PIN_PLA_CDONE &&
                      ICE40_U301_GPIO_ENABLE == SV_PIN_PLA_ENABLE,
                  "the loader's pins are the supervisor's");
    hw_watchdog_feed();  // three attempts take about 50 ms
    const sv_result_t r = sv_u301_load(&u301, &u301_cfg, u301_image, U301_IMAGE_SIZE);
    const ice40_result_t *l = &u301.last;
    char line[120];
    snprintf(line, sizeof(line), "u301 load %s attempts_failed=%u spi_hz=%lu dma=%d total_us=%lu cdone=%d build=%s",
             ice40_status_name(l->status), u301.failed, (unsigned long)l->spi_hz, l->dma ? 1 : 0,
             (unsigned long)l->total_us, ice40_cdone(&u301_cfg) ? 1 : 0, U301_BUILD_ID);
    sv_hw_log(line);
    return r;
}


// TODO(#229): ask U1401, U1501 and U1601 over I2C0 whether they are ready;
// SV_PENDING until all are, *which = the first that is not.
sv_result_t sv_hw_controllers_ready(unsigned *which) {
    *which = 0;
    return SV_SKIP;
}

// TODO(#52): ask U1401 which ROM images it holds and whether they are valid.
sv_result_t sv_hw_rom_check(unsigned *which) {
    *which = 0;
    return SV_SKIP;
}

// TODO(#53): compare the controllers' firmware versions with the manifest.
sv_result_t sv_hw_version_check(unsigned *which) {
    *which = 0;
    return SV_SKIP;
}

void sv_hw_log(const char *line) {
    snprintf(log_ring[log_next], sizeof(log_ring[0]), "t=%lu %s", (unsigned long)millis(), line);
    log_next = (log_next + 1) % LOG_LINES;
    log_count++;
    char out[128];
    const int n = snprintf(out, sizeof(out), "event %s\n", line);
    if (n > 0) {
        usb_line(out, line_length(out, sizeof(out), n), 0);
    }
}

}  // extern "C"

// For `status` (hw.h).
void hw_u301_info(hw_u301_info_t *info) {
    info->build_id = U301_BUILD_ID;
    info->cdone = ice40_cdone(&u301_cfg);
    info->loads = u301.loads;
    info->failures = u301.failures;
    info->attempts_failed = u301.failed;
    info->load_us = u301.last.total_us;
    info->status = u301.loads ? ice40_status_name(u301.last.status) : "none";
}
