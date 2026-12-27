// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The keyboard matrix of CIA 1, see cia_matrix.h.

#include "cia_matrix.h"

void cia_matrix_begin(cia_matrix_t *m, cia_matrix_build_t *b, uint64_t keys) {
    // The group of each line (bit 0 to 7: column, 8 to 15: row): its own
    // line, until a key joins it to others.
    for (unsigned i = 0; i < 16; i++) {
        b->group[i] = (uint16_t)(1u << i);
    }
    b->step = 0;
    m->keyed = 0;
    m->keys = keys;
}

bool cia_matrix_step(cia_matrix_t *m, cia_matrix_build_t *b) {
    uint16_t *const group = b->group;
    const unsigned step = b->step++;
    if (step < 8) {
        // The keys of a row join the groups of their columns and of the row.
        // Every line of the new group gets it, so the groups are right for
        // the rows so far, and after the last row for all keys.
        const unsigned row = 8u + step;
        uint32_t lines = 0, both = group[row];
        for (unsigned c = 0; c < 8; c++) {
            if (m->keys & cia_matrix_key(c, step)) {
                lines |= 1u << c;
                both |= group[c];
            }
        }
        if (lines) {
            m->keyed |= (uint16_t)(lines | (1u << row));
            for (unsigned i = 0; i < 16; i++) {
                if (both & (1u << i)) {
                    group[i] = (uint16_t)both;
                }
            }
        }
        return false;
    }
    // A set of low lines: the set without its lowest line, whose entry comes
    // before it, and that line's group.
    const unsigned from = (step - 8u) * CIA_MATRIX_SETS;
    for (unsigned set = from; set < from + CIA_MATRIX_SETS; set++) {
        uint16_t cols = 0, rows = 0;
        if (set) {
            const unsigned rest = set & (set - 1u), i = (unsigned)__builtin_ctz(set);
            cols = m->low_of_cols[rest] | group[i];
            rows = m->low_of_rows[rest] | group[8u + i];
        }
        m->low_of_cols[set] = cols;
        m->low_of_rows[set] = rows;
    }
    return step == CIA_MATRIX_STEPS - 1u;
}

void cia_matrix_set(cia_matrix_t *m, uint64_t keys) {
    cia_matrix_build_t b;
    cia_matrix_begin(m, &b, keys);
    while (!cia_matrix_step(m, &b)) {
    }
}
