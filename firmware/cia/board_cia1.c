// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 (U1501): control ports, paddle select, the keyboard matrix and
// RESTORE (#183; its pulse is in board_restore.c). Main board README, "CIA 1,
// keyboard and joysticks".
//
// The keyboard matrix exists only here (cia_matrix.h): PA0 to PA7 are its
// columns and PB0 to PB7 its rows, and ten of those lines are also the
// joystick lines of the two control ports, open drain against 10k pull-ups
// and not in bit order on the GPIOs. PA6 and PA7 also select the paddles.
// What PRA and PRB read: the lines as the port outputs, the joysticks and
// the pressed keys leave them, with ghosting. What the controller pulls low
// on its pins: the lines as the outputs and the keys leave them, so a key
// that joins PB4 to a low column pulls ~LP low too, as on the original
// board. Not the lows that come from a joystick through the keys: the
// controller could not tell its own low on a line from a joystick's after
// that, and would hold the line low for good. They do read as on the
// original board.
//
// The keys come from the USB keyboard (#12, usb_keys.c), in steps, or from the
// bench's serial link, at once (board_set_keys()).

#include "board.h"

#if CIA_UNIT == 1

#include "cia_matrix.h"
#include "hardware/gpio.h"
#include "hardware/structs/sio.h"
#include "hardware/sync.h"
#include "pico.h"
#include "pico/time.h"

// The hooks run in the bus loop on every cycle that needs them: as fast as
// the library (the sketch is built with -Os).
#pragma GCC optimize("O3")

const char board_name[] = "cia1";
const unsigned board_heartbeat_gpio = 45;  // also in board.heartbeat_hi

// D0 to D7, CNT, SP, ~IRQ, ~NMI, the port lines (GPIO28 to GPIO39, with
// PA6, PA7 and ~LP) and USB_EN (U1502 is on +5V).
const uint32_t board_gate_lo = (0xFFu << CIA_GPIO_D0) | (1u << CIA_GPIO_CNT) | (1u << CIA_GPIO_SP) |
                               (1u << CIA_GPIO_IRQ) | (1u << CIA1_GPIO_NMI) | (0xFu << 28);
const uint32_t board_gate_hi = 0xFFu | (1u << (CIA1_GPIO_USB_EN - 32));

// All port lines are on GPIO28 to GPIO39: 12 bits side by side, from GPIO28
// up (a line number here is the GPIO less 28). The tables turn port levels
// into the lines to pull low and the lines into port bits, as the bits are
// not in order. board_init() fills them; they are in RAM for the bus loop.
#define LINE0 28
#define LINES 0xFFFu
static uint16_t pull_pa[256], pull_pb[32];  // by the port's levels
static uint16_t bits_lo[16], bits_hi[256];  // by GPIO28 to GPIO31, GPIO32 to GPIO39

// The keys: core 0 sets up the matrix that is not in use and hands it over
// with cia_bus_board_changed(); refresh() takes it up on core 1.
static cia_matrix_t matrix[2];
static const cia_matrix_t *matrix_now = &matrix[0];
static volatile unsigned matrix_next;
static cia_matrix_build_t matrix_build;  // of the one not in use, for board_keys_step()
static bool matrix_building;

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

// The lines to pull low for the port output levels: the outputs set to low,
// and the lines that the keys join to them.
static __force_inline uint32_t lines_low(uint32_t levels) {
    levels = cia_matrix_resolve(matrix_now, levels);
    return pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu];
}

// When PB6 or PB7 has keys, the loop calls outputs() for every change of
// them as timer outputs, which can be every other cycle. So outputs() keeps
// the lines for each of their four levels once it has worked them out, until
// anything else changes. It works out one at a time, as the pins are due.
static uint32_t timer_low[4];  // by PB6 and PB7, the other levels as at the last full call
static uint32_t timer_low_known;

