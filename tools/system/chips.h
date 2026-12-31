// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The flash of U1401, U1501 and U1601 and their SWD ports, for `firmware
// write` (#343) in the system simulation (#306): the target model of
// tools/swd/test, with the program of firmware/swd-flash on its core 0.
//
// The controllers' firmware is compiled for the host here, so the flash holds
// a stand-in: an image with the right header and tag, and random bytes. The
// controller starts its (host) firmware only if every byte of it is there.

#ifndef SYSTEM_CHIPS_H
#define SYSTEM_CHIPS_H

#include <c64swd.h>
#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define CHIPS 3u  // in the order of fw_unit_t
#define CHIPS_IMAGE_SIZE 85004u

// What chips.c needs from the board.
void chips_hw_wait_ns(uint64_t ns);
uint32_t chips_hw_ms(void);
void chips_hw_stopped(unsigned unit);  // by a rescue reset: its old firmware no longer runs
const char *chips_hw_unsafe(void);     // why nobody may use SWD now, or NULL

// All three with a working image.
void chips_init(void);
const uint8_t *chips_image(unsigned unit);
void chips_erase(unsigned unit);
bool chips_good(unsigned unit);
bool chips_blank(unsigned unit);  // its first sector: the boot ROM finds nothing to start
// RUN changes. True: high, and there is a firmware that starts.
bool chips_run(unsigned unit, bool level);
// The supervisor's pins that are wired to `unit`.
void chips_pins(unsigned unit, c64swd_pins_t *pins);

typedef struct {
    unsigned rescues, sectors, violations;
    bool driven;  // SWDIO is still an output of the supervisor
    const char *first_violation;
} chips_stats_t;
chips_stats_t chips_stats(void);

#ifdef __cplusplus
}
#endif

#endif
