// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1's board build with the USB host: core 0's watcher, and the start of
// the host. In a header of its own so that tools/cia/test/usbhost.cpp runs it
// too.

#ifndef BOARD_WATCH_H
#define BOARD_WATCH_H

#include "cia_bus.h"
#include "hardware/timer.h"
#include "usb_host.h"

// PHI2 cycles per ms: 985 at PAL, 1023 at NTSC.
#define PHI2_MIN_RATE 800u
#define PHI2_MAX_RATE 1400u
#define PHI2_LOOK_US 100000u

// From loop(). U1501 runs from +3V3, also while +5V is off, and the keyboard
// port's switch (U1502) gets +5V: USB_EN must stay low until then (main board
// README, CIA 1, Power and back-feeding). PHI2 shows that the rails are up:
// the 6510 makes it. So the host starts after PHI2 has run at a plausible
// rate for PHI2_LOOK_US. Until then the watcher returns at least that often,
// then only when it has to. That USB_EN goes low again when the rails go down
// is the driver gate's (#276).
static inline void board_watch(const cia_board_t *b, uint32_t run_us) {
    static uint32_t passes, since;
    static bool looking;
    if (usb_host_running() || usb_host_failed()) {
        cia_bus_watch_ports(b, PHI2_LOOK_US, run_us);
        return;
    }
    if (!looking) {
        looking = true;
        passes = cia_bus_passes();
        since = time_us_32();
    }
    cia_bus_watch_ports(b, PHI2_LOOK_US, PHI2_LOOK_US);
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
