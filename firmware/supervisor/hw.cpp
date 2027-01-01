// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's hardware for the start-up state machine (sv_hw.h): its
// pins (pins.h), the clock synthesizer (Compact64Clock), U301's loader
// (Compact64Ice40, u301.c), a PIO edge counter for PHI0 and PHI2, and the
// hooks for the pieces that come later. Also the brown-out detector, the
// reset reason, the settings in flash (#111) and the fault handler (#132).

#include <Arduino.h>
#include <Compact64Clock.h>
#include <Compact64Ice40.h>

#include <stdarg.h>

#include "controllers.h"
#include "drive.h"
#include "edge_count.pio.h"
#include "hardware/flash.h"
#include "hardware/gpio.h"
#include "hardware/i2c.h"
#include "hardware/pio.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/powman.h"
#include "hardware/sync.h"
#include "hardware/watchdog.h"
#include "pico/time.h"
#include "hw.h"
#include "link_bus.h"
#include "pico/multicore.h"
#include "pins.h"
#include "settings.h"
#include "sv_hw.h"
#include "tape_hw.h"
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

// ---- The link to the controllers (#229) ----

// c64link.h: 10 ms for a transfer of a few registers at 400 kHz, with the
// target's clock stretching. A question is two transfers, the register
// number and the answer, so it takes at most 20 ms. The watchdog (HW_WATCHDOG_MS) is fed before
// each transfer, as three controllers with all their tries can take longer
// than one pass of the main loop should.
#define LINK_TIMEOUT_US 10000u

// A target that lost its place in a transfer can hold SDA low: up to nine
// clocks let it finish its byte, then a STOP. The I2C block has to let go of
// the pins meanwhile; c64clock_bus_init() sets it up again.
static link_bus_t link_bus;

static void link_recover(void) {
    i2c_deinit(i2c0);
    static const uint8_t pins[] = {C64CLOCK_SDA_PIN, C64CLOCK_SCL_PIN};
    for (const uint pin : pins) {
        gpio_init(pin);  // input, output latch low: drive low or release
        gpio_pull_up(pin);
    }
    for (unsigned i = 0; i < 9 && !gpio_get(C64CLOCK_SDA_PIN); i++) {
        gpio_set_dir(C64CLOCK_SCL_PIN, GPIO_OUT);
        busy_wait_us_32(5);
        gpio_set_dir(C64CLOCK_SCL_PIN, GPIO_IN);
        busy_wait_us_32(5);
    }
    gpio_set_dir(C64CLOCK_SCL_PIN, GPIO_OUT);
    busy_wait_us_32(5);
    gpio_set_dir(C64CLOCK_SDA_PIN, GPIO_OUT);
    busy_wait_us_32(5);
    gpio_set_dir(C64CLOCK_SCL_PIN, GPIO_IN);
    busy_wait_us_32(5);
    gpio_set_dir(C64CLOCK_SDA_PIN, GPIO_IN);  // STOP
    busy_wait_us_32(5);
    c64clock_bus_init(i2c0, 400000);
}

void hw_link_failed(uint8_t addr, int n) {
    busy_wait_us_32(10);  // the STOP after an address without an answer
    const bool sda = gpio_get(C64CLOCK_SDA_PIN);
    const link_bus_action_t a = link_bus_failed(&link_bus, addr, n == PICO_ERROR_TIMEOUT, sda);
    if (a == LINK_BUS_FINE) {
        return;
    }
    link_recover();
    if (a == LINK_BUS_RECOVER_LOG) {
        char line[64];
        snprintf(line, sizeof(line), "link: 0x%02x %s, bus recovered", addr, sda ? "timeout" : "SDA held low");
        sv_hw_log(line);
    }
}

void hw_link_good(uint8_t addr) {
    link_bus_good(&link_bus, addr);
}

static int link_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) {
    hw_watchdog_feed();
    int n = i2c_write_timeout_us(i2c0, addr, &reg, 1, true, LINK_TIMEOUT_US);
    if (n == 1) {
        n = i2c_read_timeout_us(i2c0, addr, buf, len, false, LINK_TIMEOUT_US);
        if (n == (int)len) {
            hw_link_good(addr);
            return 0;
        }
    }
    hw_link_failed(addr, n);
    return -1;
}

