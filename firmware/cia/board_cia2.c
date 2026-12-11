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
#define LO_PORTS ((1u << CIA2_GPIO_PA2) | (1u << CIA2_GPIO_VA14N) | \
                  (1u << CIA2_GPIO_VA15N) | (0x1Fu << CIA2_GPIO_PB0))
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

// What the outputs were last set from; the pins only change with these.
static uint32_t last_out = 0xFFFFFFFFu;
// The port output levels, as inputs() last worked them out.
static uint8_t pa_level = 0xFF, pb_level = 0xFF;
// The input pins as last read, and whether PRA and PRB must be worked out
// again although they did not change (after outputs()).
static uint32_t last_in, last_in_hi;
static bool inputs_stale = true;

#define IN_MASK ((1u << CIA2_GPIO_VA14N) | (1u << CIA2_GPIO_VA15N) | (1u << CIA2_GPIO_PA2) | \
                 (0x1Fu << CIA2_GPIO_PB0))
#define IN_HI_MASK (0x7u | (1u << (CIA2_GPIO_CLK_IN - 32)) | (1u << (CIA2_GPIO_DATA_IN - 32)))

static void __not_in_flash_func(outputs)(cia_t *cia) {
    const uint32_t pa = cia_pa_out(cia);
    const uint32_t pb = cia_pb_out(cia);
    const uint32_t low67 = cia->ddra & (uint8_t)~cia->pra & 0xC0u;  // PA6, PA7: outputs set to low
    const uint32_t out = pa | (pb << 8) | (low67 << 16);
    if (out == last_out) {
        return;
    }
    last_out = out;

    // Open drain: pull low where the port drives 0. PA0, PA1 on GPIO16,
    // GPIO17, PA2 on GPIO15, PB0 to PB4 on GPIO27 to GPIO31.
    const uint32_t npa = ~pa, npb = ~pb;
    const uint32_t lo = ((npb & 0x1Fu) << CIA2_GPIO_PB0) | ((npa & 0x3u) << CIA2_GPIO_VA14N) |
                        ((npa & 0x4u) << (CIA2_GPIO_PA2 - 2));
    sio_hw->gpio_oe_clr = LO_PORTS & ~lo;
    sio_hw->gpio_oe_set = lo;
    const uint32_t hi = (npb >> 5) & HI_PORTS;
    sio_hw->gpio_hi_oe_clr = HI_PORTS & ~hi;
    sio_hw->gpio_hi_oe_set = hi;

    // Serial bus through U1602 (inverting): a high PA3 to PA5 pulls ATN,
    // CLK, DATA low, and so does PA6 or PA7 as an output set to low.
    const uint32_t bus = (((pa >> 3) & 1u) << (CIA2_GPIO_ATN_OUT - 32)) |
                         ((((pa >> 4) | (low67 >> 6)) & 1u) << (CIA2_GPIO_CLK_OUT - 32)) |
                         ((((pa >> 5) | (low67 >> 7)) & 1u) << (CIA2_GPIO_DATA_OUT - 32));
    sio_hw->gpio_hi_clr = HI_BUS_OUT & ~bus;
    sio_hw->gpio_hi_set = bus;
}

static bool __not_in_flash_func(inputs)(cia_t *cia, bool levels, uint32_t in, uint32_t in_hi) {
    // What PRA and PRB read: the pins, low where the port pulls them low
    // (outputs() may not have done so yet). PA3 to PA5 only drive U1602, so
    // they read as the port drives them; PA6, PA7 read CLK and DATA.
    if (levels) {
        const uint8_t pa = cia_pa_out(cia);
        const uint8_t pb = cia_pb_out(cia);
        if (pa != pa_level || pb != pb_level) {
            pa_level = pa;
            pb_level = pb;
            inputs_stale = true;
        }
    }
    if (in == last_in && in_hi == last_in_hi && !inputs_stale) {
        return false;
    }
    last_in = in;
    last_in_hi = in_hi;
    inputs_stale = false;
    const uint32_t pins = ((in >> CIA2_GPIO_VA14N) & 0x3u) | ((in >> (CIA2_GPIO_PA2 - 2)) & 0x4u);
    const uint8_t ra = (uint8_t)((pins & pa_level) | (pa_level & 0x38u) |
                                 (((in_hi >> (CIA2_GPIO_CLK_IN - 32)) & 1u) << 6) |
                                 (((in_hi >> (CIA2_GPIO_DATA_IN - 32)) & 1u) << 7));
    const uint8_t rb = (uint8_t)((((in >> CIA2_GPIO_PB0) & 0x1Fu) | ((in_hi & 0x7u) << 5)) & pb_level);
    const bool changed = ra != cia->pa_pins || rb != cia->pb_pins;
    cia->pa_pins = ra;
    cia->pb_pins = rb;
    return changed;
}

static void __not_in_flash_func(reset)(cia_t *cia) {
    last_out = 0xFFFFFFFFu;
    outputs(cia);
}

// ~PC (GPIO14) is driven by the bus loop.
const cia_board_t board = {inputs, outputs, reset, IN_MASK, IN_HI_MASK, 1u << CIA2_GPIO_PC};

#endif
