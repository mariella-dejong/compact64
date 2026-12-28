// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Times a real commit at READY on the bench, without a supervisor or a C64
// (#268): the file from $0801 to $FFFF, the longest that BASIC mode takes,
// goes through c64load_block() as the link would give it, and the READY
// screen is written into RAM once the commit waits. c64load_poll() then
// does all it does on the board; its stats have commit_us and copy_us.
//
// It changes RAM (line links, pointers, the screen): fill both sides again
// afterwards, and keep the bus idle while it runs.

#ifndef C64LOAD_BENCH_H
#define C64LOAD_BENCH_H

#include "c64load.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    bool running;    // a commit is on its way
    bool ready;      // the READY screen is written
    uint32_t done, failed;
} c64load_bench_t;

// From the main loop, after c64load_poll(): one step. A load takes about
// 0.35 s, most of it the READY detector's 200 ms and the 100 ms without a
// KERNAL interrupt. True when one has ended.
bool c64load_bench_step(c64load_bench_t *b, c64load_t *t, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