static int link_write(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    uint8_t w[1 + CT_WRITE_MAX];
    if (len > CT_WRITE_MAX) {
        return -1;
    }
    w[0] = reg;
    memcpy(w + 1, buf, len);
    hw_watchdog_feed();
    const int n = i2c_write_timeout_us(i2c0, addr, w, len + 1, false, LINK_TIMEOUT_US);
    if (n == (int)len + 1) {
        return 0;
    }
    if (n == PICO_ERROR_TIMEOUT) {
        link_recover();
    }
    return -1;
}

static const ct_link_t controllers_link = {link_read, link_write, sv_hw_log};

// The last log lines, for `log`: the start-up runs before a terminal is
// open.
#define LOG_LINES 32
static char log_ring[LOG_LINES][120];
static unsigned log_next, log_count;

static void bod_init(void);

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

    bod_init();
    c64clock_bus_init(i2c0, 400000);

    count_sm = pio_claim_unused_sm(count_pio, true);
    count_offset = pio_add_program(count_pio, &edge_count_program);
}

// ---- Brown-out detector and reset reason (#111) ----

// POWMAN BOD watches the core supply DVDD (1.10 V from the RP2350's own
// regulator). The firmware keeps it on at its reset value, 0.946 V: the
// regulator holds DVDD until +3V3 is far below what the flash and the I/O
// need, so a higher level would not see a sagging +3V3 any earlier, and
// would only risk resets from load steps on DVDD. Set here in case
// anything before this firmware changed it.
#define HW_BOD_VSEL 0x0bu  // 0.946 V

static void bod_init(void) {
    powman_hw->bod = POWMAN_PASSWORD_BITS | (HW_BOD_VSEL << POWMAN_BOD_VSEL_LSB) | POWMAN_BOD_EN_BITS;
}

// ---- Settings in flash (#111) ----

// Two sectors at the end of the flash: the 4 KB that arduino-pico keeps for
// its EEPROM library (not used here) and the sector below it. The sketch
// is far below them; settings_ok says whether that holds.
extern "C" uint8_t _EEPROM_start;
extern "C" uint8_t __flash_binary_end;
extern "C" uint8_t _FS_start;
extern "C" uint8_t _FS_end;
static bool settings_ok;
static sv_store_t store;

static uint32_t slot_offset(unsigned slot) {
    return (uint32_t)((uintptr_t)&_EEPROM_start - XIP_BASE) - (1u - slot) * SV_FLASH_SLOT_SIZE;
}

static int f_read(void *, unsigned slot, uint32_t off, void *buf, size_t len) {
    memcpy(buf, (const void *)(XIP_BASE + slot_offset(slot) + off), len);
    return 0;
}

// Set by the fault handler on core 1; core 0 then holds core 1 in reset
// before it writes the flash, as the handler's loop runs from flash.
static volatile bool core1_faulted;
#if SV_DRIVE
static bool core1_stopped;
#endif
static sv_t *watch_sv;  // from hw_watch_start()

bool hw_core1_faulted(void) {
    return core1_faulted;
}

// While the flash erases or programs, nothing may run from it. Core 1 (the
// virtual drive) goes on from RAM and keeps answering the bus
// (drive_flash_hold); after a fault on core 1 it is held in reset instead.
// Then interrupts off on this core, which also stops the rail watch: a
// sector erase takes about 45 ms, at most 400 ms. The Datasette's DMA
// interrupt stops too, so this first waits until the tape plays on by itself
// for worst_us (tape_hw.h, #100). False: no write.
static bool flash_begin(uint32_t worst_us) {
    if (!tape_hw_flash_wait(worst_us)) {
        return false;
    }
    if (watch_sv && !sv_flash_write_allowed(watch_sv)) {
        return false;  // a rail dropped since the save began
    }
#if SV_DRIVE
    if (core1_faulted && !core1_stopped) {
        multicore_reset_core1();
        core1_stopped = true;
        sv_hw_log("core 1 held in reset after its fault, for a flash write");
    }
    if (!core1_stopped && !drive_flash_hold(true, 10)) {
        sv_hw_log("flash write skipped: core 1 did not answer");
        return false;
    }
#endif
    hw_watchdog_feed();  // an erase takes up to 400 ms of the 500 ms
    noInterrupts();
    return true;
}

