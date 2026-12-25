// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the RAM and ROM controller (U1401, RP2354B, #11).
//
// This first version is the bench build for #159: it fills RAM, colour RAM
// and the ROM image array from the test pattern shared with the exerciser and
// reports over USB serial. On the board, U1401 has no USB; loading the ROM
// images from the EEPROM (U1403) and the I2C link to the supervisor come
// later.
//
// Core 0: setup, serial commands, heartbeat. Core 1: the bus loop (bus.c).

#include <Compact64Bus.h>

#include "bus.h"
#ifndef U1401_LINK
#define U1401_LINK 1  // the supervisor's I2C link (#229)
#endif
#if U1401_LINK
#include <c64link.h>
#endif
#ifndef U1401_LOAD
#define U1401_LOAD U1401_LINK  // the direct RAM load on the link (#97)
#endif
#if U1401_LOAD
#include <c64load.h>
#include <c64load_bench.h>
#include "hardware/sync.h"
#include "hardware/timer.h"
#endif
// The firmware version in the link's VERSION and MINOR registers.
#define U1401_VERSION_MAJOR 0
#define U1401_VERSION_MINOR 1
#include "hardware/structs/sio.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/vreg.h"

C64BUS_CORE_VOLTAGE()

static volatile bool bus_ready = false;
static uint32_t pattern_seed = 1;

static void fill_memory(uint32_t seed) {
    c64bench_fill(seed, bus_ram, bus_color, bus_rom);
    bus_rebuild_tables();
    pattern_seed = seed;
}

#if U1401_LOAD
// The direct RAM load (#97, Compact64Load): the link's block registers 0x20
// to 0x23. The handlers run in I2C0's interrupt on core 0 and only check
// and stage; load_poll() in loop() does the commit into bus_ram and the
// VIC-II's table (bus_poke). Core 1's bus loop is not touched.
static uint8_t load_stage[C64LOAD_STAGE_SIZE];
static c64load_t load;

static uint8_t load_peek(void *, uint16_t a) {
    return bus_ram[a];
}

static void load_poke(void *, uint16_t a, uint8_t v) {
    bus_poke(a, v);
}

static void load_poke_block(void *, uint16_t a, const uint8_t *src, uint32_t n) {
    bus_poke_block(a, src, n);
}

static uint32_t load_micros(void *) {
    return time_us_32();
}

static uint32_t load_lock(void *) {
    return save_and_disable_interrupts();
}

static void load_unlock(void *, uint32_t saved) {
    restore_interrupts(saved);
}

static void load_block(uint8_t reg, const uint8_t *data, size_t len, uint8_t) {
    c64load_block(&load, reg, data, len, millis());
}

static uint8_t load_read(uint8_t reg, uint32_t index) {
    return c64load_read(&load, reg, index);
}

static void load_start() {
    c64load_config_t cfg;
    c64load_default_config(&cfg);
    cfg.peek = load_peek;
    cfg.poke = load_poke;
    cfg.poke_block = load_poke_block;
    cfg.micros = load_micros;
    cfg.lock = load_lock;
    cfg.unlock = load_unlock;
    cfg.stage = load_stage;
    c64load_init(&load, &cfg);
}

// loadstress (#268): 0 off, 1 RAM, 2 the staging buffer only, 3 whole commits.
static uint32_t stress_mode, stress_left, stress_done, stress_worst_us;
static c64load_bench_t load_bench;

static void print_stress() {
    static const char *const modes[] = {"off", "ram", "scratch", "commit"};
    Serial.printf("loadstress mode=%s passes=%lu left=%lu worst_pass_us=%lu\n", modes[stress_mode],
                  (unsigned long)stress_done, (unsigned long)stress_left, (unsigned long)stress_worst_us);
}

static void stress_pass() {
    if (!stress_mode) {
        return;
    }
    const uint32_t t1 = time_us_32();
    if (stress_mode == 3) {
        // Its time is commit_us in `load`; a pass here is one step of it.
        if (!c64load_bench_step(&load_bench, &load, millis())) {
            return;
        }
    } else if (stress_mode == 1) {
        bus_poke_block(0, (const uint8_t *)bus_ram, C64_RAM_SIZE);
    } else {
        volatile uint8_t *const st = load_stage;
        for (uint32_t a = 0; a < C64LOAD_STAGE_SIZE; a++) {
            const uint8_t v = st[a];
            st[a] = v;
            st[a ^ 0x8000u] = st[a ^ 0x8000u];
        }
    }
    const uint32_t dt = time_us_32() - t1;
    stress_worst_us = dt > stress_worst_us ? dt : stress_worst_us;
    stress_done++;
    if (stress_left && !--stress_left) {
        stress_mode = 0;
    }
}

