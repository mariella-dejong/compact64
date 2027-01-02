// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Firmware of the RAM and ROM controller (U1401, RP2354B, #11).
//
// Two builds of one sketch (firmware/build.sh):
//
// - u1401, the bench build for #159: it fills RAM, colour RAM and the ROM
//   image array from the test pattern shared with the exerciser, and drives
//   the bus from the start.
// - u1401-board, the board build (#258, U1401_BOARD=1): the ROM images
//   come from the EEPROM U1403 (#52) or, where it has none, from the build
//   (rom_image.py), RAM and colour RAM start at zero,
//   D0 to D7 and COLORD0 to COLORD3 stay inputs until ~CAS shows that the
//   rails are up (gate.h), and the drive strength can be changed over SWD
//   (u1401_board below).
//
// Both keep the USB serial commands: on the board U1401 has no USB, on the
// bench they are the way in.
//
// Core 0: setup, serial commands, heartbeat, and in the board build the gate.
// Core 1: the bus loop (bus.c).

#include <Compact64Bus.h>

#include <c64fault.h>
#include <c64heartbeat.h>

#include "bus.h"
#ifndef U1401_LINK
#define U1401_LINK 1  // the supervisor's I2C link (#229)
#endif
#if U1401_LINK
#include <c64build.h>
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
#include <c64fwtag.h>
#include <c64versions.h>
#include "clear.h"
#include "store.h"
#include "gate.h"
#include "roms.h"
#include "hardware/gpio.h"
#include "hardware/pio.h"
#include "hardware/pwm.h"
#include "hardware/structs/sio.h"
#include "hardware/vreg.h"
#include "pico/time.h"

#if U1401_BOARD
#include "u1401_rom_image.h"
// As cia/build_check.h (#386). DEFS=U1401_ALLOW_SLOW=1 allows it, for
// measurements; the supervisor refuses such an image all the same.
#if F_CPU < U1401_MIN_MHZ * 1000000 && !U1401_ALLOW_SLOW
#error "U1401's board build needs a CPU clock of 300 MHz: with less, its reads for the VIC-II come too late"
#endif
#endif

C64BUS_CORE_VOLTAGE()

// Which controller (#343), board and clock (#386) this image is for.
#if U1401_BOARD
C64FWTAG("u1401", U1401_VERSION_MAJOR, U1401_VERSION_MINOR, "board");
#else
C64FWTAG("u1401", U1401_VERSION_MAJOR, U1401_VERSION_MINOR, "bench");
#endif

// A fault of either core: the heartbeat LED steady on (#132). The gate
// stops with core 0; the bus loop on core 1 goes on, until the supervisor
// takes RUN low.
C64_FAULT_HANDLER(C64_GPIO_HEARTBEAT)

static volatile bool bus_ready = false;       // core 0 to core 1: memory filled
static volatile bool bus_pins_ready = false;  // core 1 to core 0: pins set up
static uint32_t pattern_seed = 1;

// State of the board build, at a fixed symbol for a debug probe (#255):
// `arm-none-eabi-nm u1401.ino.elf | grep u1401_board` gives its address, and
// OpenOCD's `mdw` reads it while the firmware runs. To change the drive
// strength over SWD, write drive_ma, drive_fast and drive_mask, then
// increment drive_seq; the main loop applies it at once and copies
// drive_seq to drive_applied. gate_mode: 0 automatic (the default), 1 always
// open, 2 always closed. Fields are 32-bit words, in this order, so that the
// offsets stay the same (version 1).
typedef struct {
    uint32_t magic;            // +0x00 U1401_BOARD_MAGIC
    uint32_t version;          // +0x04 1
    uint32_t drive_ma;         // +0x08 2, 4, 8 or 12
    uint32_t drive_fast;       // +0x0C 1 fast slew, 0 slow
    uint32_t drive_mask;       // +0x10 bits 0 to 7 D0 to D7, 8 to 11 COLORD0 to COLORD3
    uint32_t drive_seq;        // +0x14 written by the probe
    uint32_t drive_applied;    // +0x18 the last drive_seq applied
    uint32_t gate_mode;        // +0x1C written by the probe or `gate`
    uint32_t gate_open;        // +0x20 1 while D and COLORD are driven
    uint32_t gate_opens;       // +0x24
    uint32_t gate_closes;      // +0x28
    uint32_t cas_per_ms;       // +0x2C falling ~CAS edges in the last window
    uint32_t uptime_ms;        // +0x30
    uint32_t rom_stub_mask;    // +0x34 the parts served that are stubs (bench build: 0)
    uint32_t board_build;      // +0x38 U1401_BOARD
    uint32_t rom_from_eeprom;  // +0x3C the parts that came from the EEPROM
    uint32_t rom_eeprom;       // +0x40 LINK_ROMS_EE_...: what was found there
} u1401_board_t;

