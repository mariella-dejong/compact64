// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Core 0's watcher, as loop() calls it: the driver gate (#276) with its
// state, the watcher's limits, which the gate needs, and in CIA 1's board build
// with the USB host the start of the host. In a header of its own so that
// tools/cia/test/usbhost.cpp runs it too.
// BENCH is cia.ino's: 1 in the bench build (WeAct board), 0 in the board build.

#ifndef BOARD_WATCH_H
#define BOARD_WATCH_H

#include "board.h"
#include "cia_bus.h"
#include "cia_gate.h"
#include "hardware/sync.h"
#include "hardware/timer.h"
#include "usb_host.h"

// The driver gate (#276), at a fixed symbol for a debug probe, as
// u1401_board (#262): `arm-none-eabi-nm cia.ino.elf | grep cia_board` gives
// its address, and OpenOCD's `mdw` reads it while the firmware runs.
// gate_mode: 0 automatic (the board build's default), 1 always open (the
// bench build's), 2 always closed; written by `gate` or the probe. Fields
// are 32-bit words, in this order, so that the offsets stay the same
// (version 1).
typedef struct {
    uint32_t magic;        // +0x00 CIA_BOARD_MAGIC
    uint32_t version;      // +0x04 1
    uint32_t unit;         // +0x08 CIA_UNIT
    uint32_t board_build;  // +0x0C 1 board build, 0 bench build
    uint32_t gate_mode;    // +0x10
    uint32_t gate_open;    // +0x14 1 while the pins may be driven
    uint32_t gate_opens;   // +0x18
    uint32_t gate_closes;  // +0x1C
    uint32_t phi2_per_ms;  // +0x20 PHI2 cycles per ms in the last window
    uint32_t uptime_ms;    // +0x24 while PHI2 runs, in steps of 1 s
} cia_board_state_t;

#define CIA_BOARD_MAGIC 0x41494355u  // "UCIA"
#ifndef CIA_GATE_MODE
#define CIA_GATE_MODE (BENCH ? 1u : 0u)
#endif

volatile cia_board_state_t cia_board = {
    CIA_BOARD_MAGIC, 1, CIA_UNIT, !BENCH, CIA_GATE_MODE, CIA_GATE_MODE == 1, 0, 0, 0, 0,
};

static cia_gate_t gate;
static cia_gate_config_t gate_config;
static uint32_t gate_passes, gate_start_us;
static uint32_t gate_uptime_us;                 // time_us_32() at cia_board.uptime_ms
static uint32_t gate_mode_taken = CIA_GATE_MODE;  // the gate_mode that the pins follow

// The pins as the gate wants them: given back (open) or held undriven.
static void set_gate(bool open) {
    cia_bus_hold_lo = board_gate_lo;
    cia_bus_hold_hi = board_gate_hi;
    cia_bus_hold(!open);
    cia_board.gate_open = open;
}

// The mode, or in auto mode the gate's state, to the pins.
static void apply_gate() {
    const uint32_t mode = cia_board.gate_mode;
    const bool want = mode == 1 ? true : mode == 2 ? false : gate.open;
    gate_mode_taken = mode;
    if (want != (bool)cia_board.gate_open) {
        set_gate(want);
    }
}

// Core 0, after each return of cia_bus_watch_ports(): one window of about
// 1 ms. While PHI2 runs with the gate open, the board build does not get here:
// gate_stay() sees its long windows. One that it refuses comes here and closes
// the gate, but a long window cannot open it.
static void gate_poll() {
    if (time_us_32() - gate_start_us < CIA_GATE_WINDOW_US) {
        return;
    }
    // Together: an interrupt in between would make the rate jump.
    const uint32_t irqs = save_and_disable_interrupts();
    const uint32_t now = time_us_32();
    const uint32_t passes = cia_bus_passes();
    restore_interrupts(irqs);
    const uint32_t elapsed = now - gate_start_us;
    const uint32_t cycles = passes - gate_passes;
    gate_passes = passes;
    gate_start_us = now;
    const bool changed = cia_gate_step(&gate, &gate_config, cycles, elapsed);
    cia_board.phi2_per_ms = gate.rate;
    cia_board.uptime_ms = millis();
    gate_uptime_us = now;
    if (changed) {
        cia_board.gate_opens = gate.opens;
        cia_board.gate_closes = gate.closes;
    }
    apply_gate();
}

// With the gate open, the watcher checks this often in the board build, and in
// auto mode on both, whether PHI2 runs at a plausible rate, as noise on a
// floating PHI2 or a clock at a wrong rate would otherwise keep it in the
// watcher, and the gate open, for good; and whether a debug probe wrote another
// gate_mode. The board build does so without leaving the port pins (#385).
#define GATE_CHECK_US 1000000u

