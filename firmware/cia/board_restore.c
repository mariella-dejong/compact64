// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1's RESTORE (#92): the pulse of restore.h on the ~NMI pin. Low for 20
// us, the length of the original one-shot's pulse, once per press. Open
// drain: only the output enable changes. From flash, as a press is rare: the
// watcher's hook only looks at board_restore_busy() otherwise. In RAM it
// would move the bus loop.
//
// tools/cia/test/usbhost.cpp runs this file on the host.

#include "board.h"

#if CIA_UNIT == 1

#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "hardware/timer.h"

restore_t board_restore_data;

void board_restore_press(void) { restore_press(&board_restore_data); }

uint32_t board_restore_turn(void) {
    const uint32_t pin = 1u << CIA1_GPIO_NMI;
    const bool was_low = board_restore_data.low;
    const uint32_t wait = restore_turn(&board_restore_data, time_us_32(), (sio_hw->gpio_in & pin) != 0);
    if (board_restore_data.low && !was_low) {
        sio_hw->gpio_oe_set = pin;
        // The code up to here may have come from flash, which takes
        // microseconds: the 20 us count from now.
        restore_began(&board_restore_data, time_us_32());
    } else if (!board_restore_data.low && was_low) {
        sio_hw->gpio_oe_clr = pin;
    }
    return wait;
}

void board_restore_finish(void) {
    const uint32_t irqs = save_and_disable_interrupts();
    while (board_restore_data.low) {
        board_restore_turn();
    }
    restore_interrupts(irqs);
}

bool board_restore(void) {
    board_restore_finish();
    const uint32_t irqs = save_and_disable_interrupts();
    board_restore_press();
    board_restore_turn();
    const bool pulse = board_restore_data.low;
    board_restore_finish();
    restore_interrupts(irqs);
    return pulse;
}

#endif
