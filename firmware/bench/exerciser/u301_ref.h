// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Reference model of U301 (the PLA replacement, #93) for the exerciser's
// U301 mode: a port of hardware/main-board/cpld/test/ref_u301.py to C. The
// PLA part is evaluated from the same fuse table (section 2.6 of "The C64
// PLA Dissected"), copied character for character; the glue logic follows
// the same 74LS139, 7408 and 7406 wiring. tools/bench/sim checks this port
// against ref_u301.py for all 2^21 vectors.

#ifndef EXERCISER_U301_REF_H
#define EXERCISER_U301_REF_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The bits of a test vector, in the order of ref_u301.VECTOR_BITS.
enum {
    U301_N_CAS, U301_N_LORAM, U301_N_HIRAM, U301_N_CHAREN, U301_N_VA14,
    U301_A15, U301_A14, U301_A13, U301_A12, U301_BA, U301_AEC, U301_R_W,
    U301_N_EXROM, U301_N_GAME, U301_VA5, U301_VA4,
    U301_A8, U301_A9, U301_A10, U301_A11, U301_N_DMA,
    U301_N_INPUTS
};
#define U301_VECTORS (1u << U301_N_INPUTS)

// The outputs, in the order of ref_u301.OUTPUT_ORDER: bit n of
// u301_ref() is output n.
enum {
    U301_O_N_CASRAM, U301_O_N_BASIC, U301_O_N_KERNAL, U301_O_N_CHAROM, U301_O_GR_W, U301_O_N_ROML,
    U301_O_N_ROMH, U301_O_N_VIC, U301_O_N_SID, U301_O_N_CIA1, U301_O_N_CIA2, U301_O_N_IO1, U301_O_N_IO2,
    U301_O_N_COLORAM, U301_O_N_AEC, U301_O_CAEC, U301_O_RDY, U301_O_AEC_N_OE, U301_O_N_BUF_OE,
    U301_N_OUTPUTS
};
#define U301_ALL_OUTPUTS ((1u << U301_N_OUTPUTS) - 1u)

extern const char *const u301_input_names[U301_N_INPUTS];
extern const char *const u301_output_names[U301_N_OUTPUTS];

// Compiles the fuse table; call once before u301_ref().
void u301_ref_init(void);
// The expected outputs (pin levels) for vector v. With `enable` low
// (PLA_ENABLE), every output is high.
uint32_t u301_ref(uint32_t v, bool enable);

#ifdef __cplusplus
}
#endif

#endif
