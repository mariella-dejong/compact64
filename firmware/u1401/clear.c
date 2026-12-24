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
    c->seq = data[1];
    c->asked = true;
    return 0;
}

uint8_t u1401_clear_read(const u1401_clear_t *c, uint32_t index) {
    const uint8_t seq = c->seq;
    const uint8_t state = !c->asked ? LINK_CLEAR_IDLE : seq == c->done ? LINK_CLEAR_DONE : LINK_CLEAR_WORKING;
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

void u1401_clear_poll(u1401_clear_t *c, void (*clear)(void)) {
    if (!c->asked || c->seq == c->done) {
        return;
    }
    const uint8_t seq = c->seq;
    clear();
    c->done = seq;
}
