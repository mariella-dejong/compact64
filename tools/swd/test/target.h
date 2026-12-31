// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A model of an RP2350 as an SWD target, clock by clock, written from the
// datasheet (section 3.5) and ADIv6, not from the host's code: the dormant
// state, the line protocol, the debug port, the AHB access ports of both
// cores with RAM and the debug registers, and the RP-AP's rescue reset.

#ifndef TARGET_H
#define TARGET_H

#include <stdbool.h>
#include <stdint.h>

#include "c64swd.h"

#define RAM_BASE 0x20000000u
#define RAM_WORDS 4096u

typedef struct {
    bool present;       // RUN is high
    uint32_t ram[RAM_WORDS];
    struct {
        bool debug, halted, maskints, lockup;
        bool mpu;  // on after a reset, as the boot ROM leaves it
        uint32_t reg[32], dcrdr;
        uint32_t csw, tar;
        unsigned regrdy_in;  // reads of DHCSR until S_REGRDY
    } core[2];
    // Faults to play
    unsigned busy;           // each memory access answers WAIT so often
    bool stuck;              // for ever, until DAPABORT
    unsigned flip_parity;    // so many of the next reads arrive with wrong parity
    bool no_power;           // never powers up
    unsigned restart_ms;     // time of a rescue reset
    // The program on core 0, called now and then while that core runs
    void (*program)(void);
    // Seen
    unsigned rescues, accesses, violations, wrap_errors;
    char first_violation[100];
    // The port
    bool dormant, locked, in_reset;
    uint32_t history[4];
    unsigned alert;          // clocks since the selection alert, 0: not seen
    uint32_t activation;
    unsigned ones;
    int phase;
    unsigned count;
    uint32_t shift;
    bool ap, rd;
    uint32_t addr, ack, data;
    uint32_t select, ctrl, rdbuff;
    bool sticky;
    unsigned waits_left;
    bool host_drives;
    uint64_t clocks;
    uint32_t restart_at;
    bool restarting;
} target_t;

void target_reset(target_t *t);  // RUN low and high
void target_pins(target_t *t, c64swd_pins_t *pins);

#endif
