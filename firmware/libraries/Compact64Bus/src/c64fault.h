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
//
// Core 0 serves the I2C link to the supervisor (c64link.h). Without it, the
// I2C block would still answer to its address and then hold SCL low for an
// answer that never comes, which blocks the bus for the other controllers
// and the clock synthesizer. So a fault of core 0 puts the block into reset:
// it lets go of both lines, and the supervisor gets no answer from this
// controller only. A fault of core 1 stops the bus loop: the main loop on
// core 0 looks at c64_core1_faulted and takes back the ready bit.
//
// Host test: tools/u1401/test/test_fault.cpp.

#ifndef C64FAULT_H
#define C64FAULT_H

#include "hardware/address_mapped.h"
#include "hardware/structs/io_bank0.h"
#include "hardware/structs/pads_bank0.h"
#include "hardware/structs/resets.h"
#include "hardware/sync.h"
#include "pico.h"

static inline void c64_led_force_on(unsigned gpio) {
    hw_write_masked(&io_bank0_hw->io[gpio].ctrl,
                    (IO_BANK0_GPIO0_CTRL_OUTOVER_VALUE_HIGH << IO_BANK0_GPIO0_CTRL_OUTOVER_LSB) |
                        (IO_BANK0_GPIO0_CTRL_OEOVER_VALUE_ENABLE << IO_BANK0_GPIO0_CTRL_OEOVER_LSB),
                    IO_BANK0_GPIO0_CTRL_OUTOVER_BITS | IO_BANK0_GPIO0_CTRL_OEOVER_BITS);
    // The pad is isolated from power-on until gpio_init(), which a fault
    // during the start may come before.
    hw_clear_bits(&pads_bank0_hw->io[gpio], PADS_BANK0_GPIO0_ISO_BITS | PADS_BANK0_GPIO0_OD_BITS);
}

// Core 1 is in the fault handler: the bus loop has stopped.
extern volatile bool c64_core1_faulted;

static inline void c64_fault(unsigned led_gpio) {
    if (get_core_num() == 0) {
        hw_set_bits(&resets_hw->reset, RESETS_RESET_I2C0_BITS);
    } else {
        c64_core1_faulted = true;
    }
    c64_led_force_on(led_gpio);
}

// Arduino adds a prototype of every function of an .ino file; after this
// declaration it has C linkage too.
extern "C" void isr_hardfault(void);

#define C64_FAULT_HANDLER(gpio)           \
    volatile bool c64_core1_faulted;      \
    extern "C" void isr_hardfault(void) { \
        c64_fault(gpio);                  \
        for (;;) {                        \
            __wfe();                      \
        }                                 \
    }

#endif
