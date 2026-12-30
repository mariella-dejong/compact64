// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U1401's board build for the host (#306): the sketch and its sources as they
// are in firmware/u1401, with the ROM images from rom_image.py. FW_NAME is
// the name of this build (BUS_BANK_SOURCE makes two of them).

#include <functional>

#include "sdk.h"

#include "bus.c"
#include "gate.c"
#if __has_include("clear.h")
#include "clear.c"
#endif
#if __has_include("roms.h")
#include "roms.c"
#endif
#if __has_include("store.h")
#include "store.c"
#endif
#if __has_include("c64link.h")
#include "c64link.c"
#endif
#if __has_include("c64load.h")
#include "c64load.c"
#include "c64load_bench.h"
// The bench's timing test (`loadstress 3`) is not in the simulation.
bool c64load_bench_step(c64load_bench_t *, c64load_t *, uint32_t) { rp::die("c64load_bench_step() is not here"); }
#endif

// ---- Core 0's time, and I2C1 with the EEPROM --------------------------------
// setup() and loop() run on a stack of their own, so that sleep_us() can let
// the board go on: the link's interrupt still runs meanwhile, as on the chip.

#include <ucontext.h>

#include "eeprom.h"

static ucontext_t board_context, core0_context;
static char core0_stack[256 * 1024];
static uint64_t core0_wakes;  // us
static bool core0_sleeps;

static void core0_yield() {
    swapcontext(&core0_context, &board_context);
    rp::cur = &chip;
}
static void sleep_us(uint64_t us) {
    core0_wakes = chip.time_us + us;
    core0_sleeps = true;
    core0_yield();
    core0_sleeps = false;
}

static uint32_t i2c1_baud;
static uint i2c_init(i2c_inst_t *, uint baud) { return i2c1_baud = baud; }
// The address and len bytes, or the address alone if nobody answers.
static int i2c1_transfer(size_t len, const std::function<int()> &what) {
    if (!i2c1_baud) {
        rp::die("I2C1 is used before i2c_init()");
    }
    sleep_us((len + 1) * 9u * 1000000u / i2c1_baud + 1);
    return board_eeprom ? what() : -1;
}
static int i2c_write_timeout_us(i2c_inst_t *, uint8_t addr, const uint8_t *src, size_t len, bool, uint) {
    const int n = i2c1_transfer(len, [&] { return board_eeprom->write(addr, src, len, chip.time_us); });
    return n < 0 ? PICO_ERROR_GENERIC : n;
}
static int i2c_read_timeout_us(i2c_inst_t *, uint8_t addr, uint8_t *dst, size_t len, bool, uint) {
    const int n = i2c1_transfer(len, [&] { return board_eeprom->read(addr, dst, len, chip.time_us); });
    return n < 0 ? PICO_ERROR_GENERIC : n;
}

#include "c64romstore.c"
#include "u1401.ino"

#include "firmware.h"

static void core0_entry() {
    rp::cur = &chip;
    setup();
    setup1();
    // Core 1 looks at every bus pin. Its loops read at most three registers
    // per round.
    chip.start_core(1, loop1, (1ull << 48) - 1, 8);
    for (;;) {
        core0_yield();
        loop();
    }
}

static void start() {
    chip.power_on("U1401");
    getcontext(&core0_context);
    core0_context.uc_stack.ss_sp = core0_stack;
    core0_context.uc_stack.ss_size = sizeof(core0_stack);
    core0_context.uc_link = nullptr;
    makecontext(&core0_context, core0_entry, 0);
}

// One pass of loop(), or as far as the next sleep in it.
static void poll() {
    if (core0_sleeps && chip.time_us < core0_wakes) {
        return;
    }
    rp::Chip *const before = rp::cur;
    swapcontext(&board_context, &core0_context);
    rp::cur = before;
}

FW_VARIABLES(FW_NAME);
extern const Firmware FW_NAME = {&chip, start, poll, nullptr, bus_ram, color_rom.color, color_rom.rom, i2c_step, FW_SECTIONS(FW_NAME)};