static __force_inline void pull_low(uint32_t low) {
    const uint32_t high = low ^ LINES;
    sio_hw->gpio_oe_clr = high << LINE0;
    sio_hw->gpio_oe_set = low << LINE0;
    sio_hw->gpio_hi_oe_clr = high >> (32 - LINE0);
    sio_hw->gpio_hi_oe_set = low >> (32 - LINE0);
}

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    if (!matrix_now->keyed) {
        pull_low(pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu]);  // as fast as without the matrix
    } else {
        if (changed & ~0xC000u) {
            timer_low_known = 0;
        }
        const uint32_t i = (levels >> 14) & 3u;
        if (!(timer_low_known & (1u << i))) {
            timer_low_known |= 1u << i;
            timer_low[i] = lines_low(levels);
        }
        pull_low(timer_low[i]);
    }
}

// What outputs() writes for these levels.
static void __not_in_flash_func(lines)(uint32_t levels, uint32_t oe[4]) {
    const uint32_t low = lines_low(levels), high = low ^ LINES;
    oe[0] = high << LINE0;
    oe[1] = low << LINE0;
    oe[2] = high >> (32 - LINE0);
    oe[3] = low >> (32 - LINE0);
}

// in and in_hi hold only the port lines (the masks below). Without keys:
// the lines; the loop leaves out those that the port pulls low.
static uint32_t __not_in_flash_func(pins)(uint32_t in, uint32_t in_hi, uint32_t levels) {
    (void)levels;
    return (uint32_t)bits_lo[in >> LINE0] | bits_hi[in_hi];
}

// With keys: the lines also read low where the keys join them to a line
// that the port outputs pull low (before the pins follow), or the pins. Only
// the levels of the lines with keys count: the loop leaves out the others,
// and does not call this when they change.
static uint32_t __not_in_flash_func(pins_keys)(uint32_t in, uint32_t in_hi, uint32_t levels) {
    const cia_matrix_t *const m = matrix_now;
    return cia_matrix_resolve(m, ((uint32_t)bits_lo[in >> LINE0] | bits_hi[in_hi]) & (levels | ~(uint32_t)m->keyed));
}

static uint32_t __not_in_flash_func(refresh)(void) {
    matrix_now = &matrix[matrix_next];
    timer_low_known = 0;  // the loop calls outputs() for all levels next
    return matrix_now->keyed;
}

bool board_keys_begin(uint64_t keys) {
    // Only once core 1 has taken up the last change may the other matrix be
    // set up: it may be in use until then.
    if (cia_bus_board_pending()) {
        return false;
    }
    cia_matrix_begin(&matrix[matrix_next ^ 1u], &matrix_build, keys);
    matrix_building = true;
    return true;
}

bool board_keys_step(void) {
    if (matrix_building && cia_matrix_step(&matrix[matrix_next ^ 1u], &matrix_build)) {
        matrix_building = false;
        matrix_next = matrix_next ^ 1u;
        cia_bus_board_changed();  // core 1 takes all of it at once
    }
    return !matrix_building;
}

bool board_keys_ready(void) { return !cia_bus_board_pending(); }

bool board_set_keys(uint64_t keys) {
    if (!board_keys_begin(keys)) {
        return false;
    }
    while (!board_keys_step()) {
    }
    return true;
}

uint64_t board_keys(void) { return matrix[matrix_next].keys; }

#define IN_MASK (LINES << LINE0)
#define IN_HI_MASK (LINES >> (32 - LINE0))  // GPIO32 to GPIO39

// CIA 1's ~PC is not connected. PB6 and PB7 as timer outputs have no pins,
// but are rows of the matrix: outputs() takes them while they have keys
// (refresh()), and nothing else needs them.
static uint32_t no_timer_pins;
const cia_board_t board = {.pins = pins,
                           .pins_levels = pins_keys,
                           .outputs = outputs,
                           .lines = lines,
                           .refresh = refresh,
                           .in_mask = IN_MASK,
                           .in_mask_hi = IN_HI_MASK,
                           .pins_only = 0,
                           .pc_mask = 0,
                           .timer_togl = &no_timer_pins,
                           .timer_shift = 0,
                           .heartbeat_hi = 1u << (45 - 32)};

#endif
