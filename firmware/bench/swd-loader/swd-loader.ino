// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bench test of Compact64Swd (#343): writes the flash of a second RP2350
// board over SWD, as the supervisor will do with U1401, U1501 and U1601.
// For a WeAct RP2350B board, on the supervisor's pins for U1401;
// bench/README.md has the wiring. swd_load.py sends the image.
//
// The target is left alone until a command needs it: RUN, SWCLK and SWDIO
// are inputs after the start, and again after every `run`.
//
// Commands (one per line):
//   info               firmware, pins, half a clock in ns
//   half <ns>          half an SWCLK period, 20 to 10000 (default 1000)
//   connect [n]        resets the target with RUN and connects, n times:
//                      DPIDR, CPUID and the chip's ID
//   ram [n]            writes and reads back n KB (default 64) of its RAM
//   write <size>       writes the image: answers `need <offset> <n>`, and
//                      wants these n bytes as they are, until `write ok`
//                      or `write error`
//   read <addr> <n>    n words (at most 1024) of its memory in hex; after
//                      `connect` or `ram`
//   hold               RUN low
//   run                lets go of SWD and restarts the target with RUN

#include <c64swd.h>
#include <c64swd_flash.h>
#include <initializer_list>
#include <stdlib.h>
#include <string.h>

#include "hardware/clocks.h"
#include "hardware/gpio.h"

#if __has_include("swd_flash.h")
#include "swd_flash.h"
#else
#error "swd_flash.h is missing: build with firmware/build.sh swd-loader, which makes it (firmware/README.md)"
#endif

// As on the supervisor for U1401.
static const uint PIN_RUN = 17, PIN_SWCLK = 18, PIN_SWDIO = 19;

static const uint32_t RAM = 0x20000000u, RAM_KB_MAX = 256;
static const uint32_t CPUID = 0xE000ED00u, CHIP_ID = 0x40000000u;  // SYSINFO

static c64swd_t swd;
static uint32_t half_ns = 1000, half_cycles;
static bool connected;

// ---- Pins ----

static inline void half() { busy_wait_at_least_cycles(half_cycles); }

static void set_half(uint32_t ns) {
    half_ns = ns;
    half_cycles = (uint32_t)(((uint64_t)ns * clock_get_hz(clk_sys) + 999999999u) / 1000000000u);
}

static void pin_write(void *, uint32_t bits, unsigned n) {
    for (unsigned i = 0; i < n; i++) {
        gpio_put(PIN_SWDIO, bits >> i & 1u);
        half();
        gpio_put(PIN_SWCLK, true);  // the target samples here
        half();
        gpio_put(PIN_SWCLK, false);
    }
}

static uint32_t pin_read(void *, unsigned n) {
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        half();
        v |= (uint32_t)gpio_get(PIN_SWDIO) << i;
        gpio_put(PIN_SWCLK, true);  // the target changes SWDIO after this edge
        half();
        gpio_put(PIN_SWCLK, false);
    }
    return v;
}

static void pin_drive(void *, bool on) { gpio_set_dir(PIN_SWDIO, on); }
static uint32_t pin_millis(void *) { return millis(); }

static void pins_take() {
    gpio_put(PIN_SWCLK, false);
    gpio_set_dir(PIN_SWCLK, GPIO_OUT);
}

static void pins_release() {
    gpio_set_dir(PIN_SWDIO, GPIO_IN);
    gpio_set_dir(PIN_SWCLK, GPIO_IN);
    connected = false;
}

// RUN is only ever pulled low: the target's board has its pull-up.
static void run_low(bool low) { gpio_set_dir(PIN_RUN, low ? GPIO_OUT : GPIO_IN); }

static void restart_target() {
    connected = false;
    run_low(true);
    delay(10);
    run_low(false);
    delay(10);
}

// ---- Commands ----

static void print_stats() {
    Serial.printf(" waits=%lu faults=%lu parity=%lu", (unsigned long)swd.waits, (unsigned long)swd.faults,
                  (unsigned long)swd.parity_errors);
}

