// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host tests of the supervisor's start-up state machine
// (firmware/supervisor/startup.c). A small model of the board stands in
// for sv_hw.h: the rails follow POWER_ON after a delay, ~RESET follows Q1301
// and +5V, PHI0 and PHI2 run when the clocks are on and the chips are
// there, and the hooks return what a test sets. Time advances by 1 ms per
// sv_step().

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "startup.h"
#include "sv_hw.h"

// ---- Board model ----

#define NEVER 0xFFFFFFFFu

typedef struct {
    uint32_t now;
    bool out[SV_OUT_COUNT];
    uint32_t first_high[SV_OUT_COUNT];  // first time each output went high
    uint32_t last_low[SV_OUT_COUNT];    // last time each output went low
    unsigned toggles[SV_OUT_COUNT];
    // Rails: up rail_up_ms after POWER_ON rises, down rail_down_ms after it falls.
    uint32_t t_power_change;
    uint32_t rail_up_ms, rail_down_ms;
    bool rail_dead[3];      // PGOOD, CAN+5V, +9V never come up
    bool rail_stuck_on;     // all rails on regardless of POWER_ON (J1307)
    bool rail_lost[3];      // drops now
    bool vic, cpu;          // chips fitted
    int32_t phi0_ppm;       // PHI0 error
    bool clocks_on;
    uint32_t t_clocks_on;
    int programmed;         // standard programmed, -1 none
    unsigned clock_calls;
    sv_result_t clock_result;
    sv_result_t u301_result;
    bool cdone;
    uint32_t t_u301;
    bool cdone_at_run;       // U301 was configured when the controllers were released
    unsigned ready_pending;  // controllers_ready returns SV_PENDING this often
    sv_result_t ready_result;
    unsigned ready_which;
    uint32_t t_ready_first;  // first readiness poll
    sv_result_t rom_result, version_result;
    bool button;
    bool ext_reset;          // another device holds ~RESET low
    bool q1301_open;         // Q1301 does not pull ~RESET low
    uint32_t phi0_hz;
    bool verbose;
} board_t;

static board_t b;

static void board_reset(void) {
    memset(&b, 0, sizeof(b));
    for (unsigned i = 0; i < SV_OUT_COUNT; i++) {
        b.first_high[i] = NEVER;
        b.last_low[i] = NEVER;
    }
    b.now = 1000;
    b.t_power_change = 0;
    b.rail_up_ms = 5;
    b.rail_down_ms = 20;
    b.vic = b.cpu = true;
    b.programmed = -1;
    b.clock_result = SV_PASS;
    b.u301_result = SV_PASS;
    b.ready_result = SV_PASS;
    b.rom_result = b.version_result = SV_SKIP;
    b.phi0_hz = 985249;
    b.t_u301 = NEVER;
    b.t_ready_first = NEVER;
}

static bool rail(unsigned i) {
    if (b.rail_stuck_on) {
        return true;
    }
    if (b.rail_dead[i] || b.rail_lost[i]) {
        return false;
    }
    const uint32_t dt = b.now - b.t_power_change;
    return b.out[SV_OUT_POWER_ON] ? dt >= b.rail_up_ms : dt < b.rail_down_ms && b.t_power_change != 0;
}

uint32_t sv_hw_now_ms(void) {
    return b.now;
}

void sv_hw_set(sv_out_t out, bool level) {
    if (out == SV_OUT_POWER_ON && level != b.out[out]) {
        b.t_power_change = b.now;
    }
    if (level != b.out[out]) {
        b.toggles[out]++;
    }
    if (out == SV_OUT_RUN_U1401 && level && !b.out[out]) {
        b.cdone_at_run = b.cdone;
    }
    b.out[out] = level;
    if (level && b.first_high[out] == NEVER) {
        b.first_high[out] = b.now;
    }
    if (!level) {
        b.last_low[out] = b.now;
    }
}