static void print_load() {
    const c64load_stats_t &s = load.stats;
    Serial.printf("load state=%u session=%u next=%u error=%u ready=%d begins=%lu chunks=%lu chunk_errors=%lu "
                  "commits=%lu raw_commits=%lu errors=%lu status_reads=%lu peeks=%lu refused=%lu commit_us=%lu "
                  "commit_us_max=%lu copy_us=%lu copy_us_max=%lu\n",
                  load.state, load.session, load.next, load.error, load.ready, (unsigned long)s.begins,
                  (unsigned long)s.chunks, (unsigned long)s.chunk_errors, (unsigned long)s.commits,
                  (unsigned long)s.raw_commits, (unsigned long)s.errors, (unsigned long)s.status_reads,
                  (unsigned long)s.peeks, (unsigned long)s.refused, (unsigned long)s.commit_us,
                  (unsigned long)s.commit_us_max, (unsigned long)s.copy_us, (unsigned long)s.copy_us_max);
}
#endif

static void print_stats() {
    Serial.printf("stats ram_write=%lu rom_read=%lu color_read=%lu color_write=%lu\n",
                  (unsigned long)bus_stats.ram_write, (unsigned long)bus_stats.rom_read,
                  (unsigned long)bus_stats.color_read, (unsigned long)bus_stats.color_write);
}

static void print_info() {
    Serial.printf("info firmware=u1401-bench sys_hz=%lu vreg=%u seed=%lu aecsettle=%lu trace_pins=%d\n",
                  (unsigned long)rp2040.f_cpu(), (unsigned)vreg_get_voltage(), (unsigned long)pattern_seed,
                  (unsigned long)bus_aec_settle, BUS_TRACE_PINS);
}

static void handle_command(char *line) {
    char *cmd = strtok(line, " \t");
    char *arg = strtok(nullptr, " \t");
    if (!cmd) {
        return;
    }
    if (!strcmp(cmd, "stats")) {
        print_stats();
    } else if (!strcmp(cmd, "clear")) {
        // Core 1 may count while this runs; the bench clears between runs.
        memset((void *)&bus_stats, 0, sizeof(bus_stats));
        Serial.println("ok");
    } else if (!strcmp(cmd, "fill")) {
        fill_memory(arg ? strtoul(arg, nullptr, 0) : 1);
        Serial.println("ok");
    } else if (!strcmp(cmd, "sync")) {
        bus_set_sync_bypass(arg && !strcmp(arg, "bypass"));
        Serial.println("ok");
    } else if (!strcmp(cmd, "aecsettle") && arg) {
        bus_aec_settle = strtoul(arg, nullptr, 0);
        Serial.println("ok");
    } else if (!strcmp(cmd, "peek") && arg) {
        const uint32_t a = strtoul(arg, nullptr, 0) & 0xFFFFu;
        Serial.printf("peek addr=0x%04lx ram=0x%02x color=0x%x\n", (unsigned long)a, bus_ram[a],
                      bus_color[a & (C64_COLOR_SIZE - 1u)]);
    } else if (!strcmp(cmd, "drive") && arg) {
        // Drive strength (mA) and slew of D0 to D7 and COLORD0 to COLORD3.
        const char *slew = strtok(nullptr, " \t");
        const unsigned ma = strtoul(arg, nullptr, 0);
        const enum gpio_drive_strength s = ma >= 12 ? GPIO_DRIVE_STRENGTH_12MA
                                         : ma >= 8 ? GPIO_DRIVE_STRENGTH_8MA
                                         : ma >= 4 ? GPIO_DRIVE_STRENGTH_4MA
                                                   : GPIO_DRIVE_STRENGTH_2MA;
        const bool fast = !slew || strcmp(slew, "slow");
        // Optional mask: bits 0 to 7 for D0 to D7, 8 to 11 for COLORD0 to
        // COLORD3; default all twelve.
        const char *m = strtok(nullptr, " \t");
        const uint32_t bits = m ? strtoul(m, nullptr, 0) & 0xFFFu : 0xFFFu;
        const uint64_t mask = (bits & 0xFFull) | ((uint64_t)(bits >> 8) << C64_GPIO_COLORD0);
        for (uint g = 0; g < 40; g++) {
            if (mask & (1ull << g)) {
                gpio_set_drive_strength(g, s);
                gpio_set_slew_rate(g, fast ? GPIO_SLEW_RATE_FAST : GPIO_SLEW_RATE_SLOW);
            }
        }
        Serial.println("ok");
    } else if (!strcmp(cmd, "regs")) {
        for (uint sm = 0; sm < 3; sm++) {
            Serial.printf("regs pio0 sm%u exec=%08lx shift=%08lx pin=%08lx pc=%lu\n", sm,
                          (unsigned long)pio0->sm[sm].execctrl, (unsigned long)pio0->sm[sm].shiftctrl,
                          (unsigned long)pio0->sm[sm].pinctrl, (unsigned long)pio0->sm[sm].addr);
        }
        Serial.println("ok");
    } else if (!strcmp(cmd, "info")) {
        print_info();
#if U1401_LINK
    } else if (!strcmp(cmd, "link")) {
        // link: what the I2C target served; link clear: the counters.
        if (arg && !strcmp(arg, "clear")) {
            link_clear();
        }
        link_stats_t ls;
        link_stats(&ls);
        Serial.printf("link services=%lu reads=%lu writes=%lu stops=%lu aborts=%lu rejected=%lu blocks=%lu\n",
                      (unsigned long)ls.services, (unsigned long)ls.reads, (unsigned long)ls.writes,
                      (unsigned long)ls.stops, (unsigned long)ls.aborts, (unsigned long)ls.rejected,
                      (unsigned long)ls.blocks);
#endif
#if U1401_LOAD
    } else if (!strcmp(cmd, "load")) {
        // load: the direct RAM load's state and counters (#97).
        print_load();
    } else if (!strcmp(cmd, "loadstress")) {
        // loadstress ram|scratch|commit [passes] | off: core 0 runs passes
        // of 64 KB, one pass per turn of loop(), so that the console stays
        // free for the bench (#268).
        // `ram` writes each byte of RAM back with bus_poke(); a 6510 write
        // that lands between the read and the write is lost, so a few
        // errors are expected there. `scratch` makes the same traffic on
        // the staging buffer only and leaves RAM alone. `commit` runs whole
        // commits at READY to time them (c64load_bench.h; `load` prints
        // commit_us and copy_us): with the bus idle only, and `fill`
        // afterwards. Passes 0: until `loadstress off`. Without arguments:
        // the state.
        const char *n = strtok(nullptr, " \t");
        if (arg && (!strcmp(arg, "ram") || !strcmp(arg, "scratch") || !strcmp(arg, "commit"))) {
            stress_mode = !strcmp(arg, "ram") ? 1 : !strcmp(arg, "scratch") ? 2 : 3;
            load_bench = {};
            stress_left = n ? strtoul(n, nullptr, 0) : 100;
            stress_done = 0;
            stress_worst_us = 0;
            Serial.println("ok");
        } else if (arg && !strcmp(arg, "off")) {
            stress_mode = 0;
            Serial.println("ok");
        } else {
            print_stress();
        }
    } else if (!strcmp(cmd, "vicdiff")) {
        // vicdiff [repair]: bytes where the VIC-II's copy differs from RAM.
        const bool repair = arg && !strcmp(arg, "repair");
        Serial.printf("vicdiff mismatches=%lu%s\n", (unsigned long)bus_vic_mismatches(repair),
                      repair ? " repaired" : "");
#endif
    } else {
        Serial.println("error commands: info stats clear fill [seed] sync bypass|normal aecsettle n drive mA fast|slow [mask] peek addr regs"
#if U1401_LINK
                       " link [clear]"
#endif
#if U1401_LOAD
                       " load loadstress [ram|scratch|commit [passes]|off] vicdiff [repair]"
#endif
        );
    }
}

