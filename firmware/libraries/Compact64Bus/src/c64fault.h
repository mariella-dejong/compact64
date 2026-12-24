// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The fault handler of U1401, U1501 and U1601 (#132): the heartbeat LED
// steady on. The supervisor has its own, which also switches the rails off
// (firmware/supervisor/hw.cpp).
//
// Put C64_FAULT_HANDLER(gpio) in one source file of the sketch. It handles a
// HardFault of either core, and with it the SDK's panic(), whose breakpoint
// becomes one without a debugger. The core that faulted stops there; the
// other one goes on, as it may still serve the bus. That is why the LED is
// forced on in the pin's output override: the other core may go on
// toggling the pin in SIO.

#ifndef C64FAULT_H
#define C64FAULT_H

#include "hardware/address_mapped.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/sync.h"

static inline void c64_led_force_on(unsigned gpio) {
    hw_write_masked(&io_bank0_hw->io[gpio].ctrl,
                    (IO_BANK0_GPIO0_CTRL_OUTOVER_VALUE_HIGH << IO_BANK0_GPIO0_CTRL_OUTOVER_LSB) |
                        (IO_BANK0_GPIO0_CTRL_OEOVER_VALUE_ENABLE << IO_BANK0_GPIO0_CTRL_OEOVER_LSB),
                    IO_BANK0_GPIO0_CTRL_OUTOVER_BITS | IO_BANK0_GPIO0_CTRL_OEOVER_BITS);
}

// Arduino adds a prototype of every function of an .ino file; after this
// declaration it has C linkage too.
extern "C" void isr_hardfault(void);

#define C64_FAULT_HANDLER(gpio)           \
    extern "C" void isr_hardfault(void) { \
        c64_led_force_on(gpio);           \
        for (;;) {                        \
            __wfe();                      \
        }                                 \
    }

#endif
