// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 (U1501): control ports, paddle select, the keyboard matrix and
// RESTORE (#183). Main board README, "CIA 1, keyboard and joysticks".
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
// The keys come from board_set_keys(): the bench's serial link for now, the
// USB keyboard later (#12). Its RESTORE key works already (#92).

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
// them as timer outputs, which can be every other cycle. So outputs() works
// out the lines for all four of their levels whenever anything else
// changes, and such a call only looks them up.
static uint32_t timer_low[4];  // by PB6 and PB7, the other levels as at the last full call
static bool timer_low_ok;

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    uint32_t low;
    if (!matrix_now->keyed) {
        low = pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu];  // as fast as without the matrix
    } else if (timer_low_ok && !(changed & ~0xC000u)) {
        low = timer_low[(levels >> 14) & 3u];
    } else {
        low = lines_low(levels);
        timer_low_ok = (matrix_now->keyed & 0xC000u) != 0;
        if (timer_low_ok) {
            for (uint32_t i = 0; i < 4; i++) {
                timer_low[i] = lines_low((levels & ~0xC000u) | (i << 14));
            }
        }
    }
    const uint32_t high = low ^ LINES;
    sio_hw->gpio_oe_clr = high << LINE0;
    sio_hw->gpio_oe_set = low << LINE0;
    sio_hw->gpio_hi_oe_clr = high >> (32 - LINE0);
    sio_hw->gpio_hi_oe_set = low >> (32 - LINE0);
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
    timer_low_ok = false;  // the loop calls outputs() for all levels next
    return matrix_now->keyed;
}

bool board_set_keys(uint64_t keys) {
    // Only once core 1 has taken up the last change may the other matrix be
    // set up: it may be in use until then.
    if (cia_bus_board_pending()) {
        return false;
    }
    const unsigned next = matrix_next ^ 1u;
    cia_matrix_set(&matrix[next], keys);
    matrix_next = next;
    cia_bus_board_changed();
    return true;
}

uint64_t board_keys(void) { return matrix[matrix_next].keys; }

// RESTORE (#92, restore.h): ~NMI low for 20 us, the length of the original
// one-shot's pulse, once per press. Open drain: only the output enable
// changes. From flash, as a press is rare: the watcher's hook only looks at
// board_restore_busy() otherwise. In RAM it would move the bus loop.
restore_t board_restore_data;

void board_restore_press(void) { restore_press(&board_restore_data); }

uint32_t board_restore_turn(void) {
    const uint32_t pin = 1u << CIA1_GPIO_NMI;
    const bool was_low = board_restore_data.low;
    const uint32_t wait = restore_turn(&board_restore_data, time_us_32(), (sio_hw->gpio_in & pin) != 0);
    if (board_restore_data.low && !was_low) {
        sio_hw->gpio_oe_set = pin;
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

#define IN_MASK (LINES << LINE0)
#define IN_HI_MASK (LINES >> (32 - LINE0))  // GPIO32 to GPIO39

// CIA 1's ~PC is not connected. PB6 and PB7 as timer outputs have no pins,
// but are rows of the matrix: outputs() takes them while they have keys
// (refresh()), and nothing else needs them.
static uint32_t no_timer_pins;
const cia_board_t board = {.pins = pins,
                           .pins_levels = pins_keys,
                           .outputs = outputs,
                           .refresh = refresh,
                           .in_mask = IN_MASK,
                           .in_mask_hi = IN_HI_MASK,
                           .pins_only = 0,
                           .pc_mask = 0,
                           .timer_togl = &no_timer_pins,
                           .timer_shift = 0,
                           .heartbeat_hi = 1u << (45 - 32)};

#endif
