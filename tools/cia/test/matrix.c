// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of CIA 1's keyboard matrix (#183): the controller's tables
// (cia_matrix.h) against cases worked out by hand from the C64's keyboard
// wiring, and against the exerciser's own model (matrix_ref.h) on random
// keys and lines.

#include <stdio.h>
#include <stdlib.h>

#include "cia_matrix.h"
#include "matrix_ref.h"

static int failures;

#define K(c, r) cia_matrix_key(c, r)
#define PA(x) ((uint32_t)(x) & 0xFFu)
#define PB(x) (((uint32_t)(x) & 0xFFu) << 8)

static void expect(const char *what, uint64_t keys, uint32_t lines, uint32_t want) {
    static cia_matrix_t m;
    cia_matrix_set(&m, keys);
    const uint32_t got = cia_matrix_resolve(&m, lines);
    const uint32_t ref = ex_matrix_lines(keys, (uint16_t)lines) | (lines & ~0xFFFFu);
    if (got != want || ref != want) {
        printf("FAIL %s: lines %05x, want %05x, controller %05x, exerciser %05x\n", what, (unsigned)lines,
               (unsigned)want, (unsigned)got, (unsigned)ref);
        failures++;
    }
}

static uint64_t rnd64(void) {
    static uint64_t x = 0x9E3779B97F4A7C15ull;
    x ^= x << 13;
    x ^= x >> 7;
    x ^= x << 17;
    return x;
}

int main(void) {
    // No keys: the lines as they are; bits from 16 up pass through.
    expect("no keys", 0, 0x5A3C7, 0x5A3C7);
    // The KERNAL's scan: column 0 low on port A, RETURN (column 0, row 1)
    // pressed, row 1 reads low on port B.
    expect("scan", K(0, 1), PA(0xFE) | PB(0xFF), PA(0xFE) | PB(0xFD));
    // The same key with another column low: nothing.
    expect("scan other column", K(0, 1), PA(0xFD) | PB(0xFF), PA(0xFD) | PB(0xFF));
    // All columns low (the KERNAL's "any key?" test): every row with a key.
    expect("any key", K(3, 7) | K(5, 2), PA(0x00) | PB(0xFF), PA(0x00) | PB(0x7B));
    // Reversed: a row driven low reads on the column.
    expect("reversed", K(6, 4), PA(0xFF) | PB(0xEF), PA(0xBF) | PB(0xEF));
    // Ghosting: keys at (0,0), (0,1) and (1,0); column 1 low pulls row 0
    // low, that column 0, that row 1, so (1,1) reads as pressed too.
    expect("ghost", K(0, 0) | K(0, 1) | K(1, 0), PA(0xFD) | PB(0xFF), PA(0xFC) | PB(0xFC));
    // Without the third key, no ghost.
    expect("no ghost", K(0, 0) | K(0, 1), PA(0xFD) | PB(0xFF), PA(0xFD) | PB(0xFF));
    // A chain through four keys: column 7 to row 3, column 2, row 5, column 4.
    expect("chain", K(7, 3) | K(2, 3) | K(2, 5) | K(4, 5), PA(0x7F) | PB(0xFF), PA(0x6B) | PB(0xD7));
    // Joystick in control port 1 (port B), up (PB0): reads as the keys of
    // row 0 in the column the KERNAL drives low, here DEL (0,0) without a
    // key: row 0 is low anyway, the columns stay. With key (3,0) pressed,
    // column 3 reads low.
    expect("joystick 1", 0, PA(0xFF) | PB(0xFE), PA(0xFF) | PB(0xFE));
    expect("joystick 1 and key", K(3, 0), PA(0xFF) | PB(0xFE), PA(0xF7) | PB(0xFE));
    // Joystick in control port 2 (port A), fire (PA4) with the KERNAL's
    // scan of another column: rows with keys in column 4 read low.
    expect("joystick 2 fire", K(4, 6) | K(1, 2), PA(0xED) | PB(0xFF), PA(0xED) | PB(0xBB));
    // Both ports driving: a key between an output low and one high reads low
    // on both.
    expect("output against output", K(2, 2), PA(0xFB) | PB(0xFF), PA(0xFB) | PB(0xFB));
    // Every key pressed, one line low: all low.
    expect("all keys", ~0ull, PA(0xFF) | PB(0x7F), 0);

    // Random keys and lines: controller against exerciser.
    static cia_matrix_t m;
    unsigned n = 0;
    for (unsigned set = 0; set < 4000; set++) {
        uint64_t keys = rnd64();
        const unsigned density = set % 4;  // dense to sparse
        for (unsigned i = 0; i < density; i++) {
            keys &= rnd64();
        }
        cia_matrix_set(&m, keys);
        for (unsigned j = 0; j < 200; j++) {
            uint32_t lines = (uint32_t)rnd64();
            lines |= (uint32_t)rnd64() & 0xFFFFu;  // mostly high, as on the board
            const uint32_t got = cia_matrix_resolve(&m, lines);
            const uint32_t ref = ex_matrix_lines(keys, (uint16_t)lines) | (lines & ~0xFFFFu);
            n++;
            if (got != ref) {
                if (failures++ < 10) {
                    printf("FAIL random: keys %016llx lines %05x controller %05x exerciser %05x\n",
                           (unsigned long long)keys, (unsigned)lines, (unsigned)got, (unsigned)ref);
                }
            }
        }
    }
    printf("matrix: %d failures (13 cases, %u random)\n", failures, n);
    return failures != 0;
}