static bool connect_once(bool print) {
    uint32_t cpuid = 0, chip = 0;
    restart_target();
    pins_take();
    const char *step = "connect";
    c64swd_error_t e = c64swd_connect(&swd);
    if (!e) {
        step = "rescue";
        e = c64swd_rescue(&swd);
    }
    if (!e) {
        step = "halt";
        e = c64swd_halt(&swd, 0);
    }
    if (!e) {
        e = c64swd_halt(&swd, 1);
    }
    if (!e) {
        step = "read";
        e = c64swd_read32(&swd, CPUID, &cpuid);
    }
    if (!e) {
        e = c64swd_read32(&swd, CHIP_ID, &chip);
    }
    connected = !e;
    if (e) {
        Serial.printf("connect error step=%s: %s dpidr=%08lx swdio=%d\n", step, c64swd_error_name(e),
                      (unsigned long)swd.dpidr, gpio_get(PIN_SWDIO) ? 1 : 0);
    } else if (print) {
        Serial.printf("connect ok dpidr=%08lx cpuid=%08lx chip_id=%08lx\n", (unsigned long)swd.dpidr,
                      (unsigned long)cpuid, (unsigned long)chip);
    }
    return !e;
}

static void connect(unsigned n) {
    unsigned ok = 0;
    c64swd_pins_t pins = swd.pins;
    c64swd_init(&swd, &pins);
    for (unsigned i = 0; i < n; i++) {
        ok += connect_once(i == 0);
    }
    Serial.printf("summary connects=%u ok=%u", n, ok);
    print_stats();
    Serial.println();
}

static void ram_test(uint32_t kb) {
    static uint32_t out[256], in[256];
    if (!connected && !connect_once(true)) {
        return;
    }
    uint32_t wrong = 0, x = micros() | 1u, write_us = 0, read_us = 0;
    const uint32_t seed = x;
    c64swd_error_t e = C64SWD_OK;
    // All of it first, then the check: a wrong address shows too.
    for (int pass = 0; pass < 2 && !e; pass++) {
        x = seed;
        for (uint32_t k = 0; k < kb && !e; k++) {
            for (uint32_t &w : out) {
                x ^= x << 13, x ^= x >> 17, x ^= x << 5;
                w = x;
            }
            const uint32_t t0 = micros();
            if (pass == 0) {
                e = c64swd_write(&swd, RAM + 1024u * k, out, 256);
                write_us += micros() - t0;
            } else {
                e = c64swd_read(&swd, RAM + 1024u * k, in, 256);
                read_us += micros() - t0;
                for (unsigned i = 0; i < 256 && !e; i++) {
                    wrong += in[i] != out[i];
                }
            }
        }
    }
    Serial.printf("ram %s kb=%lu wrong_words=%lu write_us=%lu read_us=%lu", e ? c64swd_error_name(e) : wrong ? "WRONG" : "ok",
                  (unsigned long)kb, (unsigned long)wrong, (unsigned long)write_us, (unsigned long)read_us);
    print_stats();
    Serial.println();
}

static bool image_read(void *, uint32_t offset, void *buf, uint32_t n) {
    Serial.printf("need %lu %lu\n", (unsigned long)offset, (unsigned long)n);
    Serial.setTimeout(3000);
    return Serial.readBytes((char *)buf, n) == n;
}

// Where core 0 is, and why it stopped. Halts it.
static void print_core() {
    static const struct {
        const char *name;
        uint32_t reg;
    } REGS[] = {{"r0", 0}, {"r1", 1}, {"r4", 4}, {"r5", 5}, {"sp", 13}, {"lr", 14}, {"pc", 15}, {"xpsr", 16}, {"msplim", 28}, {"control_masks", 20}};
    static const struct {
        const char *name;
        uint32_t addr;
    } WORDS[] = {{"dhcsr", 0xE000EDF0u}, {"cfsr", 0xE000ED28u}, {"hfsr", 0xE000ED2Cu}, {"dfsr", 0xE000ED30u},
                 {"mmfar", 0xE000ED34u}, {"bfar", 0xE000ED38u}, {"sfsr", 0xE000EDE4u}, {"mpu_ctrl", 0xE000ED94u},
                 {"cpacr", 0xE000ED88u}, {"vtor", 0xE000ED08u}, {"ready", SWF_MAILBOX}, {"result", SWF_MAILBOX + 24}};
    Serial.print("core0");
    uint32_t v = 0;
    for (const auto &w : WORDS) {  // DHCSR first: before the halt
        const c64swd_error_t e = c64swd_read32(&swd, w.addr, &v);
        Serial.printf(" %s=%08lx%s", w.name, (unsigned long)v, e ? "!" : "");
    }
    Serial.printf("\ncore0 halt: %s", c64swd_error_name(c64swd_halt(&swd, 0)));
    for (const auto &r : REGS) {
        c64swd_error_t e = c64swd_write32(&swd, 0xE000EDF4u, r.reg);  // DCRSR
        if (!e) {
            e = c64swd_read32(&swd, 0xE000EDF8u, &v);  // DCRDR
        }
        Serial.printf(" %s=%08lx%s", r.name, (unsigned long)v, e ? "!" : "");
    }
    Serial.println();
}

