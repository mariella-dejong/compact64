// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// What to do after a failed transfer on the supervisor's I2C link (#229):
// whether the bus has to be freed, and whether that is worth a log line.
// hw.cpp does it, for its own questions and for the launcher's transfers
// (launch_hw.cpp). Plain C, with host tests in tools/supervisor/test.

#ifndef SV_LINK_BUS_H
#define SV_LINK_BUS_H

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    uint32_t recoveries;
    uint8_t stuck;  // one bit for each address (its low 3 bits): freed, and no good answer since
} link_bus_t;

typedef enum { LINK_BUS_FINE, LINK_BUS_RECOVER, LINK_BUS_RECOVER_LOG } link_bus_action_t;

// The bus is stuck after a timeout, and also when SDA stays low although no
// transfer runs: the I2C block may report that as lost arbitration, not as a
// timeout. No answer to an address (nothing there) leaves both lines high.
// Only the first recovery in a row of an address is logged. Each address has
// its own row, so that a controller that hangs in every poll does not fill
// the log while another one answers in between.
static inline link_bus_action_t link_bus_failed(link_bus_t *b, uint8_t addr, bool timeout, bool sda) {
    if (!timeout && sda) {
        return LINK_BUS_FINE;
    }
    const uint8_t bit = (uint8_t)(1u << (addr & 7u));
    const bool first = !(b->stuck & bit);
    b->stuck |= bit;
    b->recoveries++;
    return first ? LINK_BUS_RECOVER_LOG : LINK_BUS_RECOVER;
}

// A good answer from an address.
static inline void link_bus_good(link_bus_t *b, uint8_t addr) {
    b->stuck &= (uint8_t)~(1u << (addr & 7u));
}

#endif
