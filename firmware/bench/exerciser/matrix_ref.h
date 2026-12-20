// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The exerciser's own model of CIA 1's keyboard matrix (#183), to check the
// controller's (cia_matrix.h) against: written apart from it and as plainly
// as possible, key by key, without its tables.
//
// lines: PA0 to PA7 in bits 0 to 7, PB0 to PB7 in bits 8 to 15, 0 where
// something outside the matrix holds the line low. keys: bit 8 * column +
// row, column c on PA bit c, row r on PB bit r. A pressed key joins its two
// lines; a line joined to a low line is low too (no diodes, so ghosting).

#ifndef EX_MATRIX_REF_H
#define EX_MATRIX_REF_H

#include <stdbool.h>
#include <stdint.h>

static inline uint16_t ex_matrix_lines(uint64_t keys, uint16_t lines) {
    bool again = true;
    while (again) {
        again = false;
        for (unsigned col = 0; col < 8; col++) {
            for (unsigned row = 0; row < 8; row++) {
                if (!((keys >> (8u * col + row)) & 1u)) {
                    continue;
                }
                const uint16_t a = (uint16_t)(1u << col), b = (uint16_t)(1u << (8u + row));
                const bool a_low = !(lines & a), b_low = !(lines & b);
                if (a_low != b_low) {
                    lines &= (uint16_t)~(a | b);
                    again = true;
                }
            }
        }
    }
    return lines;
}

#endif
