// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of when core 0 leaves the port pins (#385): cia_bus_watch_ports()
// of cia_bus.c itself, with a clock that goes on each time it is read, and
// PHI2 and core 1's passes that follow it. Nothing here measures the time
// that the real one takes.

#include <setjmp.h>
#include <stdio.h>
#include <stdlib.h>

#include "cia_bus.c"
#undef cia
#undef k

sio_hw_t sim_sio;
pio_hw_t sim_pio0;
nvic_hw_t sim_nvic;
syscfg_hw_t sim_syscfg;
busctrl_hw_t sim_busctrl;
void panic(const char *text) {
    printf("panic: %s\n", text);
    exit(1);
}

static unsigned checks, failures;
static void check_at(bool ok, const char *what, uint32_t value, int line) {
    checks++;
    if (!ok && failures++ < 10) {
        printf("line %d: %s (%lu)\n", line, what, (unsigned long)value);
    }
}
#define CHECK(ok, value) check_at(ok, #ok, value, __LINE__)

// The watcher reads the clock once in sixteen looks; here that is 5 us later.
#define STEP_US 5u
static uint32_t now_us;
// Since the call; when the test ends it; when PHI2 stops.
static uint64_t run_time, end_time = ~0ull, stop_at;
static jmp_buf ended;
static uint32_t rng = 1;
uint32_t time_us_32(void) {
    now_us += STEP_US;
    run_time += STEP_US;
    if (run_time >= end_time) {
        longjmp(ended, 1);
    }
    if (run_time < stop_at) {
        L.passes += STEP_US;
        rng = rng * 1664525u + 1013904223u;
        sim_sio.gpio_in = (rng >> 16) & 1u ? 1u << CIA_GPIO_PHI2 : 0;  // in either half
    } else {
        sim_sio.gpio_in = 0;
    }
    return now_us;
}

static unsigned stays, stays_low, leave_at;
static uint64_t last_stay, least, most;
static bool stay(void) {
    stays++;
    stays_low += !(sim_sio.gpio_in & (1u << CIA_GPIO_PHI2));
    const uint64_t gap = run_time - last_stay;
    least = gap < least ? gap : least;
    most = gap > most ? gap : most;
    last_stay = run_time;
    return stays != leave_at;
}

// The time until the watcher returns, or 0 if it was still there after `end`.
static const cia_board_t no_pins = {.heartbeat_hi = 1};
static uint64_t watch(uint32_t us, uint32_t run_us, uint64_t stop, uint64_t end) {
    run_time = last_stay = most = 0;
    least = ~0ull;
    stays = stays_low = 0;
    stop_at = stop;
    end_time = end;
    if (setjmp(ended)) {
        return 0;
    }
    cia_bus_watch_ports(&no_pins, us, run_us);
    return run_time;
}

#define SECOND 1000000ull
int main(void) {
    now_us = 0u - 3000000u;  // wraps after 3 s
    sim_sio.fifo_st = SIO_FIFO_ST_RDY_BITS;
    cia_bus_tod_rate(50);

    // Without the check, as the bench: back after run_us, or never.
    uint64_t t = watch(1000, 1000000, ~0ull, 20 * SECOND);
    CHECK(t >= SECOND && t < SECOND + 100, (uint32_t)t);
    t = watch(1000, 0, ~0ull, 20 * SECOND);
    CHECK(t == 0, (uint32_t)t);

    // With it: still there after 20 s, with a check every second, always in
    // the high half of PHI2. TOD goes on.
    cia_bus_watch_stay = stay;
    const uint32_t edges = cia_bus_tod_given();
    t = watch(1000, 1000000, ~0ull, 20 * SECOND + 1000);
    CHECK(t == 0, (uint32_t)t);
    CHECK(stays == 20, stays);
    CHECK(stays_low == 0, stays_low);
    CHECK(least >= SECOND - 200 && most < SECOND + 200, (uint32_t)most);
    const uint32_t given = cia_bus_tod_given() - edges;
    CHECK(given >= 1000 && given <= 1002, given);

    // The check fails: back at once.
    leave_at = 3;
    t = watch(1000, 1000000, ~0ull, 20 * SECOND);
    CHECK(stays == 3 && t >= 3 * SECOND && t < 3 * SECOND + 500, (uint32_t)t);
    leave_at = 0;

    // PHI2 stops: back without a check, in time for the gate's 2 ms.
    t = watch(1000, 1000000, 5 * SECOND + SECOND / 2, 20 * SECOND);
    CHECK(stays == 5 && t - (5 * SECOND + SECOND / 2) < 100, (uint32_t)t);
    // Right after a check: 1 ms at most.
    for (uint64_t at = 5 * SECOND; at < 5 * SECOND + 200; at += 20) {
        t = watch(1000, 1000000, at, 20 * SECOND);
        CHECK(t && t - at < 1100, (uint32_t)(t - at));
    }

    printf("watch: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
