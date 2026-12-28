// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U1401's board build for the host (#306): the sketch and its sources as they
// are in firmware/u1401, with the ROM images from rom_image.py. FW_NAME is
// the name of this build (BUS_BANK_SOURCE makes two of them).

#include "sdk.h"

#include "bus.c"
#include "gate.c"
#if __has_include("clear.h")
#include "clear.c"
#endif
#if __has_include("roms.h")
#include "roms.c"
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
#include "u1401.ino"

#include "firmware.h"

static void start() {
    rp::cur = &chip;
    chip.power_on("U1401");
    setup();
    setup1();
    // Core 1 looks at every bus pin. Its loops read at most three registers
    // per round.
    chip.start_core(1, loop1, (1ull << 48) - 1, 8);
    rp::cur = nullptr;
}

static void poll() {
    rp::cur = &chip;
    loop();
    rp::cur = nullptr;
}

extern const Firmware FW_NAME = {&chip, start, poll, nullptr, bus_ram, color_rom.color, color_rom.rom, i2c_step};