// That check, from cia_bus_watch_ports() while PHI2 runs, with interrupts held:
// true: all is well, core 0 stays. Then the next window of gate_poll() begins
// here. False: loop() and gate_poll() take it from here. In RAM, as SCRATCH_Y is
// full, and nothing that it calls is in flash: cia_bus_passes() is in SCRATCH_Y,
// the rest is inline.
static bool __attribute__((noinline)) __not_in_flash_func(gate_stay)(void) {
    const uint32_t now = time_us_32();
    const uint32_t passes = cia_bus_passes();
    if (cia_board.gate_mode != gate_mode_taken ||
        !cia_gate_keep(&gate, &gate_config, passes - gate_passes, now - gate_start_us)) {
        return false;
    }
    gate_passes = passes;
    gate_start_us = now;
    cia_board.phi2_per_ms = gate.rate;
    while (now - gate_uptime_us >= 1000000u) {  // in whole seconds: quicker than a division
        gate_uptime_us += 1000000u;
        cia_board.uptime_ms = cia_board.uptime_ms + 1000u;
    }
    return true;
}

// From loop(): how long cia_bus_watch_ports() may stay without PHI2 (idle_us)
// and with it (run_us; 0: no limit), and whether gate_stay() may keep it there
// after run_us; watch_run_us is what the console's `watch` or `rekey` set, and
// watch_stay its `stay`. With the gate open in auto mode, the watcher returns
// soon after PHI2 stops, so that the gate closes in about 2 ms; while the gate
// is closed, every millisecond, to count PHI2: only windows up to
// CIA_GATE_WINDOW_MAX_US can open it. While PHI2 runs, the board build looks
// at its rate every GATE_CHECK_US, in every mode, and leaves only if it is not
// plausible, or if the console asked for that. The bench build with a forced
// gate leaves after watch_run_us, for its console.
static inline void watch_limits(uint32_t watch_run_us, bool watch_stay, uint32_t *idle_us, uint32_t *run_us) {
    const bool gate_auto = cia_board.gate_mode == 0;
    const bool counting = gate_auto && !cia_board.gate_open;
    uint32_t run = watch_run_us;
    if (gate_auto || !BENCH) {
        const uint32_t most = counting ? CIA_GATE_WINDOW_US : GATE_CHECK_US;
        run = run && run < most ? run : most;
    }
    *idle_us = gate_auto ? CIA_GATE_WINDOW_US : 100000u;
    *run_us = run;
    cia_bus_watch_stay = !counting && (watch_stay || (!BENCH && !watch_run_us)) ? gate_stay : nullptr;
}

#if CIA_USB_HOST
// PHI2 cycles per ms: 985 at PAL, 1023 at NTSC.
#define PHI2_MIN_RATE 800u
#define PHI2_MAX_RATE 1400u
#define PHI2_LOOK_US 100000u

// From loop(), with the limits above. U1501 runs from +3V3, also while +5V is
// off, and the keyboard port's switch (U1502) gets +5V: USB_EN must stay low
// until then (main board README, CIA 1, Power and back-feeding). PHI2 shows
// that the rails are up: the 6510 makes it. So the host starts after PHI2 has
// run at a plausible rate for PHI2_LOOK_US. Until then the watcher returns at
// least that often, and sooner if the gate needs it. The gate holds USB_EN
// too: the pin goes high only while the gate is open, and low again when the
// rails go down.
static inline void board_watch(const cia_board_t *b, uint32_t idle_us, uint32_t run_us) {
    static uint32_t passes, since;
    static bool looking;
    if (usb_host_running() || usb_host_failed()) {
        cia_bus_watch_ports(b, idle_us, run_us);
        return;
    }
    if (!looking) {
        looking = true;
        passes = cia_bus_passes();
        since = time_us_32();
    }
    cia_bus_watch_stay = nullptr;  // back here after each look, until the host runs
    cia_bus_watch_ports(b, idle_us, run_us && run_us < PHI2_LOOK_US ? run_us : PHI2_LOOK_US);
    const uint32_t us = time_us_32() - since;
    if (us < PHI2_LOOK_US) {
        return;
    }
    looking = false;
    const uint32_t rate = (uint32_t)((uint64_t)(cia_bus_passes() - passes) * 1000u / us);
    if (rate >= PHI2_MIN_RATE && rate <= PHI2_MAX_RATE) {
        usb_host_start();
    }
}
#endif

#endif
