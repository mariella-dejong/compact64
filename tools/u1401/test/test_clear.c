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

static uint32_t now = 0xFFFFFF00u;  // wraps in the course of the test

static void poll(void) {
    u1401_clear_poll(&c, ++now, do_clear);
}

static void expect(uint8_t state, uint8_t seq, unsigned n, const char *what) {
    const uint8_t s = u1401_clear_read(&c, 0), q = u1401_clear_read(&c, 1), k = u1401_clear_read(&c, 2);
    CHECK(s == state && q == seq && clears == n, "%s: state %u, number %u, %u clears", what, s, q, clears);
    CHECK((uint8_t)(s + q + k) == 0, "%s: the sum is not 0", what);
}

int main(void) {
    poll();
    expect(LINK_CLEAR_IDLE, 0, 0, "after power-on");
    CHECK(u1401_clear_read(&c, LINK_CLEAR_LEN) == 0xFF, "past the end");

    // Every number works as the first one, and as the next one.
    for (unsigned seq = 0; seq < 256; seq++) {
        c = (u1401_clear_t){0};
        clears = 0;
        poll();
        request((uint8_t)seq);
        expect(LINK_CLEAR_WORKING, (uint8_t)seq, 0, "requested");
        poll();
        expect(LINK_CLEAR_DONE, (uint8_t)seq, 1, "done");
        poll();
        request((uint8_t)seq);  // the same one again
        poll();
        expect(LINK_CLEAR_DONE, (uint8_t)seq, 1, "once per request");
        request((uint8_t)(seq + 1));
        poll();
        expect(LINK_CLEAR_DONE, (uint8_t)(seq + 1), 2, "the next one");
    }

    // A request during the clear is not lost, and not reported done early.
    c = (u1401_clear_t){0};
    clears = 0;
    poll();
    request(1);
    during = 2;
    poll();
    expect(LINK_CLEAR_WORKING, 2, 1, "a new request meanwhile");
    poll();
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
    poll();
    expect(LINK_CLEAR_DONE, 2, 2, "bad requests");

    // A request that waited too long is dropped, not done late; the next one
    // is taken.
    uint8_t n = 2;
    unsigned done = clears;
    for (uint32_t gap = 1; gap < 2000; gap += gap < 40 ? 1 : 97) {
        const bool late = gap > LINK_CLEAR_MAX_AGE_MS;
        request(++n);
        now += gap - 1;
        poll();
        done += !late;
        expect(late ? LINK_CLEAR_EXPIRED : LINK_CLEAR_DONE, n, done, "a request that waited");
        poll();
        request(n);  // the same number again: still dropped
        poll();
        expect(late ? LINK_CLEAR_EXPIRED : LINK_CLEAR_DONE, n, done, "and later");
        request(++n);
        expect(LINK_CLEAR_WORKING, n, done, "the next one");
        poll();
        expect(LINK_CLEAR_DONE, n, ++done, "the next one");
    }
    // One from before the first call: nobody knows how old it is.
    c = (u1401_clear_t){0};
    clears = 0;
    now = 0;
    request(1);
    poll();
    expect(LINK_CLEAR_EXPIRED, 1, 0, "before the first call");
    // One that comes in while a late one is dropped, or while a clear runs
    // that takes long.
    request(2);
    during = 3;
    poll();
    now += LINK_CLEAR_MAX_AGE_MS + 1;
    poll();
    expect(LINK_CLEAR_EXPIRED, 3, 1, "a request during a long clear");

    printf("clear: %d checks, %d failures\n", checks, failures);
    return failures != 0;
}
