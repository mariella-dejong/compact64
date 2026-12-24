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

// The keys: core 0 sets up the matrix that is not in use, with the lines to
// pull low for it, and hands both over with cia_bus_board_changed();
// refresh() takes them up on core 1, which has no time to work them out (#290).
//
// joined: what pins_keys() returns with all pins high, by the levels of PB6
// and PB7: the port bits that those two pull low through keys.
//
// low: the lines to pull low for each of the four levels of PB6 and PB7, with
// the other levels as in low_levels, where low_known has its bit. When PB6 or
// PB7 has keys, the loop calls outputs() for every change of them as timer
// outputs, which can be every other cycle. So outputs() keeps the lines once
// it has worked them out, until anything else changes. It works out one at a
// time, as the pins are due.
typedef struct {
    cia_matrix_t matrix;
    uint32_t low[4];
    uint32_t low_levels;  // only for refresh(): outputs() does not keep it
    uint32_t low_known;
    uint32_t joined[4];
} keys_t;
static keys_t keys[2];
static keys_t *volatile keys_now = &keys[0];   // core 1's
static keys_t *volatile keys_next = &keys[0];  // core 0's: the last one handed over

static keys_t *keys_other(void) { return keys_next == &keys[0] ? &keys[1] : &keys[0]; }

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
static __force_inline uint32_t lines_low(const cia_matrix_t *m, uint32_t levels) {
    levels = cia_matrix_resolve(m, levels);
    return pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu];
}

static __force_inline void pull_low(uint32_t low) {
    const uint32_t high = low ^ LINES;
    sio_hw->gpio_oe_clr = high << LINE0;
    sio_hw->gpio_oe_set = low << LINE0;
    sio_hw->gpio_hi_oe_clr = high >> (32 - LINE0);
    sio_hw->gpio_hi_oe_set = low >> (32 - LINE0);
}

static void __not_in_flash_func(outputs)(uint32_t levels, uint32_t changed) {
    keys_t *const now = keys_now;
    if (!now->matrix.keyed) {
        pull_low(pull_pa[levels & 0xFFu] | pull_pb[(levels >> 8) & 0x1Fu]);  // as fast as without the matrix
    } else {
        if (changed & ~0xC000u) {
            now->low_known = 0;
        }
        const uint32_t i = (levels >> 14) & 3u;
        if (!(now->low_known & (1u << i))) {
            now->low_known |= 1u << i;
            now->low[i] = lines_low(&now->matrix, levels);
        }
        pull_low(now->low[i]);
    }
}

// What outputs() writes for these levels.
static void __not_in_flash_func(lines)(uint32_t levels, uint32_t oe[4]) {
    const uint32_t low = lines_low(&keys_now->matrix, levels), high = low ^ LINES;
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
    const cia_matrix_t *const m = &keys_now->matrix;
    return cia_matrix_resolve(m, ((uint32_t)bits_lo[in >> LINE0] | bits_hi[in_hi]) & (levels | ~(uint32_t)m->keyed));
}

// The lines come from core 0, unless a level other than PB6 and PB7 changed
// since it worked them out. Always set, even if they stay as they are: a test
// for that takes about as long.
static uint32_t __not_in_flash_func(refresh)(uint32_t levels, uint32_t joined[4]) {
    keys_t *const next = keys_next;
    keys_now = next;
    joined[0] = next->joined[0];
    joined[1] = next->joined[1];
    joined[2] = next->joined[2];
    joined[3] = next->joined[3];
    if (__builtin_expect(!((levels ^ next->low_levels) & 0x3FFFu), 1)) {
        pull_low(next->low[(levels >> 14) & 3u]);
    } else {
        outputs(levels, 0xFFFFu);
    }
    return next->matrix.keyed;
}

// Core 0: the lines of `next` for the port output levels as they are now.
// From flash, so the first round may take a few cycles; another one follows
// if a port was written meanwhile.
static void work_out_lines(keys_t *next) {
    uint32_t levels = cia_bus_levels();
    for (unsigned tries = 0; tries < 4; tries++) {
        next->low_levels = levels;
        for (uint32_t i = 0; i < 4; i++) {
            next->low[i] = lines_low(&next->matrix, (levels & 0x3FFFu) | (i << 14));
        }
        const uint32_t was = levels;
        levels = cia_bus_levels();
        if (!((levels ^ was) & 0x3FFFu)) {
            break;
        }
    }
    next->low_known = 0xFu;
    for (uint32_t i = 0; i < 4; i++) {
        next->joined[i] =
            cia_matrix_resolve(&next->matrix, (0x3FFFu | (i << 14) | ~(uint32_t)next->matrix.keyed) & 0xFFFFu);
    }
}

bool board_set_keys(uint64_t pressed) {
    // Only once core 1 has taken up the last change may the other matrix be
    // set up: it may be in use until then.
    if (cia_bus_board_pending()) {
        return false;
    }
    keys_t *const next = keys_other();
    cia_matrix_set(&next->matrix, pressed);
    work_out_lines(next);
    keys_next = next;
    cia_bus_board_changed();  // core 1 takes all of it at once
    return true;
}

uint64_t board_keys(void) { return keys_next->matrix.keys; }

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