bool sv_hw_get(sv_in_t in) {
    switch (in) {
    case SV_IN_RESET_LINE:  // R201 to +5V; Q1301 and other devices pull low
        return rail(0) && !(b.out[SV_OUT_RESET_HOLD] && !b.q1301_open) && !b.ext_reset;
    case SV_IN_PGOOD:
        return rail(0);
    case SV_IN_CAN5V:
        return rail(1);
    case SV_IN_9V:
        return rail(2);
    case SV_IN_CDONE:
        return b.cdone;
    case SV_IN_BUTTON:
        return b.button;
    default:
        return false;
    }
}

uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us) {
    const bool running = b.clocks_on && rail(1) && b.vic;
    if (!running || (in == SV_IN_PHI2 && !(b.cpu && rail(0)))) {
        return 0;
    }
    const double hz = b.phi0_hz * (1.0 + b.phi0_ppm / 1e6);
    return (uint32_t)(hz * window_us / 1e6);
}

sv_result_t sv_hw_clock_program(int standard) {
    b.clock_calls++;
    if (b.clock_result == SV_PASS) {
        b.programmed = standard;
    }
    return b.clock_result;
}

sv_result_t sv_hw_clock_outputs(bool on) {
    if (on && b.programmed < 0) {
        return SV_FAIL;
    }
    if (on && !b.clocks_on) {
        b.t_clocks_on = b.now;
    }
    b.clocks_on = on;
    return SV_PASS;
}

sv_result_t sv_hw_u301_load(void) {
    b.t_u301 = b.now;
    if (b.u301_result == SV_PASS) {
        b.cdone = true;
    }
    return b.u301_result;
}

sv_result_t sv_hw_controllers_ready(unsigned *which) {
    if (b.t_ready_first == NEVER) {
        b.t_ready_first = b.now;
    }
    *which = b.ready_which;
    if (b.ready_pending) {
        b.ready_pending--;
        return SV_PENDING;
    }
    return b.ready_result;
}

sv_result_t sv_hw_rom_check(unsigned *which) {
    *which = 2;
    return b.rom_result;
}

sv_result_t sv_hw_version_check(unsigned *which) {
    *which = 3;
    return b.version_result;
}

void sv_hw_log(const char *line) {
    if (b.verbose) {
        printf("    [%6lu] %s\n", (unsigned long)b.now, line);
    }
}

// ---- Test helpers ----

static sv_t sv;
static int failures, checks;

#define CHECK(cond, ...)                                     \
    do {                                                     \
        checks++;                                            \
        if (!(cond)) {                                       \
            failures++;                                      \
            printf("  FAIL %s:%d: %s: ", __FILE__, __LINE__, #cond); \
            printf(__VA_ARGS__);                             \
            printf("\n");                                    \
        }                                                    \
    } while (0)

static void start(void) {
    sv_config_t cfg;
    sv_default_config(&cfg);
    cfg.phi0_hz = b.phi0_hz;
    sv_init(&sv, &cfg);
}

static void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        sv_step(&sv);
        b.now++;
    }
}

// Runs until `state` or `ms` have passed; returns whether it got there.
static bool run_until(sv_state_t state, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        if (sv.state == state) {
            return true;
        }
        sv_step(&sv);
        b.now++;
    }
    return sv.state == state;
}

static void safe_off(const char *when) {
    CHECK(b.out[SV_OUT_RESET_HOLD], "%s: ~RESET held", when);
    CHECK(!b.out[SV_OUT_POWER_ON], "%s: POWER_ON low", when);
    CHECK(!b.out[SV_OUT_PLA_ENABLE], "%s: PLA_ENABLE low", when);
    CHECK(!b.out[SV_OUT_RUN_U1401] && !b.out[SV_OUT_RUN_CIA1] && !b.out[SV_OUT_RUN_CIA2], "%s: RUN low", when);
    CHECK(!b.clocks_on, "%s: clock outputs off", when);
}

