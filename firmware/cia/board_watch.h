// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Core 0's watcher, as loop() calls it: its limits, which the driver gate
// needs (#276), and in CIA 1's board build with the USB host the start of the
// host. In a header of its own so that tools/cia/test/usbhost.cpp runs it too.
// BENCH is cia.ino's: 1 in the bench build (WeAct board), 0 in the board build.

#ifndef BOARD_WATCH_H
#define BOARD_WATCH_H

#include "board.h"
#include "cia_bus.h"
#include "cia_gate.h"
#include "hardware/timer.h"
#include "usb_host.h"

// For the gate, core 0 leaves the watcher this often in the board build, and
// in auto mode on both: to check PHI2's rate, as noise on a floating PHI2 or
// a clock at a wrong rate would otherwise keep it in the watcher, and the
// gate open, for good; and to see a gate_mode that a debug probe wrote.
#define GATE_CHECK_US 1000000u

// From loop(): how long cia_bus_watch_ports() may stay without PHI2 (idle_us)
// and with it (run_us; 0: no limit); watch_run_us is what the console's
// `watch` or `rekey` set. With the gate open in auto mode, the watcher returns
// soon after PHI2 stops, so that the gate closes in about 2 ms; while the gate
// is closed, every millisecond, to count PHI2: only windows up to
// CIA_GATE_WINDOW_MAX_US can open it. While PHI2 seems to run, at least every
// GATE_CHECK_US, in the board build in every mode. The bench build with a
// forced gate: as before.
static inline void watch_limits(uint32_t gate_mode, bool gate_open, uint32_t watch_run_us, uint32_t *idle_us,
                                uint32_t *run_us) {
    const bool gate_auto = gate_mode == 0;
    uint32_t run = watch_run_us;
    if (gate_auto || !BENCH) {
        const uint32_t most = !gate_auto || gate_open ? GATE_CHECK_US : CIA_GATE_WINDOW_US;
        run = run && run < most ? run : most;
    }
    *idle_us = gate_auto ? CIA_GATE_WINDOW_US : 100000u;
    *run_us = run;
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
