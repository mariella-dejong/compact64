// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's request to clear RAM and colour RAM for a cold reset
// (#88, LINK_REG_CLEAR in c64link.h). The request comes in from the link's
// interrupt; the main loop on core 0 does the work, so that the link and
// core 1's bus loop go on meanwhile. Plain C, with host tests in
// tools/u1401/test.

#ifndef U1401_CLEAR_H
#define U1401_CLEAR_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// `seq` and `asked` are written by the interrupt; `done` by the main loop,
// and by the interrupt once, before the first request; `expired` by both.
typedef struct {
    volatile bool asked;     // there has been a request
    volatile uint8_t seq;    // the number of the last request
    volatile uint8_t done;   // the number of the last one that was done or dropped
    volatile bool expired;   // ... and it was dropped
    bool polled;             // u1401_clear_poll() has run
    uint32_t t_poll;         // and when it did last
} u1401_clear_t;

// A write to LINK_REG_CLEAR; returns 0 or the error for ERROR (LINK_ERR_*).
// Anything but a proper request is an error and dropped. A repeat of the
// last one is dropped too.
uint8_t u1401_clear_write(u1401_clear_t *c, const uint8_t *data, size_t len);

// Byte `index` of the answer to a read of LINK_REG_CLEAR.
uint8_t u1401_clear_read(const u1401_clear_t *c, uint32_t index);

// Main loop, in every pass: calls clear() if there is a request. A new one
// that comes in meanwhile is done in the next call.
//
// Never late: once the supervisor gives up, it releases ~RESET, and a clear
// after that would wipe the RAM of a running program. A request is no older
// than the last call, wherever it waited (in the I2C block's FIFO, or for the
// main loop). So if that is more than LINK_CLEAR_MAX_AGE_MS ago, the request
// is dropped, and the supervisor may ask again.
void u1401_clear_poll(u1401_clear_t *c, uint32_t now_ms, void (*clear)(void));

#ifdef __cplusplus
}
#endif

#endif