// Rising edges of the ERR LED within `ms`.
static unsigned err_flashes(uint32_t ms) {
    unsigned n = 0;
    bool last = b.out[SV_OUT_LED_ERR];
    for (uint32_t i = 0; i < ms; i++) {
        sv_step(&sv);
        b.now++;
        if (b.out[SV_OUT_LED_ERR] && !last) {
            n++;
        }
        last = b.out[SV_OUT_LED_ERR];
    }
    return n;
}

// ---- Tests ----

static void test_normal_start(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    const uint32_t *hi = b.first_high, *lo = b.last_low;
    CHECK(b.programmed == 0, "PAL programmed: %d", b.programmed);
    CHECK(b.t_u301 != NEVER && b.cdone_at_run, "U301 loaded before the controllers run");
    CHECK(hi[SV_OUT_RUN_U1401] == hi[SV_OUT_RUN_CIA1] && hi[SV_OUT_RUN_CIA1] == hi[SV_OUT_RUN_CIA2],
          "the three controllers released together");
    CHECK(hi[SV_OUT_RUN_U1401] <= b.t_ready_first && b.t_ready_first <= hi[SV_OUT_POWER_ON],
          "readiness asked before POWER_ON");
    CHECK(b.t_clocks_on > hi[SV_OUT_POWER_ON] + b.rail_up_ms, "clock outputs on after the rails: %lu",
          (unsigned long)b.t_clocks_on);
    CHECK(hi[SV_OUT_PLA_ENABLE] > b.t_clocks_on && hi[SV_OUT_PLA_ENABLE] < lo[SV_OUT_RESET_HOLD],
          "PLA_ENABLE after the clocks, before ~RESET is released");
    CHECK(lo[SV_OUT_RESET_HOLD] - hi[SV_OUT_POWER_ON] >= 500, "~RESET held %lu ms after POWER_ON",
          (unsigned long)(lo[SV_OUT_RESET_HOLD] - hi[SV_OUT_POWER_ON]));
    CHECK(lo[SV_OUT_RESET_HOLD] - hi[SV_OUT_POWER_ON] <= 510, "and not much longer: %lu ms",
          (unsigned long)(lo[SV_OUT_RESET_HOLD] - hi[SV_OUT_POWER_ON]));
    CHECK(sv.phi0_count == 9852 && sv.phi2_count == 9852, "counts %lu %lu", (unsigned long)sv.phi0_count,
          (unsigned long)sv.phi2_count);
    run(2000);
    CHECK(sv.state == SV_RUNNING, "still running: %s", sv_state_name(sv.state));
    CHECK(b.out[SV_OUT_LED_RDY] && !b.out[SV_OUT_LED_ERR], "RDY on, ERR off");
    const unsigned t0 = b.toggles[SV_OUT_HEARTBEAT];
    run(2000);
    const unsigned n = b.toggles[SV_OUT_HEARTBEAT] - t0;
    CHECK(n == 4, "heartbeat at 1 Hz: %u toggles in 2 s", n);
}

static void test_held_without_u301(void) {
    board_reset();
    b.u301_result = SV_SKIP;
    start();
    CHECK(run_until(SV_HELD, 3000), "state %s", sv_state_name(sv.state));
    run(1000);
    CHECK(sv.state == SV_HELD, "stays held: %s", sv_state_name(sv.state));
    CHECK(b.out[SV_OUT_POWER_ON] && b.clocks_on, "rails and clocks on");
    CHECK(b.out[SV_OUT_RESET_HOLD], "~RESET held");
    CHECK(b.first_high[SV_OUT_PLA_ENABLE] == NEVER, "PLA_ENABLE never high");
}

