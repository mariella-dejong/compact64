// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors

#include "gate.h"

u1401_gate_config_t u1401_gate_default_config(void) {
    const u1401_gate_config_t c = {U1401_GATE_MIN_EDGES, U1401_GATE_MAX_EDGES, U1401_GATE_ON_MS,
                                   U1401_GATE_OFF_MS};
    return c;
}

void u1401_gate_init(u1401_gate_t *g) {
    const u1401_gate_t z = {false, 0, 0, 0, 0, 0};
    *g = z;
}

bool u1401_gate_window(uint32_t edges, uint32_t elapsed_us, uint32_t *per_ms) {
    if (elapsed_us > U1401_GATE_MAX_WINDOW_US) {
        return false;
    }
    *per_ms = elapsed_us > 1000u ? (uint32_t)((uint64_t)edges * 1000u / elapsed_us) : edges;
    return true;
}

bool u1401_gate_step(u1401_gate_t *g, const u1401_gate_config_t *c, uint32_t edges) {
    g->last_edges = edges;
    if (edges >= c->min_edges && edges <= c->max_edges) {
        if (g->good < UINT32_MAX) {
            g->good++;
        }
        g->bad = 0;
    } else {
        if (g->bad < UINT32_MAX) {
            g->bad++;
        }
        g->good = 0;
    }
    if (!g->open && g->good >= c->on_ms && g->good > 0) {
        g->open = true;
        g->opens++;
        return true;
    }
    if (g->open && g->bad >= c->off_ms && g->bad > 0) {
        g->open = false;
        g->closes++;
        return true;
    }
    return false;
}
