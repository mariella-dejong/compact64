// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The driver gate of the CIA controllers' board builds (cia_gate.h).

#include "cia_gate.h"

#include <string.h>

cia_gate_config_t cia_gate_default_config(void) {
    const cia_gate_config_t c = {CIA_GATE_MIN_RATE, CIA_GATE_MAX_RATE, CIA_GATE_MAX_JUMP, CIA_GATE_ON_MS,
                                 CIA_GATE_OFF_MS};
    return c;
}

void cia_gate_init(cia_gate_t *g) {
    memset(g, 0, sizeof(*g));
}

bool cia_gate_step(cia_gate_t *g, const cia_gate_config_t *c, uint32_t cycles, uint32_t elapsed_us) {
    if (elapsed_us == 0) {
        g->skipped++;
        return false;
    }
    const uint32_t rate = (uint32_t)(((uint64_t)cycles * 1000u + elapsed_us / 2u) / elapsed_us);
    const bool plausible = rate >= c->min_rate && rate <= c->max_rate;
    if (elapsed_us > CIA_GATE_WINDOW_MAX_US && (plausible || !g->open)) {
        g->skipped++;
        g->rate = rate;
        return false;
    }
    // Steady against the window before, if that one was plausible too.
    const uint32_t jump = rate > g->rate ? rate - g->rate : g->rate - rate;
    const bool good = plausible && (g->good_us == 0 || jump <= c->max_jump);
    g->rate = rate;
    if (good) {
        g->bad_us = 0;
        if (g->good_us < c->on_ms * 1000u) {
            g->good_us += elapsed_us;
        }
    } else {
        // A plausible window after a jump starts a new run of good ones.
        g->good_us = plausible ? elapsed_us : 0;
        if (g->bad_us < c->off_ms * 1000u) {
            g->bad_us += elapsed_us;
        }
    }
    if (!g->open && g->good_us >= c->on_ms * 1000u) {
        g->open = true;
        g->opens++;
        return true;
    }
    if (g->open && g->bad_us >= c->off_ms * 1000u) {
        g->open = false;
        g->closes++;
        return true;
    }
    return false;
}