#define U1401_BOARD_MAGIC 0x31343155u  // "U141"

volatile u1401_board_t u1401_board = {
    U1401_BOARD_MAGIC, 1, U1401_DRIVE_MA, U1401_DRIVE_FAST, 0xFFFu, 0, 0,
    U1401_BOARD ? 0u : 1u,  // the bench build drives from the start
    0, 0, 0, 0, 0, 0, U1401_BOARD, 0, 0,
};

static u1401_gate_t gate;
static u1401_gate_config_t gate_config;
static uint cas_slice;
static uint16_t cas_last;
static uint32_t window_start_us;

// ~CAS (GPIO47) clocks PWM slice 11, channel B, on its falling edges. The
// output enable is forced off, so that the PWM never drives the pin; the
// PIO and SIO inputs see the pin as before. The override comes after the
// function select: gpio_set_function() writes the whole CTRL register and
// would clear it. `gate` reads it back (cas_oe).
static void cas_counter_init(void) {
    cas_slice = pwm_gpio_to_slice_num(C64_GPIO_CAS);
    pwm_config c = pwm_get_default_config();
    pwm_config_set_clkdiv_mode(&c, PWM_DIV_B_FALLING);
    pwm_config_set_clkdiv_int(&c, 1);
    pwm_config_set_wrap(&c, 0xFFFF);
    pwm_init(cas_slice, &c, true);
    gpio_set_function(C64_GPIO_CAS, GPIO_FUNC_PWM);
    gpio_set_oeover(C64_GPIO_CAS, GPIO_OVERRIDE_LOW);
    cas_last = (uint16_t)pwm_get_counter(cas_slice);
    window_start_us = time_us_32();
}

// True while GPIO47's output enable is forced off (OEOVER = LOW).
static bool cas_oe_off(void) {
    const uint32_t ctrl = io_bank0_hw->io[C64_GPIO_CAS].ctrl;
    return ((ctrl & IO_BANK0_GPIO0_CTRL_OEOVER_BITS) >> IO_BANK0_GPIO0_CTRL_OEOVER_LSB) == GPIO_OVERRIDE_LOW;
}

static uint32_t cas_skipped;  // windows too long to count (u1401_gate_window)

static void set_gate(bool open) {
    bus_set_drivers(open);
    u1401_board.gate_open = open;
}

// ~CAS ran in the last window: the VIC-II has its rail and its clocks.
static bool cas_runs(void) {
    return u1401_board.cas_per_ms >= gate_config.min_edges;
}

// Applies a new drive strength; every 1 ms, counts ~CAS and steps the gate. In the
// bench build the gate is open from the start (gate_mode 1), and `gate`
// shows the ~CAS rate.
static void board_poll(void) {
    const uint32_t seq = u1401_board.drive_seq;
    if (seq != u1401_board.drive_applied) {
        bus_set_drive(u1401_board.drive_ma, u1401_board.drive_fast != 0, u1401_board.drive_mask);
        u1401_board.drive_applied = seq;
    }
    const uint32_t now = time_us_32();
    const uint32_t elapsed = now - window_start_us;
    if (elapsed < 1000) {
        return;
    }
    window_start_us = now;
    const uint16_t cnt = (uint16_t)pwm_get_counter(cas_slice);
    const uint32_t edges = (uint16_t)(cnt - cas_last);
    cas_last = cnt;
    // A late poll (USB on core 0) makes a longer window: scale to 1 ms; one
    // so late that the counter may have wrapped is not counted at all.
    uint32_t per_ms;
    if (!u1401_gate_window(edges, elapsed, &per_ms)) {
        cas_skipped++;
        return;
    }
    u1401_board.cas_per_ms = per_ms;
    u1401_board.uptime_ms = millis();
    const bool changed = u1401_gate_step(&gate, &gate_config, per_ms);
    const uint32_t mode = u1401_board.gate_mode;
    const bool want = mode == 1 ? true : mode == 2 ? false : gate.open;
    if (want != (bool)u1401_board.gate_open) {
        set_gate(want);
    }
    if (changed) {
        u1401_board.gate_opens = gate.opens;
        u1401_board.gate_closes = gate.closes;
    }
}

