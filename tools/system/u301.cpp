// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See u301.h.

#include "u301.h"

#include <stdlib.h>

#include "Vu301.h"
#include "verilated.h"

double sc_time_stamp() { return 0; }

// The logic has no state, so each of the 2^22 combinations of inputs has to
// go through the Verilog model only once; `seen` keeps what came out.
void u301_eval(U301Pins &p) {
    static Vu301 *const m = new Vu301;
    static uint32_t *const seen = (uint32_t *)calloc(1u << 22, sizeof(uint32_t));
    uint32_t in = 0, out;
#define INPUTS(X)                                                                                                    \
    X(n_cas) X(n_loram) X(n_hiram) X(n_charen) X(n_va14) X(a15) X(a14) X(a13) X(a12) X(ba) X(aec) X(r_w) X(n_exrom)  \
        X(n_game) X(va5) X(va4) X(a8) X(a9) X(a10) X(a11) X(n_dma) X(pla_enable)
#define OUTPUTS(X)                                                                                                   \
    X(n_casram) X(n_basic) X(n_kernal) X(n_charom) X(gr_w) X(n_roml) X(n_romh) X(n_vic) X(n_sid) X(n_cia1) X(n_cia2) \
        X(n_io1) X(n_io2) X(n_coloram) X(n_aec) X(caec) X(rdy) X(aec_n_oe) X(n_buf_oe) X(heartbeat)
#define PACK_IN(x) in = in << 1 | p.x;
    INPUTS(PACK_IN)
    out = seen[in];
    if (!out) {
#define SET_IN(x) m->x = p.x;
        INPUTS(SET_IN)
        m->eval();
        out = 1;  // the bit that says that it is known
#define PACK_OUT(x) out = out << 1 | m->x;
        OUTPUTS(PACK_OUT)
        seen[in] = out;
    }
    int bit = 20;
#define UNPACK(x) p.x = (out >> --bit) & 1u;
    OUTPUTS(UNPACK)
}
