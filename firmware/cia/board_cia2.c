// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 2 (U1601): VIC-II bank, serial bus and user port (#184). All port
// lines are open drain against pull-ups, except the three inputs of the
// serial bus driver U1602, where high pulls the bus line low. Main board
// README, "CIA 2, serial port and user port".

#include "board.h"

#if CIA_UNIT == 2

#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#include "pico.h"

// The hooks run in the bus loop on every cycle that needs them: as fast as
// the library (the sketch is built with -Os).
#pragma GCC optimize("O3")

const char board_name[] = "cia2";
const unsigned board_heartbeat_gpio = 47;

// Open-drain lines in GPIO0 to GPIO31 and GPIO32 to GPIO47.
#define LO_PA ((1u << CIA2_GPIO_PA2) | (1u << CIA2_GPIO_VA14N) | (1u << CIA2_GPIO_VA15N))
#define LO_PB (0x1Fu << CIA2_GPIO_PB0)
#define HI_PORTS 0x7u  // PB5 to PB7 on GPIO32 to GPIO34
#define HI_BUS_OUT ((1u << (CIA2_GPIO_ATN_OUT - 32)) | (1u << (CIA2_GPIO_CLK_OUT - 32)) | \
                    (1u << (CIA2_GPIO_DATA_OUT - 32)))

void board_init(void) {
    // The serial bus driver's inputs first, low: the bus released (erratum
    // E9 can leave a pin near 2 V after a reset).
    const unsigned outs[] = {CIA2_GPIO_ATN_OUT, CIA2_GPIO_CLK_OUT, CIA2_GPIO_DATA_OUT};
    for (unsigned i = 0; i < 3; i++) {
        gpio_init(outs[i]);
        gpio_put(outs[i], false);
        gpio_set_dir(outs[i], GPIO_OUT);
    }
    const unsigned ins[] = {CIA2_GPIO_PC, CIA2_GPIO_PA2, CIA2_GPIO_VA14N, CIA2_GPIO_VA15N,
                            CIA2_GPIO_DATA_IN, CIA2_GPIO_CLK_IN};
    for (unsigned i = 0; i < 6; i++) {
        gpio_init(ins[i]);
        gpio_disable_pulls(ins[i]);
        gpio_put(ins[i], false);  // open drain: the output enable pulls low
    }
    for (unsigned g = CIA2_GPIO_PB0; g < CIA2_GPIO_PB0 + 8; g++) {
        gpio_init(g);
        gpio_disable_pulls(g);
        gpio_put(g, false);
    }
}

#define IN_MASK ((1u << CIA2_GPIO_VA14N) | (1u << CIA2_GPIO_VA15N) | (1u << CIA2_GPIO_PA2) | \
                 (0x1Fu << CIA2_GPIO_PB0))
#define IN_HI_MASK (0x7u | (1u << (CIA2_GPIO_CLK_IN - 32)) | (1u << (CIA2_GPIO_DATA_IN - 32)))

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    const uint32_t pa = levels & 0xFFu;
    const uint32_t pb = levels >> 8;

    // Open drain: pull low where the port drives 0. PA0, PA1 on GPIO16,
    // GPIO17, PA2 on GPIO15, PB0 to PB4 on GPIO27 to GPIO31, PB5 to PB7 on
    // GPIO32 to GPIO34.
    const uint32_t npa = ~pa, npb = ~pb;
    if (changed >> 8) {
        const uint32_t lo = (npb & 0x1Fu) << CIA2_GPIO_PB0;
        sio_hw->gpio_oe_clr = LO_PB & ~lo;
        sio_hw->gpio_oe_set = lo;
        const uint32_t hi = (npb >> 5) & HI_PORTS;
        sio_hw->gpio_hi_oe_clr = HI_PORTS & ~hi;
        sio_hw->gpio_hi_oe_set = hi;
    }
    if (changed & 0xFFu) {
        const uint32_t lo = ((npa & 0x3u) << CIA2_GPIO_VA14N) | ((npa & 0x4u) << (CIA2_GPIO_PA2 - 2));
        sio_hw->gpio_oe_clr = LO_PA & ~lo;
        sio_hw->gpio_oe_set = lo;
        // Serial bus through U1602 (inverting): a high PA3 to PA5 pulls ATN,
        // CLK, DATA low, and so does PA6 or PA7 as an output set to low.
        const uint32_t low67 = npa & 0xC0u;
        const uint32_t bus = (((pa >> 3) & 1u) << (CIA2_GPIO_ATN_OUT - 32)) |
                             ((((pa >> 4) | (low67 >> 6)) & 1u) << (CIA2_GPIO_CLK_OUT - 32)) |
                             ((((pa >> 5) | (low67 >> 7)) & 1u) << (CIA2_GPIO_DATA_OUT - 32));
        sio_hw->gpio_hi_clr = HI_BUS_OUT & ~bus;
        sio_hw->gpio_hi_set = bus;
    }
}

static uint32_t __not_in_flash_func(pins)(uint32_t in, uint32_t in_hi, uint32_t levels) {
    (void)levels;
    // PA3 to PA5 only drive U1602, so they read as the port drives them.
    return ((in >> CIA2_GPIO_VA14N) & 0x3u) | ((in >> (CIA2_GPIO_PA2 - 2)) & 0x4u) | 0x38u |
           (((in_hi >> (CIA2_GPIO_CLK_IN - 32)) & 1u) << 6) | (((in_hi >> (CIA2_GPIO_DATA_IN - 32)) & 1u) << 7) |
           (((in >> CIA2_GPIO_PB0) & 0x1Fu) << 8) | ((in_hi & 0x7u) << 13);
}

// PA6 and PA7 read CLK and DATA, whatever the port drives.
// PB6 and PB7 on GPIO33 and GPIO34.
_Static_assert(CIA2_GPIO_PB0 + 6 == 33, "PB6 on GPIO33");
const cia_board_t board = {.pins = pins,
                           .pins_levels = 0,
                           .outputs = outputs,
                           .refresh = 0,
                           .in_mask = IN_MASK,
                           .in_mask_hi = IN_HI_MASK,
                           .pins_only = 0xC0u,
                           .pc_mask = 1u << CIA2_GPIO_PC,
                           .timer_togl = &sio_hw->gpio_hi_oe_togl,
                           .timer_shift = 14 - (33 - 32)};

#endif
