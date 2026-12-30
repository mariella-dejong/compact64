// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See store.h.

#include "store.h"

#include <c64link.h>

uint8_t u1401_store_write(u1401_store_t *s, const uint8_t *data, size_t len) {
    uint8_t sum = 0;
    for (size_t i = 0; i < len; i++) {
        sum = (uint8_t)(sum + data[i]);
    }
    if (len != LINK_STORE_WRITE_LEN || data[0] != LINK_STORE_REQUEST || sum != 0 || data[2] == 0 ||
        (data[2] & ~LINK_ROMS_ALL)) {
        return LINK_ERR_VALUE;
    }
    if (s->asked && data[1] == s->seq) {
        return 0;  // a repeat
    }
    if (s->asked && s->seq != s->done) {
        return LINK_ERR_VALUE;  // busy with another one
    }
    if (!s->asked) {
        s->done = (uint8_t)~data[1];
    }
    s->present = data[2];
    s->crc32 = (uint32_t)data[3] | (uint32_t)data[4] << 8 | (uint32_t)data[5] << 16 | (uint32_t)data[6] << 24;
    s->seq = data[1];
    s->asked = true;
    return 0;
}

uint8_t u1401_store_read(const u1401_store_t *s, uint32_t index) {
    const uint8_t seq = s->seq;
    const bool working = s->asked && seq != s->done;
    const uint8_t error = working || !s->asked ? 0 : s->error;
    const uint8_t state = !s->asked ? LINK_STORE_IDLE
                          : working ? LINK_STORE_WORKING
                          : error   ? LINK_STORE_FAILED
                                    : LINK_STORE_DONE;
    const uint8_t unchanged = state == LINK_STORE_DONE && s->unchanged;
    switch (index) {
    case 0:
        return state;
    case 1:
        return seq;
    case 2:
        return error;
    case 3:
        return unchanged;
    case 4:
        return (uint8_t)(0u - state - seq - error - unchanged);
    default:
        return 0xFF;
    }
}

void u1401_store_poll(u1401_store_t *s, uint8_t (*store)(uint8_t present, uint32_t crc32, bool *unchanged)) {
    if (!s->asked || s->seq == s->done) {
        return;
    }
    bool unchanged = false;
    s->error = store(s->present, s->crc32, &unchanged);
    s->unchanged = unchanged;
    s->done = s->seq;  // last: the answer is complete; no new request came in between
}