static void fill_memory(uint32_t seed) {
    c64bench_fill(seed, bus_ram, bus_color, bus_rom);
    bus_rebuild_tables();
    bus_bank_reset();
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
#if BUS_BANK_SOURCE
    Serial.printf("stats ram_write=%lu rom_read=%lu color_read=%lu color_write=%lu bank_writes=%lu "
                  "bank_mismatch=%lu bank_fixes=%lu bank_vectors=%lu\n",
                  (unsigned long)bus_stats.ram_write, (unsigned long)bus_stats.rom_read,
                  (unsigned long)bus_stats.color_read, (unsigned long)bus_stats.color_write,
                  (unsigned long)bus_stats.bank_writes, (unsigned long)bus_stats.bank_mismatch,
                  (unsigned long)bus_stats.bank_fixes, (unsigned long)bus_stats.bank_vectors);
#else
    Serial.printf("stats ram_write=%lu rom_read=%lu color_read=%lu color_write=%lu\n",
                  (unsigned long)bus_stats.ram_write, (unsigned long)bus_stats.rom_read,
                  (unsigned long)bus_stats.color_read, (unsigned long)bus_stats.color_write);
#endif
}

// What the supervisor reads from LINK_REG_ROMS (#52). The bench build has no
// ROM images: all zeros, so the supervisor refuses to start with it.
static u1401_roms_t roms;
#if U1401_BOARD
static c64rs_error_t rom_error;
static uint32_t rom_load_us;
#endif

// The board build's ROM images (bench build: the test pattern of `fill`).
static void load_images(void) {
#if U1401_BOARD
    // From the EEPROM, about 0.5 s; without one 27 ms. What it does not have
    // comes from the firmware (roms.h). Core 1 does not run yet.
    static const u1401_builtin_t builtin = {u1401_rom_image, {U1401_ROM_CRC32}, U1401_ROM_STUB_MASK};
    c64rs_info_t info = {};
    c64rs_report_t report;
    const uint32_t t0 = time_us_32();
    c64rs_bus_init(i2c1, C64RS_BAUD);
    c64rs_load(i2c1, bus_rom, &info, &report);
    u1401_roms_choose(&roms, bus_rom, &builtin, &info, &report);
    rom_load_us = time_us_32() - t0;
    rom_error = report.error;
    u1401_board.rom_stub_mask = roms.flags >> 4;
    u1401_board.rom_from_eeprom = roms.from_eeprom;
    u1401_board.rom_eeprom = roms.eeprom;
#endif
}

// RAM and colour RAM as after U1401's own power-on: zeros in the board
// build, the test pattern in the bench build. Also for a cold reset (#88),
// while core 1 serves the VIC-II.
static void power_on_ram(void) {
    if (U1401_BOARD) {
        memset(bus_ram, 0, C64_RAM_SIZE);
        memset(bus_color, 0, C64_COLOR_SIZE);
        bus_rebuild_tables();
    } else {
        fill_memory(1);
    }
}

#if U1401_LINK
// The supervisor's request for a cold reset (#88).
static u1401_clear_t clear_request;

// The board build has the EEPROM, and the load's staging buffer brings the
// images (#52).
#define U1401_STORE (U1401_BOARD && U1401_LOAD)
#if U1401_STORE
static u1401_store_t store_request;

static uint8_t store_roms(uint8_t present, uint32_t crc32, bool *unchanged) {
    const uint8_t *const images = c64load_take(&load, C64_ROM_SIZE, crc32);
    if (!images) {
        return LINK_STORE_E_STAGE;
    }
    uint8_t id[8];
    u1401_rom_id(images, id);
    c64rs_report_t report;
    c64rs_store(i2c1, images, id, present, 0, &report);
    *unchanged = report.unchanged;
    c64load_release(&load);
    return (uint8_t)report.error;
}
#endif