static void flash_end(void) {
    interrupts();
#if SV_DRIVE
    if (!core1_stopped) {
        (void)drive_flash_hold(false, 0);
    }
#endif
}

static int f_erase(void *, unsigned slot) {
    if (!flash_begin(SV_TAPE_ERASE_US)) {
        return -1;
    }
    flash_range_erase(slot_offset(slot), SV_FLASH_SLOT_SIZE);
    flash_end();
    return 0;
}

// Also checks the rails before each page: the rail watch could not run
// during the erase, and a rail that dropped then stops the save here (the
// store keeps the previous copy, see settings.h).
static int f_program(void *, unsigned slot, uint32_t off, const void *data, size_t len) {
    if (len != SV_FLASH_PAGE || off % SV_FLASH_PAGE) {
        return -1;
    }
    if (!flash_begin(SV_TAPE_PROGRAM_US)) {
        return -1;
    }
    flash_range_program(slot_offset(slot) + off, (const uint8_t *)data, len);
    flash_end();
    return 0;
}

static const sv_flash_t flash_if = {nullptr, f_read, f_erase, f_program};

void hw_settings_load(sv_settings_t *s) {
    // The sketch, and a filesystem if a board menu gives arduino-pico one
    // (_FS_start to _FS_end, right below _EEPROM_start), must end below
    // the two sectors.
    settings_ok = (uintptr_t)&__flash_binary_end <= XIP_BASE + slot_offset(0) &&
                  (&_FS_start == &_FS_end || (uintptr_t)&_FS_end <= XIP_BASE + slot_offset(0));
    if (!settings_ok) {
        sv_settings_default(s);
        sv_hw_log("settings: the firmware reaches into the settings sectors; defaults");
        return;
    }
    const int slot = sv_store_load(&store, &flash_if);
    *s = store.cur;
    char line[80];
    snprintf(line, sizeof(line), "settings slot=%d seq=%lu standard=%u drive=%u", slot, (unsigned long)store.seq,
             s->standard, s->drive_device);
    sv_hw_log(line);
}

int hw_settings_save(const sv_settings_t *s) {
    return settings_ok ? sv_store_save(&store, s) : -3;
}

void hw_settings_info(int *slot, uint32_t *seq) {
    *slot = store.slot;
    *seq = store.seq;
}

// ---- Fault handler (#132) ----

