// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 (U1501): control ports and paddle select (#183). The joystick lines
// are open drain against 10k pull-ups and not in bit order on the GPIOs.
// Main board README, "CIA 1, keyboard and joysticks".
//
// Not yet: the keyboard matrix (with ghosting and its interaction with the
// joystick lines), the USB keyboard (#12) and RESTORE (#92). Until then PRA
// and PRB read the joystick lines, and the bits without a pin read as the
// port drives them.

#include "board.h"

#if CIA_UNIT == 1

#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#include "pico.h"

// The hooks run in the bus loop on every cycle that needs them: as fast as
// the library (the sketch is built with -Os).
#pragma GCC optimize("O3")

const char board_name[] = "cia1";
const unsigned board_heartbeat_gpio = 45;

// All port lines are on GPIO28 to GPIO39: 12 bits side by side, from GPIO28
// up (a line number here is the GPIO less 28). The tables turn port levels
// into the lines to pull low and the lines into port bits, as the bits are
// not in order. board_init() fills them; they are in RAM for the bus loop.
#define LINE0 28
#define LINES 0xFFFu
static uint16_t pull_pa[256], pull_pb[32];  // by the port's levels
static uint16_t bits_lo[16], bits_hi[256];  // by GPIO28 to GPIO31, GPIO32 to GPIO39

// The line of port bit `bit` (PA0 to PA7, PB0 to PB7), or -1 without a pin.
static int line_of(unsigned bit) {
    if (bit < 5) {
        return cia1_pa_gpio[bit] - LINE0;
    }
    if (bit == 6 || bit == 7) {
        return (bit == 6 ? CIA1_GPIO_PA6 : CIA1_GPIO_PA7) - LINE0;
    }
    return bit >= 8 && bit < 13 ? cia1_pb_gpio[bit - 8] - LINE0 : -1;
}

void board_init(void) {
    gpio_init(CIA1_GPIO_USB_EN);  // keyboard port off
    gpio_put(CIA1_GPIO_USB_EN, false);
    gpio_set_dir(CIA1_GPIO_USB_EN, GPIO_OUT);
    gpio_init(CIA1_GPIO_USB_FLT);
    gpio_init(CIA1_GPIO_NMI);  // open drain, released
    gpio_disable_pulls(CIA1_GPIO_NMI);
    gpio_put(CIA1_GPIO_NMI, false);

    uint32_t lines = 0;
    for (unsigned bit = 0; bit < 16; bit++) {
        const int line = line_of(bit);
        if (line < 0) {
            // No pin: reads as the port drives it.
            for (unsigned i = 0; i < 16; i++) {
                bits_lo[i] |= (uint16_t)(1u << bit);
            }
            continue;
        }
        gpio_init((unsigned)line + LINE0);
        gpio_disable_pulls((unsigned)line + LINE0);
        gpio_put((unsigned)line + LINE0, false);  // open drain: the output enable pulls low
        lines |= 1u << line;
        for (unsigned v = 0; v < 256; v++) {
            if (bit < 8 && !(v & (1u << bit))) {
                pull_pa[v] |= (uint16_t)(1u << line);
            }
            if (bit >= 8 && v < 32 && !(v & (1u << (bit - 8)))) {
                pull_pb[v] |= (uint16_t)(1u << line);  // PB4 also pulls ~LP (GPIO38)
            }
            if (line < 4 && v < 16 && (v & (1u << line))) {
                bits_lo[v] |= (uint16_t)(1u << bit);
            }
            if (line >= 4 && (v & (1u << (line - 4)))) {
                bits_hi[v] |= (uint16_t)(1u << bit);
            }
        }
    }
    if (lines != LINES) {
        panic("CIA 1 port lines do not match the pin map");
    }
}

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    (void)changed;
    const uint32_t low = pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu];
    const uint32_t high = low ^ LINES;
    sio_hw->gpio_oe_clr = high << LINE0;
    sio_hw->gpio_oe_set = low << LINE0;
    sio_hw->gpio_hi_oe_clr = high >> (32 - LINE0);
    sio_hw->gpio_hi_oe_set = low >> (32 - LINE0);
}

// in and in_hi hold only the port lines (the masks below).
static uint32_t __not_in_flash_func(pins)(uint32_t in, uint32_t in_hi) {
    return (uint32_t)bits_lo[in >> LINE0] | bits_hi[in_hi];
}

#define IN_MASK (LINES << LINE0)
#define IN_HI_MASK (LINES >> (32 - LINE0))  // GPIO32 to GPIO39

// CIA 1's ~PC is not connected, nor are PB6 and PB7.
static uint32_t no_timer_pins;
const cia_board_t board = {pins, outputs, IN_MASK, IN_HI_MASK, 0, 0, &no_timer_pins, 0};

#endif
