// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The C64 keyboard matrix of CIA 1 (#183): 64 keys, each a switch between a
// line of port A (a column, PA0 to PA7) and one of port B (a row, PB0 to
// PB7). The matrix has no diodes, so a pressed key joins its two lines, and
// a line is low when anything holds it low: an output set to low, a
// joystick, or another line joined to it by pressed keys. That last part is
// the ghosting: with three keys of a rectangle pressed, the fourth corner
// reads as pressed too.
//
// A line set high by an output does not win against a low either. A 6526
// drives its port lines low hard (3.2 mA at 0.4 V), but holds them high only
// with weak pull-ups: passive ones of about 5k and active ones that source
// 1 mA typical at 2.4 V (its datasheet: "Port A and B have passive pull-up
// devices as well as active pull-ups"). So a joystick that grounds a line of
// port A while the KERNAL sets it high reads as low, which is how a joystick
// in control port 2 shows up as keys.
// The controller can only pull its lines low (open drain, main board README,
// "CIA 1, keyboard and joysticks"), so it has no other choice anyway.
//
// Keys: bit 8 * column + row of a 64-bit word, 1 = pressed. Column c is PA
// bit c, row r is PB bit r, as in the C64's keyboard table (for example
// RETURN is column 0, row 1).
//
// Since a key joins two lines, the pressed keys split the 16 lines into
// groups that are joined to each other, and a line is low when any line of
// its group is held low. cia_matrix_set() works out the groups and puts them
// in two tables, so that cia_matrix_resolve() takes two loads and no loop.
// That runs in the CIA's bus loop.
//
// Working them out takes tens of microseconds. cia_matrix_begin() and
// cia_matrix_step() do it in short steps, for core 0 next to the port pin
// watcher (the USB keyboard, #12).

#ifndef CIA_MATRIX_H
#define CIA_MATRIX_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    // By the set of low columns (1 = low): the lines of their groups, PA in
    // bits 0 to 7 and PB in bits 8 to 15. And by the set of low rows.
    uint16_t low_of_cols[256];
    uint16_t low_of_rows[256];
    uint16_t keyed;  // the lines with a pressed key
    uint64_t keys;
} cia_matrix_t;

static inline uint64_t cia_matrix_key(unsigned col, unsigned row) { return 1ull << (8u * col + row); }

void cia_matrix_set(cia_matrix_t *m, uint64_t keys);

// The same in CIA_MATRIX_STEPS steps: one row's keys or CIA_MATRIX_SETS
// entries of both tables each. cia_matrix_step() returns true with the last
// one; until then *m must not be in use.
#define CIA_MATRIX_SETS 8u
#define CIA_MATRIX_STEPS (8u + 256u / CIA_MATRIX_SETS)
typedef struct {
    uint16_t group[16];  // the lines joined to each line, itself included
    unsigned step;
} cia_matrix_build_t;
void cia_matrix_begin(cia_matrix_t *m, cia_matrix_build_t *b, uint64_t keys);
bool cia_matrix_step(cia_matrix_t *m, cia_matrix_build_t *b);

// The lines with the keys: `lines` holds what pulls them low from outside the
// matrix (outputs, joysticks; 0 = low), PA in bits 0 to 7 and PB in bits 8
// to 15; the result is the same with every line that pressed keys join to a
// low line also low. Bits from 16 up pass through.
static inline uint32_t cia_matrix_resolve(const cia_matrix_t *m, uint32_t lines) {
    return lines & ~(uint32_t)(m->low_of_cols[(lines & 0xFFu) ^ 0xFFu] | m->low_of_rows[((lines >> 8) & 0xFFu) ^ 0xFFu]);
}

#ifdef __cplusplus
}
#endif

#endif