static void test_clock_synth_fails(void) {
    board_reset();
    b.clock_result = SV_FAIL;
    start();
    CHECK(run_until(SV_FAULT, 2000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_CLOCK_SYNTH, "error %d", sv.error);
    CHECK(b.clock_calls == 2, "two attempts: %u", b.clock_calls);
    CHECK(b.first_high[SV_OUT_POWER_ON] == NEVER, "POWER_ON never high");
    CHECK(b.first_high[SV_OUT_RUN_U1401] == NEVER, "controllers never run");
    safe_off("clock fault");
    // Code 21: two flashes, a 1 s gap, one flash and a 2 s pause: 4.5 s.
    // Count one period from the pause of the first.
    run(4000);
    CHECK(err_flashes(4500) == 3, "ERR flashes 2 + 1");
    CHECK(!b.out[SV_OUT_LED_RDY], "RDY off");
}

static void test_no_vic(void) {
    board_reset();
    b.vic = false;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_NO_PHI0, "error %d", sv.error);
    CHECK(b.first_high[SV_OUT_POWER_ON] != NEVER, "the rails were on");
    CHECK(b.first_high[SV_OUT_PLA_ENABLE] == NEVER, "PLA_ENABLE never high");
    safe_off("no PHI0");
}

static void test_no_cpu(void) {
    board_reset();
    b.cpu = false;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_NO_PHI2, "error %d", sv.error);
    safe_off("no PHI2");
}

static void test_phi0_frequency(void) {
    board_reset();
    b.phi0_ppm = 38000;  // an NTSC dot clock with PAL expected
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_PHI0_FREQ, "error %d", sv.error);
    board_reset();
    b.phi0_ppm = 3000;  // within the 0.5 %
    start();
    CHECK(run_until(SV_RUNNING, 3000), "0.3 %% off still runs: %s", sv_state_name(sv.state));
}

static void test_rail_does_not_come_up(void) {
    board_reset();
    b.rail_dead[2] = true;  // +9V
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_9V, "error %d", sv.error);
    CHECK(b.last_low[SV_OUT_POWER_ON] - b.first_high[SV_OUT_POWER_ON] <= 101, "off after the 100 ms timeout: %lu",
          (unsigned long)(b.last_low[SV_OUT_POWER_ON] - b.first_high[SV_OUT_POWER_ON]));
    safe_off("+9V");
}

static void test_pgood_lost(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(100);
    b.rail_lost[0] = true;
    const uint32_t t = b.now;
    run(1);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_PGOOD, "state %s error %d", sv_state_name(sv.state), sv.error);
    CHECK(b.last_low[SV_OUT_POWER_ON] == t && b.last_low[SV_OUT_PLA_ENABLE] == t, "switched off in the same step");
    safe_off("PGOOD lost");
    // CAN+5V lost while running.
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.rail_lost[1] = true;
    run(1);
    CHECK(sv.error == SV_ERR_CAN5V, "CAN+5V lost: error %d", sv.error);
}

static void test_soft_reset(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    // A 5 ms bounce does nothing.
    b.button = true;
    run(5);
    b.button = false;
    run(100);
    CHECK(sv.state == SV_RUNNING && sv.soft_resets == 0, "bounce ignored: %s", sv_state_name(sv.state));
    // A real press.
    b.button = true;
    run(60);
    b.button = false;
    CHECK(sv.state == SV_SOFT_RESET, "state %s", sv_state_name(sv.state));
    CHECK(b.out[SV_OUT_RESET_HOLD] && !sv_hw_get(SV_IN_RESET_LINE), "~RESET low");
    const uint32_t held_from = b.now;
    CHECK(run_until(SV_RUNNING, 1000), "back to running: %s", sv_state_name(sv.state));
    CHECK(b.now - held_from >= 440 && b.now - held_from <= 500, "pulse about 500 ms: %lu ms after the check",
          (unsigned long)(b.now - held_from));
    CHECK(sv.soft_resets == 1 && b.out[SV_OUT_POWER_ON], "one soft reset, rails stay on");
    // Over USB.
    sv_request_reset(&sv);
    run(1);
    CHECK(sv.state == SV_SOFT_RESET, "USB reset: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 1000), "back to running: %s", sv_state_name(sv.state));
}

static void test_external_reset(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.ext_reset = true;
    run(50);
    b.ext_reset = false;
    run(50);
    CHECK(sv.state == SV_RUNNING && sv.ext_resets == 1, "logged once, still running: %s %lu",
          sv_state_name(sv.state), (unsigned long)sv.ext_resets);
}

static void test_reset_line_faults(void) {
    board_reset();
    b.q1301_open = true;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_RESET_NOT_LOW, "Q1301 open: error %d", sv.error);
    board_reset();
    b.ext_reset = true;  // something holds ~RESET low
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_RESET_STUCK, "stuck low: error %d", sv.error);
}