// The block registers (0x20 to 0x2F), from the link's interrupt on core 0.
// U1401_LOAD comes with the direct RAM load (#97, #268), which has 0x20 to
// 0x23.
static uint8_t link_block_read(uint8_t reg, uint32_t index) {
#if U1401_LOAD
    if (reg < LINK_REG_ROMS) {
        return load_read(reg, index);
    }
#endif
    switch (reg) {
    case LINK_REG_ROMS:
        return u1401_roms_read(&roms, index);
    case LINK_REG_CLEAR:
        return u1401_clear_read(&clear_request, index);
#if U1401_STORE
    case LINK_REG_STORE:
        return u1401_store_read(&store_request, index);
#endif
    default:
        return 0xFF;
    }
}

// A write that is refused: the supervisor finds that in ERROR.
static void link_block_write(uint8_t reg, const uint8_t *data, size_t len, uint8_t sum) {
#if U1401_LOAD
    if (reg < LINK_REG_ROMS) {
        load_block(reg, data, len, sum);
        return;
    }
#endif
    (void)sum;
    uint8_t error;
    switch (reg) {
    case LINK_REG_CLEAR:
        error = u1401_clear_write(&clear_request, data, len);
        break;
#if U1401_STORE
    case LINK_REG_STORE:
        error = u1401_store_write(&store_request, data, len);
        break;
#endif
    default:
        error = u1401_block_error(reg);
    }
    if (error) {
        link_reject(error);
    }
}

// A cold reset. A load that still waits for its commit must not write into
// the clean RAM (#97).
static void clear_ram(void) {
    power_on_ram();
#if U1401_LOAD
    c64load_ram_cleared(&load);
#endif
}
#endif

static void print_info() {
    static const char *const bank_source[] = {"pins", "writes", "compare"};
    Serial.printf("info firmware=%s sys_hz=%lu vreg=%u seed=%lu aecsettle=%lu trace_pins=%d "
                  "bank=%s\n",
                  U1401_BOARD ? "u1401-board" : "u1401-bench", (unsigned long)rp2040.f_cpu(),
                  (unsigned)vreg_get_voltage(), (unsigned long)pattern_seed, (unsigned long)bus_aec_settle,
                  BUS_TRACE_PINS, bank_source[BUS_BANK_SOURCE]);
#if U1401_BOARD
    // The parts served, then what is built in.
    Serial.printf("info rom=");
    for (uint8_t b : roms.id) {
        Serial.printf("%02x", b);
    }
    Serial.printf(" valid=%u stubs=%u from_eeprom=%u eeprom=%s load_us=%lu\n", roms.flags & 7u, roms.flags >> 4,
                  roms.from_eeprom, c64rs_error_name(rom_error), (unsigned long)rom_load_us);
    Serial.printf("info builtin=%s stubs=%u %s\n", U1401_ROM_ID, (unsigned)U1401_ROM_STUB_MASK, U1401_ROM_ORIGIN);
#endif
}

