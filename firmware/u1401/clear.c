// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See clear.h.

#include "clear.h"

#include <c64link.h>

uint8_t u1401_clear_write(u1401_clear_t *c, const uint8_t *data, size_t len) {
    if (len != LINK_CLEAR_LEN || data[0] != LINK_CLEAR_REQUEST || (uint8_t)(data[0] + data[1] + data[2]) != 0) {
        return LINK_ERR_VALUE;
    }
    if (!c->asked) {
        c->done = (uint8_t)~data[1];
    }
    if (data[1] != c->seq) {
        c->expired = false;
    }
    c->seq = data[1];
    c->asked = true;
    return 0;
}

uint8_t u1401_clear_read(const u1401_clear_t *c, uint32_t index) {
    const uint8_t seq = c->seq;
    const uint8_t state = !c->asked ? LINK_CLEAR_IDLE : seq != c->done ? LINK_CLEAR_WORKING
                          : c->expired                                ? LINK_CLEAR_EXPIRED
                                                                      : LINK_CLEAR_DONE;
    switch (index) {
    case 0:
        return state;
    case 1:
        return seq;
    case 2:
        return (uint8_t)(0u - state - seq);
    default:
        return 0xFF;
    }
}

void u1401_clear_poll(u1401_clear_t *c, uint32_t now_ms, void (*clear)(void)) {
    const bool late = !c->polled || now_ms - c->t_poll > LINK_CLEAR_MAX_AGE_MS;
    c->polled = true;
    c->t_poll = now_ms;
    if (!c->asked || c->seq == c->done) {
        return;
    }
    const uint8_t seq = c->seq;
    if (!late) {
        clear();
    }
    // In this order: a new request may come in between, and must stay one.
    c->expired = late;
    c->done = seq;
}
