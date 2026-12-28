// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The patterns of the heartbeat LEDs (#132), the same on the supervisor and
// on U1401, U1501 and U1601 (firmware/README.md, "Heartbeat LEDs"):
//
//   off          no firmware, held in reset, or hung with the LED off
//   about 1 Hz   running
//   about 5 Hz   running, but waiting
//   steady on    the fault handler (c64fault.h)
//
// Toggle the LED from the main loop, never from a timer interrupt, so that
// a hung main loop stops it. No hardware access here: the supervisor's host
// tests use this file too.

#ifndef C64HEARTBEAT_H
#define C64HEARTBEAT_H

#include <stdbool.h>
#include <stdint.h>

#define C64_HEARTBEAT_RUN_MS 500u   // on and off time while running
#define C64_HEARTBEAT_WAIT_MS 100u  // and while waiting

// How long the LED stays on, and off.
static inline uint32_t c64_heartbeat_half_ms(bool waiting) {
    return waiting ? C64_HEARTBEAT_WAIT_MS : C64_HEARTBEAT_RUN_MS;
}

// The level of the LED at `now_ms`.
static inline bool c64_heartbeat_level(uint32_t now_ms, bool waiting) {
    return (now_ms / c64_heartbeat_half_ms(waiting)) & 1u;
}

#endif