static void print_gate() {
    static const char *const modes[] = {"auto", "open", "closed"};
    const uint32_t m = u1401_board.gate_mode;
    Serial.printf("gate mode=%s open=%lu opens=%lu closes=%lu cas_per_ms=%lu skipped=%lu cas_oe=%s drive=%lumA %s "
                  "mask=0x%03lx\n",
                  m < 3 ? modes[m] : "?", (unsigned long)u1401_board.gate_open,
                  (unsigned long)u1401_board.gate_opens, (unsigned long)u1401_board.gate_closes,
                  (unsigned long)u1401_board.cas_per_ms, (unsigned long)cas_skipped, cas_oe_off() ? "off" : "PWM",
                  (unsigned long)u1401_board.drive_ma,
                  u1401_board.drive_fast ? "fast" : "slow", (unsigned long)u1401_board.drive_mask);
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
        // Drive strength (mA) and slew of D0 to D7 and COLORD0 to COLORD3,
        // through u1401_board as over SWD. Optional mask: bits 0 to 7 for D0
        // to D7, 8 to 11 for COLORD0 to COLORD3; default all twelve.
        const char *slew = strtok(nullptr, " \t");
        const char *m = strtok(nullptr, " \t");
        u1401_board.drive_ma = strtoul(arg, nullptr, 0);
        u1401_board.drive_fast = !slew || strcmp(slew, "slow");
        u1401_board.drive_mask = m ? strtoul(m, nullptr, 0) & 0xFFFu : 0xFFFu;
        u1401_board.drive_seq = u1401_board.drive_seq + 1;
        Serial.println("ok");
    } else if (!strcmp(cmd, "gate")) {
        // gate [auto|open|closed]: the board build's driver gate; on the
        // bench, `open` lets the exerciser's pauses between batches pass.
        if (arg) {
            if (!strcmp(arg, "auto")) {
                u1401_board.gate_mode = 0;
            } else if (!strcmp(arg, "open")) {
                u1401_board.gate_mode = 1;
            } else if (!strcmp(arg, "closed")) {
                u1401_board.gate_mode = 2;
            }
        }
        print_gate();
    } else if (!strcmp(cmd, "regs")) {
        for (uint sm = 0; sm < 3; sm++) {
            Serial.printf("regs pio0 sm%u exec=%08lx shift=%08lx pin=%08lx pc=%lu\n", sm,
                          (unsigned long)pio0->sm[sm].execctrl, (unsigned long)pio0->sm[sm].shiftctrl,
                          (unsigned long)pio0->sm[sm].pinctrl, (unsigned long)pio0->sm[sm].addr);
        }
        Serial.println("ok");
    } else if (!strcmp(cmd, "fault")) {
        // Tests the fault handler: core 0 stops, until RUN goes low.
        Serial.println("ok");
        Serial.flush();
        __builtin_trap();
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
        Serial.println("error commands: info stats clear fill [seed] sync bypass|normal aecsettle n drive mA fast|slow [mask] gate [auto|open|closed] peek addr regs fault"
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
    load_images();
    power_on_ram();
    gate_config = u1401_gate_default_config();
    u1401_gate_init(&gate);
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
    lc.bulk = link_block_write;
    lc.bulk_read = link_block_read;
    lc.irq = true;
#if U1401_LOAD
    load_start();  // 0x20 to 0x23, which the block handlers above pass on
    lc.caps |= LINK_CAPS_BULK_LOAD;
#endif
    link_start(&lc);  // ready once core 1 has its pins (loop())
    link_set_build(C64BUILD_SOURCES, C64BUILD_OPTIONS);
    link_set_target(U1401_BOARD ? LINK_TARGET_BOARD : LINK_TARGET_BENCH, F_CPU / 1000000);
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
    static bool counting = false;
    if (bus_pins_ready) {
        if (!counting) {
            cas_counter_init();
            counting = true;
#if U1401_LINK
            link_set_status(LINK_STATUS_READY, true);
#endif
        }
        board_poll();
#if U1401_LINK
        if (c64_core1_faulted) {
            link_set_status(LINK_STATUS_READY, false);  // the bus loop has stopped
        }
        u1401_clear_poll(&clear_request, millis(), clear_ram);
#if U1401_STORE
        // Up to 3 s, in which the rest of this loop stands still. The
        // supervisor asks for it only in a service start: ~RESET is low, there
        // is no ~CAS, and the driver gate stays closed.
        u1401_store_poll(&store_request, store_roms);
#endif
#endif
    }
#if BUS_BANK_SOURCE
    if (bus_pins_ready) {
        bus_bank_poll();  // a reset of CIA 2
    }
#endif
    // Fast while waiting for ~CAS, that is for the rails and the VIC-II.
    if (!BUS_TRACE_PINS && millis() - last_beat >= c64_heartbeat_half_ms(!cas_runs())) {
        last_beat = millis();
        sio_hw->gpio_hi_togl = C64_HI_HEARTBEAT;
    }
}

void setup1() {
    while (!bus_ready) {
    }
    // Bench: the EEPROM's I2C pins (GPIO42, GPIO43; also the link's, GPIO40
    // and GPIO41, without it) are unused; inputs without pulls, so that a
    // straight cable to the exerciser does not load them. The board build has
    // the EEPROM on them (load_images()).
    const uint last = U1401_BOARD ? C64_GPIO_SCL : C64_GPIO_EE_SCL;
    for (uint gpio = U1401_LINK ? C64_GPIO_EE_SDA : C64_GPIO_SDA; gpio <= last; gpio++) {
        gpio_init(gpio);
        gpio_disable_pulls(gpio);
    }
    bus_init_pins();
    bus_set_sync_bypass(false);
    if (!U1401_BOARD) {
        bus_set_drivers(true);  // the bench build drives from the start
        u1401_board.gate_open = 1;
    }
    bus_pins_ready = true;
}

void loop1() {
    bus_run();  // never returns
}
