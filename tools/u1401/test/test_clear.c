// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the supervisor's request to clear the RAM (firmware/u1401/
// clear.c, #88).

#include <c64link.h>
#include <stdio.h>

#include "clear.h"

static int failures, checks;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("FAIL %s:%d: ", __func__, __LINE__);   \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

static u1401_clear_t c;
static unsigned clears;
static int during = -1;  // a request that comes in while clear() runs

static void request(uint8_t seq) {
    const uint8_t w[LINK_CLEAR_LEN] = {LINK_CLEAR_REQUEST, seq, (uint8_t)(0u - LINK_CLEAR_REQUEST - seq)};
    CHECK(u1401_clear_write(&c, w, sizeof(w)) == 0, "a request is not taken");
}

static void do_clear(void) {
    clears++;
    CHECK(u1401_clear_read(&c, 0) == LINK_CLEAR_WORKING, "state %u while it clears", u1401_clear_read(&c, 0));
    if (during >= 0) {
        request((uint8_t)during);
        during = -1;
    }
}

static void expect(uint8_t state, uint8_t seq, unsigned n, const char *what) {
    const uint8_t s = u1401_clear_read(&c, 0), q = u1401_clear_read(&c, 1), k = u1401_clear_read(&c, 2);
    CHECK(s == state && q == seq && clears == n, "%s: state %u, number %u, %u clears", what, s, q, clears);
    CHECK((uint8_t)(s + q + k) == 0, "%s: the sum is not 0", what);
}

int main(void) {
    u1401_clear_poll(&c, do_clear);
    expect(LINK_CLEAR_IDLE, 0, 0, "after power-on");
    CHECK(u1401_clear_read(&c, LINK_CLEAR_LEN) == 0xFF, "past the end");

    // Every number works as the first one, and as the next one.
    for (unsigned seq = 0; seq < 256; seq++) {
        c = (u1401_clear_t){0};
        clears = 0;
        request((uint8_t)seq);
        expect(LINK_CLEAR_WORKING, (uint8_t)seq, 0, "requested");
        u1401_clear_poll(&c, do_clear);
        expect(LINK_CLEAR_DONE, (uint8_t)seq, 1, "done");
        u1401_clear_poll(&c, do_clear);
        request((uint8_t)seq);  // the same one again
        u1401_clear_poll(&c, do_clear);
        expect(LINK_CLEAR_DONE, (uint8_t)seq, 1, "once per request");
        request((uint8_t)(seq + 1));
        u1401_clear_poll(&c, do_clear);
        expect(LINK_CLEAR_DONE, (uint8_t)(seq + 1), 2, "the next one");
    }

    // A request during the clear is not lost, and not reported done early.
    c = (u1401_clear_t){0};
    clears = 0;
    request(1);
    during = 2;
    u1401_clear_poll(&c, do_clear);
    expect(LINK_CLEAR_WORKING, 2, 1, "a new request meanwhile");
    u1401_clear_poll(&c, do_clear);
    expect(LINK_CLEAR_DONE, 2, 2, "the new request");

    // Anything else is dropped.
    static const uint8_t bad[][4] = {
        {LINK_CLEAR_REQUEST, 3, (uint8_t)(1u - LINK_CLEAR_REQUEST - 3)},
        {LINK_CLEAR_REQUEST + 1, 3, (uint8_t)(0u - LINK_CLEAR_REQUEST - 4)},
        {LINK_CLEAR_REQUEST, 3, (uint8_t)(0u - LINK_CLEAR_REQUEST - 3), 0},
    };
    CHECK(u1401_clear_write(&c, bad[0], 3) == LINK_ERR_VALUE, "bad request 0: no error");
    CHECK(u1401_clear_write(&c, bad[1], 3) == LINK_ERR_VALUE, "bad request 1: no error");
    CHECK(u1401_clear_write(&c, bad[2], 4) == LINK_ERR_VALUE, "bad request 2: no error");
    CHECK(u1401_clear_write(&c, bad[2], 2) == LINK_ERR_VALUE, "bad request 3: no error");
    u1401_clear_poll(&c, do_clear);
    expect(LINK_CLEAR_DONE, 2, 2, "bad requests");

    printf("clear: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
