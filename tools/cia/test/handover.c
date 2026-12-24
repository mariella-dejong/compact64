// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of how CIA 1's keys go from core 0 to core 1 (#290): core 0 works
// out the matrix and the lines to pull low (board_cia1.c), core 1 takes both
// up between two passes (take_board() in cia_bus.c). After every step the
// lines must be those of the keys that core 1 has and of the ports as they
// are, against the exerciser's own model of the matrix. The bus loop itself
// does not run here, and nothing is timed.

#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>

#include "cia_bus.c"
#undef cia
#undef k

#include "board.h"
#include "cia_matrix.h"
#include "matrix_ref.h"

sio_hw_t sim_sio;
pio_hw_t sim_pio0;
nvic_hw_t sim_nvic;
syscfg_hw_t sim_syscfg;
busctrl_hw_t sim_busctrl;
uint32_t time_us_32(void) { return 0; }
void panic(const char *text) {
    printf("panic: %s\n", text);
    exit(1);
}

static unsigned checks, failures;
static void check_at(bool ok, const char *what, int line) {
    checks++;
    if (!ok && failures++ < 10) {
        printf("line %d: %s\n", line, what);
    }
}
#define CHECK(ok) check_at(ok, #ok, __LINE__)

static uint64_t next_random(uint64_t *x) {
    *x ^= *x << 13;
    *x ^= *x >> 7;
    *x ^= *x << 17;
    return *x;
}
static uint64_t seed = 0x290;
static uint64_t rnd(void) { return next_random(&seed); }

// Up to seven keys; rows 6 and 7 often, whose lines the timers drive.
static uint64_t random_keys(uint64_t *x) {
    uint64_t pressed = 0;
    for (unsigned n = (unsigned)(next_random(x) % 8); n; n--) {
        const uint64_t r = next_random(x);
        pressed |= cia_matrix_key((r >> 8) & 7u, r & 1u ? 6u + ((r >> 16) & 1u) : (r >> 16) & 7u);
    }
    return pressed;
}

// ---- Core 1 -------------------------------------------------------------------

static uint64_t core1_keys;

static bool lines_are(uint64_t pressed) {
    const uint16_t want = ex_matrix_lines(pressed, (uint16_t)L.levels);
    const uint64_t set = sim_sio.gpio_oe_set | (uint64_t)sim_sio.gpio_hi_oe_set << 32;
    const uint64_t clr = sim_sio.gpio_oe_clr | (uint64_t)sim_sio.gpio_hi_oe_clr << 32;
    for (unsigned bit = 0; bit < 13; bit++) {
        if (bit != 5) {
            const unsigned gpio = bit < 5    ? cia1_pa_gpio[bit]
                                  : bit == 6 ? CIA1_GPIO_PA6
                                  : bit == 7 ? CIA1_GPIO_PA7
                                             : cia1_pb_gpio[bit - 8];
            const bool low = !((want >> bit) & 1u);
            if (((set >> gpio) & 1u) != low || ((clr >> gpio) & 1u) == low) {
                return false;
            }
        }
    }
    return true;
}

// The port output levels change, as in a pass (set_outputs()).
static void port_write(uint32_t levels) {
    const uint32_t changed = levels ^ L.levels;
    L.levels = levels;
    if (changed & ~L.timer_quick) {
        L.outputs(levels, changed);
    }
}

// The end of a pass.
static bool take(void) {
    if (!L.any || !L.board_changed) {
        return false;
    }
    const uint64_t pressed = board_keys();
    take_board(&board);
    core1_keys = pressed;
    return true;
}

// ---- Core 0 reads the levels ----------------------------------------------------

// board_cia1.c calls this for cia_bus_levels(): core 1 may write to a port
// right after any of the reads.
static unsigned reads, write_after;  // write_after: bit n, after read n
uint32_t test_levels(void);
uint32_t test_levels(void) {
    const uint32_t levels = cia_bus_levels();
    if (write_after & (1u << (reads++ & 31u))) {
        port_write((uint32_t)rnd() & 0xFFFFu);
    }
    return levels;
}

// ---- Tests ----------------------------------------------------------------------

