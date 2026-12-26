// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Reference model of U301: see u301_ref.h. The tables below are those of
// hardware/main-board/cpld/test/ref_u301.py; keep them the same.

#include "u301_ref.h"

#include <assert.h>

const char *const u301_input_names[U301_N_INPUTS] = {
    "n_cas", "n_loram", "n_hiram", "n_charen", "n_va14", "a15", "a14", "a13", "a12", "ba", "aec", "r_w",
    "n_exrom", "n_game", "va5", "va4", "a8", "a9", "a10", "a11", "n_dma",
};

const char *const u301_output_names[U301_N_OUTPUTS] = {
    "n_casram", "n_basic", "n_kernal", "n_charom", "gr_w", "n_roml", "n_romh", "n_vic", "n_sid", "n_cia1",
    "n_cia2", "n_io1", "n_io2", "n_coloram", "n_aec", "caec", "rdy", "aec_n_oe", "n_buf_oe",
};

// Section 2.6. '*' = input true, '/' = input inverted, '.' = not used.
// Columns are product terms p0 to p31; row n is PLA input In.
#define N_TERMS 32
static const char *const pla_inputs[16] = {
    "........*..................../*/",  // #CAS     I0
    "*...*......**..**..*............",  // #LORAM   I1
    "****.*...**..**....*.*..........",  // #HIRAM   I2
    "...///...********...............",  // #CHAREN  I3
    "......**........................",  // #VA14    I4
    "******..***************.///**..*",  // A15      I5
    "/*****..***********///*.//*/*..*",  // A14      I6
    "***///../////////////**..*.*/../",  // A13      I7
    "...***..***********.....*.../..*",  // A12      I8
    ".........*.*.*.*.*..............",  // BA       I9
    "//////**///////////////*......./",  // #AEC     I10
    "******../*/*/*/*/*/*.*........./",  // R/#W     I11
    "../.././.....////**/*/*******...",  // #EXROM   I12
    "**/**/*/.****//////./////////...",  // #GAME    I13
    "......//...............*........",  // VA13     I14
    "......**...............*........",  // VA12     I15
};

// '+' = the product term is in the sum. Outputs marked inverted are the
// inverted sum; #CASRAM is the sum itself.
enum { F_CASRAM, F_BASIC, F_KERNAL, F_CHARROM, F_GRW, F_IO, F_ROML, F_ROMH, F_COUNT };
static const struct {
    bool inverted;
    const char *row;
} pla_outputs[F_COUNT] = {
    {false, "++++++++.++++++++++++++++++++.+."},  // #CASRAM
    {true, "+..............................."},   // #BASIC
    {true, ".++............................."},   // #KERNAL
    {true, "...+++++........................"},   // #CHARROM
    {true, "...............................+"},   // #GRW
    {true, ".........++++++++++............."},   // #IO
    {true, "...................++..........."},   // #ROML
    {true, ".....................+++........"},   // #ROMH
};

static uint16_t care[N_TERMS], value[N_TERMS];
static uint32_t sum[F_COUNT];

void u301_ref_init(void) {
    for (unsigned p = 0; p < N_TERMS; p++) {
        care[p] = value[p] = 0;
        for (unsigned bit = 0; bit < 16; bit++) {
            const char c = pla_inputs[bit][p];
            if (c == '*') {
                care[p] |= (uint16_t)(1u << bit);
                value[p] |= (uint16_t)(1u << bit);
            } else if (c == '/') {
                care[p] |= (uint16_t)(1u << bit);
            } else {
                assert(c == '.');
            }
        }
    }
    for (unsigned f = 0; f < F_COUNT; f++) {
        sum[f] = 0;
        for (unsigned p = 0; p < N_TERMS; p++) {
            if (pla_outputs[f].row[p] == '+') {
                sum[f] |= 1u << p;
            }
        }
    }
}

// The PLA's outputs (pin levels) for the input word i: bit F_x.
static unsigned pla(uint32_t i) {
    uint32_t active = 0;
    for (unsigned p = 0; p < N_TERMS; p++) {
        if ((i & care[p]) == value[p]) {
            active |= 1u << p;
        }
    }
    unsigned out = 0;
    for (unsigned f = 0; f < F_COUNT; f++) {
        const bool s = (active & sum[f]) != 0;
        if (s != pla_outputs[f].inverted) {
            out |= 1u << f;
        }
    }
    return out;
}

// One half of a 74LS139: Y0 to Y3 in bits 0 to 3.
static unsigned ls139(unsigned n_g, unsigned a, unsigned b) {
    if (n_g) {
        return 0xFu;
    }
    return 0xFu & ~(1u << (a + 2u * b));
}

#define IN(name) ((v >> (name)) & 1u)

uint32_t u301_ref(uint32_t v, bool enable) {
    if (!enable) {
        return U301_ALL_OUTPUTS;
    }
    // The pins map 1:1 to the PLA's I0 to I15, except that its I10 is ~AEC,
    // which the CPLD makes from AEC.
    const unsigned f = pla((v & 0xFFFFu) ^ (1u << 10));
    // U15A: G = ~I/O, A = A10, B = A11 -> ~VIC, ~SID, ~COLOR, ~CIAS
    const unsigned u15a = ls139((f >> F_IO) & 1u, IN(U301_A10), IN(U301_A11));
    // U15B: G = ~CIAS, A = A8, B = A9 -> ~CIA1, ~CIA2, ~I/O1, ~I/O2
    const unsigned u15b = ls139((u15a >> 3) & 1u, IN(U301_A8), IN(U301_A9));
    const unsigned aec = IN(U301_AEC), n_dma = IN(U301_N_DMA), ba = IN(U301_BA);
    uint32_t o = 0;
    o |= (uint32_t)((f >> F_CASRAM) & 1u) << U301_O_N_CASRAM;
    o |= (uint32_t)((f >> F_BASIC) & 1u) << U301_O_N_BASIC;
    o |= (uint32_t)((f >> F_KERNAL) & 1u) << U301_O_N_KERNAL;
    o |= (uint32_t)((f >> F_CHARROM) & 1u) << U301_O_N_CHAROM;
    o |= (uint32_t)((f >> F_GRW) & 1u) << U301_O_GR_W;
    o |= (uint32_t)((f >> F_ROML) & 1u) << U301_O_N_ROML;
    o |= (uint32_t)((f >> F_ROMH) & 1u) << U301_O_N_ROMH;
    o |= (uint32_t)(u15a & 1u) << U301_O_N_VIC;
    o |= (uint32_t)((u15a >> 1) & 1u) << U301_O_N_SID;
    o |= (uint32_t)(u15b & 1u) << U301_O_N_CIA1;
    o |= (uint32_t)((u15b >> 1) & 1u) << U301_O_N_CIA2;
    o |= (uint32_t)((u15b >> 2) & 1u) << U301_O_N_IO1;
    o |= (uint32_t)((u15b >> 3) & 1u) << U301_O_N_IO2;
    o |= (uint32_t)(((u15a >> 2) & 1u) & aec) << U301_O_N_COLORAM;  // U27
    o |= (uint32_t)(aec ^ 1u) << U301_O_N_AEC;                       // U8 gate B
    o |= (uint32_t)(aec & n_dma) << U301_O_CAEC;                     // U27
    o |= (uint32_t)(ba & n_dma) << U301_O_RDY;                       // U27
    o |= (uint32_t)aec << U301_O_AEC_N_OE;                           // #135
    // n_buf_oe: 0, U305 on (#219)
    return o;
}