static void test_rails_stuck_on(void) {
    board_reset();
    b.rail_stuck_on = true;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_RAILS_STUCK_ON, "error %d", sv.error);
    CHECK(b.clock_calls == 0, "nothing programmed");
}

static void test_rails_still_up_at_boot(void) {
    // #111: the supervisor restarts while the rails are still discharging.
    board_reset();
    b.out[SV_OUT_POWER_ON] = true;
    b.t_power_change = b.now - 100;
    const uint32_t t_boot = b.now;
    start();
    run(1);
    CHECK(!b.out[SV_OUT_POWER_ON] && b.out[SV_OUT_RESET_HOLD], "safe state at once");
    CHECK(sv.state == SV_RAILS_DOWN, "waits for the rails: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 3000), "then starts: %s", sv_state_name(sv.state));
    // The rails read off 20 ms after POWER_ON falls, then 100 ms of settling.
    CHECK(b.first_high[SV_OUT_POWER_ON] >= t_boot + b.rail_down_ms + 100, "on again only after the rails were off: %lu",
          (unsigned long)(b.first_high[SV_OUT_POWER_ON] - t_boot));
}

static void test_controllers(void) {
    board_reset();
    b.ready_pending = 300;  // 300 ms
    start();
    CHECK(run_until(SV_RUNNING, 3000), "slow controllers: %s", sv_state_name(sv.state));
    board_reset();
    b.ready_pending = 100000;
    b.ready_which = 2;
    start();
    CHECK(run_until(SV_FAULT, 4000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_CIA1_READY, "CIA 1 not ready: error %d", sv.error);
    CHECK(b.first_high[SV_OUT_POWER_ON] == NEVER, "rails never on");
    safe_off("controllers");
    board_reset();
    b.rom_result = SV_FAIL;
    start();
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_ROM_KERNAL, "ROM: error %d", sv.error);
    board_reset();
    b.version_result = SV_FAIL;
    start();
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_CIA2_VERSION, "version: error %d", sv.error);
}

static void test_restart_from_fault(void) {
    board_reset();
    b.vic = false;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    b.vic = true;  // the chip is fitted now
    run(200);
    b.button = true;
    run(40);
    b.button = false;
    CHECK(run_until(SV_RUNNING, 3000), "restarted by the button: %s", sv_state_name(sv.state));
    sv_request_restart(&sv);
    run(1);
    safe_off("restart");
    CHECK(run_until(SV_RUNNING, 3000), "restarted over USB: %s", sv_state_name(sv.state));
}

int main(int argc, char **argv) {
    const bool verbose = argc > 1 && !strcmp(argv[1], "-v");
    static const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"normal start", test_normal_start},
        {"held without U301", test_held_without_u301},
        {"clock synthesizer fails", test_clock_synth_fails},
        {"no VIC-II", test_no_vic},
        {"no 6510", test_no_cpu},
        {"PHI0 frequency", test_phi0_frequency},
        {"rail does not come up", test_rail_does_not_come_up},
        {"rail lost while running", test_pgood_lost},
        {"soft reset", test_soft_reset},
        {"external reset", test_external_reset},
        {"reset line faults", test_reset_line_faults},
        {"rails stuck on", test_rails_stuck_on},
        {"rails still up at boot", test_rails_still_up_at_boot},
        {"controllers, ROM and versions", test_controllers},
        {"restart from a fault", test_restart_from_fault},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int before = failures;
        printf("%s\n", tests[i].name);
        board_reset();
        b.verbose = verbose;
        tests[i].fn();
        if (failures != before) {
            printf("  %d failed\n", failures - before);
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