void setup() {
    fill_memory(1);
    bus_ready = true;
    Serial.begin(115200);
#if U1401_LINK
    // Core 0 has interrupts on: the target runs from I2C0's interrupt. Core
    // 1's bus loop does not see it (#229).
    link_config_t lc = {};
    lc.addr = LINK_ADDR_U1401;
    lc.unit = LINK_UNIT_U1401;
    lc.version = U1401_VERSION_MAJOR;
    lc.minor = U1401_VERSION_MINOR;
    lc.irq = true;
#if U1401_LOAD
    load_start();
    if (!lc.bulk) {
        // Else the handlers set above pass 0x20 to 0x23 on to these: #281
        // and #282 have ROMS and CLEAR in the block registers as well.
        lc.bulk = load_block;
        lc.bulk_read = load_read;
    }
    lc.caps |= LINK_CAPS_BULK_LOAD;
#endif
    link_start(&lc);
    link_set_status(LINK_STATUS_READY, true);
#endif
}

void loop() {
    static char line[96];
    static size_t len = 0;
    static uint32_t last_beat = 0;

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
#if U1401_LOAD
    c64load_poll(&load, millis());
    stress_pass();
#endif
    if (!BUS_TRACE_PINS && millis() - last_beat >= 500) {
        last_beat = millis();
        sio_hw->gpio_hi_togl = C64_HI_HEARTBEAT;
    }
}

void setup1() {
    while (!bus_ready) {
    }
    // Bench: the EEPROM's I2C pins (GPIO42, GPIO43; also the link's, GPIO40
    // and GPIO41, without it) are unused; inputs without pulls, so that a
    // straight cable to the exerciser does not load them.
    for (uint gpio = U1401_LINK ? C64_GPIO_EE_SDA : C64_GPIO_SDA; gpio <= C64_GPIO_EE_SCL; gpio++) {
        gpio_init(gpio);
        gpio_disable_pulls(gpio);
    }
    bus_init_pins();
    bus_set_sync_bypass(false);
}

void loop1() {
    bus_run();  // never returns
}
