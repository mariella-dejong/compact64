// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The keyboard matrix of CIA 1, see cia_matrix.h.

#include "cia_matrix.h"

void cia_matrix_set(cia_matrix_t *m, uint64_t keys) {
    // The group of each line (bit 0 to 7: column, 8 to 15: row): its own
    // line, then joined along the keys until nothing changes.
    uint16_t group[16];
    for (unsigned i = 0; i < 16; i++) {
        group[i] = (uint16_t)(1u << i);
    }
    m->keyed = 0;
    for (bool again = true; again;) {
        again = false;
        for (unsigned c = 0; c < 8; c++) {
            for (unsigned r = 0; r < 8; r++) {
                if (!(keys & cia_matrix_key(c, r))) {
                    continue;
                }
                m->keyed |= (uint16_t)((1u << c) | (1u << (8u + r)));
                const uint16_t both = group[c] | group[8u + r];
                if (both != group[c] || both != group[8u + r]) {
                    for (unsigned i = 0; i < 16; i++) {
                        if (both & (1u << i)) {
                            group[i] = both;
                        }
                    }
                    again = true;
                }
            }
        }
    }
    for (unsigned set = 0; set < 256; set++) {
        uint16_t cols = 0, rows = 0;
        for (unsigned i = 0; i < 8; i++) {
            if (set & (1u << i)) {
                cols |= group[i];
                rows |= group[8u + i];
            }
        }
        m->low_of_cols[set] = cols;
        m->low_of_rows[set] = rows;
    }
    m->keys = keys;
}
