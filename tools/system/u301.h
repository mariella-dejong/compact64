// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U301 as Verilator compiles it from hardware/main-board/cpld/u301.v (#306).

#ifndef SYSTEM_U301_H
#define SYSTEM_U301_H

#include <stdint.h>

struct U301Pins {
    // In
    bool n_cas, n_loram, n_hiram, n_charen, n_va14, a15, a14, a13, a12, ba, aec, r_w, n_exrom, n_game, va5, va4, a8, a9,
        a10, a11, n_dma, pla_enable;
    // Out
    bool n_casram, n_basic, n_kernal, n_charom, gr_w, n_roml, n_romh, n_vic, n_sid, n_cia1, n_cia2, n_io1, n_io2,
        n_coloram, n_aec, caec, rdy, aec_n_oe, n_buf_oe, heartbeat;
};

void u301_eval(U301Pins &p);

#endif