static void write_flash(uint32_t size) {
    c64swd_flash_t f;
    c64swd_pins_t pins = swd.pins;
    c64swd_init(&swd, &pins);
    const c64swd_image_t image = {nullptr, size, image_read, nullptr};
    restart_target();
    pins_take();
    const uint32_t t0 = millis();
    c64swd_flash_error_t e = c64swd_flash_begin(&f, &swd, swd_flash_program, SWD_FLASH_WORDS);
    const uint32_t t1 = millis();
    if (!e) {
        e = c64swd_flash_write(&f, &image);
    }
    const uint32_t t2 = millis();
    if (e == C64SWD_FLASH_PROGRAM) {
        print_core();
    }
    c64swd_flash_end(&f);
    if (e) {
        Serial.printf("write error: %s swd=%s result=%lu addr=%08lx", c64swd_flash_error_name(e), c64swd_error_name(f.link),
                      (unsigned long)f.result, (unsigned long)f.addr);
    } else {
        Serial.printf("write ok size=%lu begin_ms=%lu write_ms=%lu", (unsigned long)size, (unsigned long)(t1 - t0),
                      (unsigned long)(t2 - t1));
    }
    print_stats();
    Serial.println();
    // The target keeps running the flash program: `run` starts the image.
    pins_release();
}

static void read_words(uint32_t addr, uint32_t n) {
    static uint32_t w[1024];
    if (!connected) {
        Serial.println("error read: connect first");
        return;
    }
    const c64swd_error_t e = c64swd_read(&swd, addr, w, n);
    if (e) {
        Serial.printf("read error: %s\n", c64swd_error_name(e));
        return;
    }
    for (uint32_t i = 0; i < n; i++) {
        if (i % 8 == 0) {
            Serial.printf("%s%08lx:", i ? "\n" : "", (unsigned long)(addr + 4u * i));
        }
        Serial.printf(" %08lx", (unsigned long)w[i]);
    }
    Serial.println("\nread ok");
}

static void handle_command(char *line) {
    const char *cmd = strtok(line, " \t"), *a = strtok(nullptr, " \t"), *b = strtok(nullptr, " \t");
    if (!cmd) {
        return;
    }
    const uint32_t n = a ? strtoul(a, nullptr, 0) : 0, m = b ? strtoul(b, nullptr, 0) : 0;
    if (!strcmp(cmd, "info")) {
        Serial.printf("info firmware=swd-loader sys_hz=%lu run=%u swclk=%u swdio=%u half_ns=%lu program_bytes=%u\n",
                      (unsigned long)rp2040.f_cpu(), PIN_RUN, PIN_SWCLK, PIN_SWDIO, (unsigned long)half_ns,
                      (unsigned)SWD_FLASH_WORDS * 4u);
        Serial.printf("info levels run=%d swclk=%d swdio=%d\n", gpio_get(PIN_RUN) ? 1 : 0, gpio_get(PIN_SWCLK) ? 1 : 0,
                      gpio_get(PIN_SWDIO) ? 1 : 0);
    } else if (!strcmp(cmd, "half") && n >= 20 && n <= 10000) {
        set_half(n);
        Serial.println("ok");
    } else if (!strcmp(cmd, "connect")) {
        connect(n ? n : 1);
    } else if (!strcmp(cmd, "ram") && n <= RAM_KB_MAX) {
        ram_test(n ? n : 64);
    } else if (!strcmp(cmd, "write") && n) {
        write_flash(n);
    } else if (!strcmp(cmd, "read") && a && m >= 1 && m <= 1024) {
        read_words(n, m);
    } else if (!strcmp(cmd, "hold")) {
        pins_release();
        run_low(true);
        Serial.println("ok");
    } else if (!strcmp(cmd, "run")) {
        pins_release();
        restart_target();
        Serial.println("ok");
    } else {
        Serial.println("error: info, half <ns>, connect [n], ram [kb], write <size>, read <addr> <n>, hold, run");
    }
}

void setup() {
    for (const uint pin : {PIN_RUN, PIN_SWCLK, PIN_SWDIO}) {
        gpio_init(pin);  // an input, low once it is an output
        gpio_disable_pulls(pin);
    }
    gpio_pull_up(PIN_SWDIO);  // a missing target reads ones
    set_half(half_ns);
    static const c64swd_pins_t pins = {nullptr, pin_write, pin_read, pin_drive, pin_millis, nullptr};
    c64swd_init(&swd, &pins);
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
                len = 0;
                handle_command(line);
            }
        } else if (len < sizeof(line) - 1) {
            line[len++] = (char)c;
        }
    }
}