static void test_steps(void) {
    for (unsigned n = 0; n < 20000; n++) {
        const uint64_t before = core1_keys, pressed = random_keys(&seed);
        reads = 0;
        // No write; after the first read, the second, both, or every one, so
        // that core 0 gives up with old levels.
        static const unsigned after[] = {0, 1, 2, 3, ~0u};
        write_after = after[n % 5];
        CHECK(board_keys_begin(pressed));
        unsigned steps = 0;
        while (!board_keys_step()) {
            steps++;
            CHECK(!L.any && !take());  // nothing for core 1 yet
            if (steps % 8 == 0) {
                port_write((uint32_t)rnd() & 0xFFFFu);
                CHECK(lines_are(before));
            }
        }
        CHECK(steps == CIA_MATRIX_STEPS);
        CHECK(reads <= 5);
        CHECK(L.board_changed && !L.request && cia_bus_board_pending());
        // Core 1 still has the old keys, in a pass that writes to a port, or
        // whose timer changes PB6 or PB7.
        const unsigned late = (unsigned)(rnd() % 4);
        if (late == 1) {
            port_write((uint32_t)rnd() & 0xFFFFu);
        } else if (late == 2) {
            port_write(L.levels ^ 0x4000u);
        } else if (late == 3) {
            port_write(L.levels ^ 0xC000u);
        }
        // A second change does not get in before the first is taken up.
        CHECK(!board_keys_begin(random_keys(&seed)) && !board_set_keys(1));
        CHECK(board_keys() == pressed);
        CHECK(board_keys_step());  // a step does nothing
        port_write(L.levels ^ 0x4000u);
        port_write(L.levels ^ 0x4000u);
        const uint32_t keyed_before = L.levels_in_pins;
        if (keyed_before) {
            port_write(L.levels ^ 0x0001u);
            CHECK(lines_are(before));
        }

        sim_sio.fifo_wr = 1;
        CHECK(take());
        CHECK(sim_sio.fifo_wr == 0);  // core 0 looks at the pins again
        CHECK(!L.any && board_keys_ready() && !take());
        CHECK(core1_keys == pressed && lines_are(pressed));
        CHECK(L.timer_quick == (0xC000u & ~L.levels_in_pins));
        CHECK(L.pins_fn == (pressed ? board.pins_levels : board.pins));

        // The lines that core 0 worked out, for PB6 and PB7 too, and others
        // after them.
        for (unsigned i = 0; i < 6; i++) {
            port_write(L.levels ^ (i == 3 ? 0x0110u : (rnd() & 1u) ? 0x4000u : 0x8000u));
            CHECK(lines_are(pressed));
        }
    }
    write_after = 0;
}

// Another begin before the last step starts over: core 1 never sees the first.
static void test_start_over(void) {
    for (unsigned n = 0; n < 200; n++) {
        const uint64_t first = random_keys(&seed), second = random_keys(&seed);
        CHECK(board_keys_begin(first));
        for (unsigned i = 0; i < n % (CIA_MATRIX_STEPS + 1u); i++) {
            CHECK(!board_keys_step());
        }
        CHECK(board_set_keys(second));
        CHECK(take() && core1_keys == second && lines_are(second));
    }
}

// A request of the other kind at the same time: each gets its own pass.
static void test_other_request(void) {
    CHECK(board_set_keys(cia_matrix_key(1, 2)));
    cia_bus_tod_edge();
    CHECK(L.request && L.board_changed);
    CHECK(take());
    CHECK(L.request && !L.board_changed && L.any);
    (void)take_request(&L.cia_m, &board, 0, 0);
    CHECK(!L.any);
}

// Both cores at once, as far as two threads of the host are like them: its
// memory order is not the RP2350's.
#define THREAD_CHANGES 20000u
static volatile bool core0_done;
static void *core0(void *arg) {
    uint64_t x = 0x1234567;
    (void)arg;
    for (unsigned n = 0; n < THREAD_CHANGES;) {
        if (board_set_keys(random_keys(&x))) {
            n++;
        }
    }
    core0_done = true;
    return NULL;
}
static void test_threads(void) {
    pthread_t thread;
    unsigned taken = 0;
    core0_done = false;
    if (pthread_create(&thread, NULL, core0, NULL)) {
        CHECK(!"pthread_create");
        return;
    }
    for (bool last = false; !last;) {
        last = core0_done;
        const uint64_t r = rnd();
        if (r % 4 == 0) {
            port_write((uint32_t)(r >> 8) & 0xFFFFu);
        } else if (r % 4 == 1) {
            port_write(L.levels ^ (uint32_t)((r >> 8) & 0xC000u));
        }
        if (take()) {
            taken++;
            CHECK(lines_are(core1_keys));
        }
    }
    pthread_join(thread, NULL);
    CHECK(taken == THREAD_CHANGES && core1_keys == board_keys());
}

int main(void) {
    sim_sio.fifo_st = SIO_FIFO_ST_RDY_BITS;
    board_init();
    // As cia_bus_run() begins.
    L.outputs = board.outputs;
    L.levels_in_pins = board.refresh(0xFFFFu);
    settle_board(&board);
    L.levels = 0xFFFFu;
    CHECK(lines_are(0));  // all released
    test_steps();
    test_start_over();
    test_other_request();
    test_threads();
    printf("handover: %u checks, %u failures\n", checks, failures);
    return failures != 0;
}
