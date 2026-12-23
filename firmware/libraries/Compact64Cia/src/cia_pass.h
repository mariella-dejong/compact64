// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The start of a pass of the bus loop (cia_bus_run()), on the rise word as
// the rise sampler pushes it: the edges since the last pass, and whether the
// model's clock may go before the access (the tail, #247). Here so that the
// host test (tools/cia/test/core.c) runs the same code on the same words.

#ifndef CIA_PASS_H
#define CIA_PASS_H

#include <stdbool.h>
#include <stdint.h>

#include "cia_bus.h"
#include "cia_core.h"

// Bits of the bus sample whose edges a pass looks at. One that the samples
// never set stands for an edge that core 0 counted, or the end of a reset;
// another, in prev only, for a change of CNT by the CIA itself in the last
// cycle.
#define EDGES (CIA_S_RESET | CIA_S_CNT | CIA_S_FLAG)
#define EDGE_OTHER 0x80000000u
#define EDGE_OWN_CNT 0x40000000u

// The edges in *s, the rise word, since *prev, the last one, among watch.
// cnt_sp: CNT and SP as the CIA last set them (CIA_CORE_CNT is CIA_S_CNT).
// *s and *prev become the word the pass goes on with.
CIA_INLINE uint32_t cia_pass_edges(uint32_t *s, uint32_t *prev, uint32_t watch, uint32_t cnt_sp) {
    if (*prev & EDGE_OWN_CNT) {
        // The CIA's own CNT, which it may also count: as it was set in
        // the last cycle, even if that was too late for this sample, or
        // if the line rises slowly.
        *s = (*s & ~(uint32_t)CIA_S_CNT) | (cnt_sp & CIA_S_CNT);
    }
    const uint32_t edges = (*s ^ *prev) & watch;
    *prev = *s;
    return edges;
}

// What prev gets after the CIA set CNT and SP (cia_core_t.sr_out): the
// next pass takes CNT as set, but only while the CIA drives it. Released (in
// input mode, also just after a switch to it) the line is what others make
// it: someone may hold it low.
CIA_INLINE uint32_t cia_pass_own_cnt(const cia_core_t *k) {
    return cia_core_serial_drives(k) ? EDGE_OWN_CNT : 0;
}

// Whether the clock goes first: in time (the access word not in yet), no
// CNT or ~FLAG edge, no timer reload in this cycle.
CIA_INLINE bool cia_pass_tail(bool have_a, uint32_t edges, const cia_core_t *k) {
    return !have_a && !(edges & (CIA_S_CNT | CIA_S_FLAG)) && cia_core_no_reload(k);
}

#endif
