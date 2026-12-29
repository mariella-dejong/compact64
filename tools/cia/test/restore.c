// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of RESTORE's pulse on ~NMI (firmware/cia/restore.h, #92): its
// length, with turns on time and late, repeated presses, a ~NMI that
// something else holds low, and the wrap of the clock. usbhost.cpp tests it
// from the keyboard's reports on.

#include <stdio.h>

#include "restore.h"

static int checks, failures;

static void check(bool ok, const char *what, uint32_t arg) {
    checks++;
    if (!ok && ++failures <= 10) {
        printf("  FAIL %s (%lu)\n", what, (unsigned long)arg);
    }
}

static uint32_t rnd(void) {
    static uint32_t x = 0x2545F491u;
    x ^= x << 13;
    x ^= x >> 17;
    x ^= x << 5;
    return x;
}

// One press, turns exactly when asked for, from each clock value.
static void on_time(void) {
    static const uint32_t starts[] = {0, 1, 1000, 0x7FFFFFF5u, 0xFFFFFFECu, 0xFFFFFFF0u, 0xFFFFFFFFu};
    for (unsigned i = 0; i < sizeof(starts) / sizeof(starts[0]); i++) {
        restore_t r = {0};
        const uint32_t t = starts[i];
        check(restore_turn(&r, t, true) == 0 && !r.low, "nothing without a press", t);
        restore_press(&r);
        check(!r.low, "a press alone leaves ~NMI", t);
        check(restore_turn(&r, t, true) == RESTORE_US && r.low, "the first turn pulls ~NMI low", t);
        // ~NMI reads low now: our own low must not matter.
        for (uint32_t us = 1; us < RESTORE_US; us++) {
            check(!restore_over(&r, t + us), "not over before 20 us", us);
            check(restore_turn(&r, t + us, false) == RESTORE_US - us && r.low, "low until 20 us are over", us);
        }
        check(restore_turn(&r, t + RESTORE_US, false) == 0 && !r.low, "released after 20 us", t);
        check(r.pulses == 1 && r.blocked == 0 && r.longest == RESTORE_US, "one pulse of 20 us", t);
        for (uint32_t us = 21; us < 3000; us++) {
            check(restore_turn(&r, t + us, true) == 0 && !r.low, "no second pulse", us);
        }
    }
}

// A late turn ends the pulse, however late it is.
static void late(void) {
    for (uint32_t us = RESTORE_US; us < 200000; us += 7) {
        restore_t r = {0};
        restore_press(&r);
        restore_turn(&r, 0xFFFFFF00u, true);
        check(restore_turn(&r, 0xFFFFFF00u + us, false) == 0 && !r.low && r.longest == us, "a late turn releases", us);
    }
}

static void presses(void) {
    restore_t r = {0};
    // Two before the turn, three during the pulse: one pulse.
    restore_press(&r);
    restore_press(&r);
    restore_turn(&r, 100, true);
    for (uint32_t t = 105; t < 120; t += 5) {
        restore_press(&r);
        restore_turn(&r, t, false);
    }
    restore_turn(&r, 120, false);
    check(!r.low && !r.wanted, "a press during the pulse is not kept", 0);
    check(restore_turn(&r, 121, true) == 0 && r.pulses == 1, "nor makes a second pulse", r.pulses);
    // One right after the pulse: a pulse of its own.
    restore_press(&r);
    restore_turn(&r, 122, true);
    check(r.low && r.pulses == 2, "a press after the pulse", r.pulses);
    restore_turn(&r, 142, false);
    // ~NMI held low by CIA 2 or a cartridge: no pulse, then or later.
    restore_press(&r);
    check(restore_turn(&r, 200, false) == 0 && !r.low, "no pulse while ~NMI is low", 0);
    check(restore_turn(&r, 201, true) == 0 && !r.low, "nor once it is released", 0);
    check(r.pulses == 2 && r.blocked == 1, "counted as blocked", r.blocked);
    restore_press(&r);
    restore_turn(&r, 300, true);
    check(r.low && r.pulses == 3, "the next press works again", r.pulses);
}

// Random presses, turns and lows from elsewhere, against a simple account of
// what must happen.
static void random_runs(void) {
    for (unsigned run = 0; run < 200; run++) {
        restore_t r = {0};
        uint32_t t = rnd(), low_since = 0, pulses = 0, blocked = 0;
        bool wanted = false;
        for (unsigned i = 0; i < 2000; i++) {
            t += rnd() % 4 ? rnd() % 8 : rnd() % 300;
            if (rnd() % 5 == 0) {
                wanted |= !r.low;
                restore_press(&r);
            }
            const bool was_low = r.low, other_low = rnd() % 6 == 0;
            const bool over = restore_over(&r, t);  // when the pin is released
            const uint32_t wait = restore_turn(&r, t, !was_low && !other_low);
            check(over == (was_low && !r.low), "over in the turn that ends the pulse, and only then", i);
            if (was_low) {
                check(r.low == (t - low_since < RESTORE_US), "released at the first turn from 20 us on", t - low_since);
            } else {
                check(r.low == (wanted && !other_low), "a pulse for a press only", i);
                pulses += r.low;
                blocked += wanted && other_low;
                wanted = false;
                low_since = t;
            }
            check((wait != 0) == r.low && wait <= RESTORE_US, "asks for a turn while low", wait);
        }
        check(r.pulses == pulses && r.blocked == blocked, "counters", run);
    }
}

int main(void) {
    on_time();
    late();
    presses();
    random_runs();
    printf("restore: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