// A HardFault, and with it the SDK's panic() (its breakpoint escalates to
// one without a debugger), ends here. The state machine no longer watches
// the rails, so everything goes off in the order of shut_down(), ERR and
// the heartbeat stay on, and the reset button restarts the supervisor.
// Only register writes: no I2C, no USB, no flash writes.
extern "C" void isr_hardfault(void) {
    gpio_put(SV_PIN_SER_CLK_IN, false);  // release the serial bus
    gpio_put(SV_PIN_SER_DATA_IN, false);
    gpio_set_function(SV_PIN_SER_CLK_IN, GPIO_FUNC_SIO);  // the emulated 1541 has them on a PIO (drive_1541.cpp)
    gpio_set_function(SV_PIN_SER_DATA_IN, GPIO_FUNC_SIO);
    if (get_core_num() == 1) {
        // The virtual drive's core: core 0 still watches the system, and
        // holds this core in reset before it writes the flash.
        core1_faulted = true;
        for (;;) {
            __wfe();
        }
    }
    bool out[SV_OUT_COUNT];
    sv_panic_levels(out);
    static const sv_out_t order[] = {
        SV_OUT_RESET_HOLD, SV_OUT_PLA_ENABLE, SV_OUT_RUN_U1401, SV_OUT_RUN_CIA1, SV_OUT_RUN_CIA2,
        SV_OUT_POWER_ON,   SV_OUT_LED_RDY,    SV_OUT_LED_ACT,   SV_OUT_LED_ERR,  SV_OUT_HEARTBEAT,
    };
    static_assert(sizeof(order) / sizeof(order[0]) == SV_OUT_COUNT, "every output");
    for (sv_out_t o : order) {
        gpio_put(out_pins[o], out[o]);
    }
    // After the outputs, and with the watchdog still on: this waits for core 1
    // without a limit.
    multicore_reset_core1();
    gpio_put(SV_PIN_SER_CLK_IN, false);  // core 1 may have pulled them again
    gpio_put(SV_PIN_SER_DATA_IN, false);
    // The watchdog would restart the supervisor, and with it the system,
    // again and again if the fault comes back: stay off until the button.
    hw_clear_bits(&watchdog_hw->ctrl, WATCHDOG_CTRL_ENABLE_BITS);
    uint32_t t_press = 0;
    bool pressed = false;
    for (;;) {
        if (!gpio_get(SV_PIN_RESET_REQ)) {
            pressed = false;
        } else if (!pressed) {
            pressed = true;
            t_press = time_us_32();
        } else if (time_us_32() - t_press >= 20000) {
            watchdog_reboot(0, 0, 0);
        }
    }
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
    watch_sv = sv;
    // A negative delay: from the start of one call to the next.
    if (!add_repeating_timer_us(-(int64_t)SV_WATCH_TICK_US, watch_cb, sv, &watch_timer)) {
        panic("no timer for the rail watch");  // never run without it
    }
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

static const char *check_result(sv_result_t r) {
    return r == SV_PASS ? "ok" : "failed";
}

void hw_ask_controllers(uint8_t run, bool stubs) {
    unsigned which;
    sleep_ms(CT_POLL_MS);  // ct_ready() would give an older answer
    const sv_result_t ready = ct_ready(&controllers_link, run, millis(), &which);
    const sv_result_t versions = ct_versions(&controllers_link, run, &which);
    const char *const roms =
        run & SV_RUN_U1401 ? check_result(ct_roms(&controllers_link, stubs, &which)) : "not-asked";
    hw_printf("controllers ready=%s versions=%s roms=%s bus_recoveries=%lu\n", check_result(ready),
              check_result(versions), roms, (unsigned long)link_bus.recoveries);
}

void hw_clear_ram_now(uint32_t timeout_ms) {
    const uint32_t t0 = millis();
    sv_result_t r = ct_clear_ram(&controllers_link, true, t0, timeout_ms);
    while (r == SV_PENDING && millis() - t0 < timeout_ms) {
        hw_watchdog_feed();
        sleep_ms(1);
        const uint32_t t = millis() - t0;
        r = ct_clear_ram(&controllers_link, false, t0 + t, t < timeout_ms ? timeout_ms - t : 0);
    }
    hw_printf("controllers clear=%s after_ms=%lu\n", check_result(r), (unsigned long)(millis() - t0));
}

extern "C" {

sv_boot_reason_t sv_hw_boot_reason(void) {
    const uint32_t r = powman_hw->chip_reset;
    if (r & POWMAN_CHIP_RESET_HAD_GLITCH_DETECT_BITS) {
        return SV_BOOT_GLITCH;
    }
    if (r & POWMAN_CHIP_RESET_HAD_BOR_BITS) {
        return SV_BOOT_BROWN_OUT;
    }
    if (r & POWMAN_CHIP_RESET_HAD_POR_BITS) {
        return SV_BOOT_POWER_ON;
    }
    if (r & POWMAN_CHIP_RESET_HAD_RUN_LOW_BITS) {
        return SV_BOOT_RUN_PIN;
    }
    if (r & (POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_PSM_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_SWCORE_BITS |
             POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_BITS | POWMAN_CHIP_RESET_HAD_WATCHDOG_RESET_POWMAN_ASYNC_BITS)) {
        return SV_BOOT_WATCHDOG;
    }
    if (r & (POWMAN_CHIP_RESET_HAD_DP_RESET_REQ_BITS | POWMAN_CHIP_RESET_HAD_RESCUE_BITS |
             POWMAN_CHIP_RESET_HAD_HZD_SYS_RESET_REQ_BITS)) {
        return SV_BOOT_DEBUGGER;
    }
    return SV_BOOT_UNKNOWN;
}

// Cold reset (#88, controllers.c), unless the bring-up options keep U1401 in
// reset.
sv_result_t sv_hw_clear_ram(bool start, uint32_t left_ms) {
    if (!gpio_get_out_level(SV_PIN_RUN_U1401)) {
        return SV_SKIP;
    }
    return ct_clear_ram(&controllers_link, start, millis(), left_ms);
}

uint32_t sv_hw_activity(void) {
#if SV_DRIVE
    return drive_activity();
#else
    return 0;
#endif
}

uint32_t sv_hw_now_ms(void) {
    return millis();
}

void sv_hw_set(sv_out_t out, bool level) {
    gpio_put(out_pins[out], level);
}

bool sv_hw_get(sv_in_t in) {
    return gpio_get(in_pins[in]);
}

// The raw interrupt register keeps a falling edge until it is written with a 1,
// also with no interrupt enabled, as here. Both cores share it: core 1
// (drive.cpp) reads this bit too, but only core 0 clears it, and then tells
// core 1 (drive_reset.h). gpio_acknowledge_irq() writes only the bit of this
// pin's falling edge; the other pins in the register are left alone.
bool sv_hw_reset_fell(bool clear) {
    const uint32_t bit = (uint32_t)GPIO_IRQ_EDGE_FALL << (4u * (SV_PIN_RESET_LINE % 8u));
    const bool fell = (io_bank0_hw->intr[SV_PIN_RESET_LINE / 8u] & bit) != 0;
    if (fell && clear) {
#if SV_DRIVE
        const uint32_t irq = save_and_disable_interrupts();
#endif
        gpio_acknowledge_irq(SV_PIN_RESET_LINE, GPIO_IRQ_EDGE_FALL);
#if SV_DRIVE
        // A read of the register comes back only after the write has reached it.
        (void)io_bank0_hw->intr[SV_PIN_RESET_LINE / 8u];
        drive_reset_taken();
        restore_interrupts(irq);
#endif
    }
    return fell;
}

uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us) {
    pio_sm_set_enabled(count_pio, count_sm, false);
    pio_sm_config c = edge_count_program_get_default_config(count_offset);
    sm_config_set_in_pins(&c, in_pins[in]);
    pio_sm_init(count_pio, count_sm, count_offset, &c);
    pio_sm_exec(count_pio, count_sm, pio_encode_set(pio_x, 0));
    // Interrupts stay on for the rail watch, so one of them (USB) can make the
    // window longer. Measure it, and scale the count to window_us.
    uint32_t irq = save_and_disable_interrupts();
    pio_sm_set_enabled(count_pio, count_sm, true);
    const uint32_t t0 = time_us_32();
    restore_interrupts(irq);
    busy_wait_us(window_us);
    irq = save_and_disable_interrupts();
    pio_sm_set_enabled(count_pio, count_sm, false);
    const uint32_t took = time_us_32() - t0;
    restore_interrupts(irq);
    pio_sm_clear_fifos(count_pio, count_sm);
    pio_sm_exec(count_pio, count_sm, pio_encode_mov(pio_isr, pio_x));
    pio_sm_exec(count_pio, count_sm, pio_encode_push(false, false));
    const uint32_t edges = 0u - pio_sm_get(count_pio, count_sm);
    return took ? (uint32_t)(((uint64_t)edges * window_us + took / 2u) / took) : edges;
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
    if (on && e != C64CLOCK_OK) {
        link_recover();  // for the next attempt
    }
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

// U1401, U1501 and U1601 over the link (#229, controllers.c).
sv_result_t sv_hw_controllers_ready(uint8_t run, unsigned *which) {
    return ct_ready(&controllers_link, run, millis(), which);
}

// U1401's ROM images (#52, controllers.c).
sv_result_t sv_hw_rom_check(bool stubs, unsigned *which) {
    return ct_roms(&controllers_link, stubs, which);
}

// The controllers' firmware against c64versions.h (#53, controllers.c).
sv_result_t sv_hw_version_check(uint8_t run, unsigned *which) {
    return ct_versions(&controllers_link, run, which);
}

// The CIA controllers' TOD clocks (#293, controllers.c).
void sv_hw_controller_settings(uint8_t run, int standard) {
    (void)ct_settings(&controllers_link, run, standard == C64CLOCK_NTSC);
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
