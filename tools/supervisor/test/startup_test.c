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
    uint32_t rail_stays[3];  // after a reset of the supervisor: up this much longer, each on its own
    unsigned rail_noise;     // ... and reads high now and then for so many ms more
    bool rail_dead[3];      // PGOOD, CAN+5V, +9V never come up
    bool rail_stuck_on;     // all rails on regardless of POWER_ON (J1307)
    bool rail_lost[3];      // drops now
    bool vic, cpu;          // chips fitted
    int32_t phi0_ppm;       // PHI0 error
    uint32_t count_ms;      // time that counting PHI0 or PHI2 takes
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
    unsigned rom_which;
    bool rom_stubs;          // what the last ROM check was told
    bool button;
    bool ext_reset;          // another device holds ~RESET low
    bool line_was, fell;     // GPIO1's latch of a falling edge
    bool pulse_in_look;      // a pulse just after the next look at that latch
    bool q1301_open;         // Q1301 does not pull ~RESET low
    unsigned held_logs;      // log lines about ~RESET held from outside
    uint32_t phi0_hz;
    bool outputs_fail;       // the clock outputs cannot be enabled
    unsigned outputs_lost;   // or not at the first attempts, this many
    uint32_t u301_ms;        // time that loading U301 takes
    sv_out_t trip_out;       // the rail watch trips just before this output goes high ...
    bool trip_set;           // ... if this is true
    // Order of events within a millisecond: a sequence number for each.
    unsigned seq;
    unsigned seq_low[SV_OUT_COUNT];  // last time each output went low
    unsigned seq_clocks_off;
    // An interrupt of the rail watch in the middle of counting PHI0: drop
    // this rail and run the watch this often from sv_hw_count_edges().
    int lose_while_counting;
    bool verbose;
    sv_boot_reason_t boot_reason;
    uint32_t activity;
    sv_result_t clear_result;  // after clear_pending polls
    unsigned clear_pending;
    unsigned clear_starts, clear_polls;
    bool clear_reset_low;      // ~RESET was low at every clear call
    uint32_t clear_left;       // left_ms of the last clear call
    uint32_t clear_sure_until; // ~RESET promised low until then
    // Bring-up options (#256).
    uint8_t ready_run, version_run;  // the RUN mask the hooks were asked with
    unsigned rom_calls;
    unsigned standard_calls;
    int card_standard;       // -1: sv_hw_standard() changes nothing
    bool standard_late;      // it came after the clocks were programmed or with the rails on
    unsigned settings_calls;
    uint8_t settings_run;    // what the last sv_hw_controller_settings() was told
    int settings_standard;
    bool settings_early;     // it came with ~RESET released or before a controller was ready
    unsigned seq_high[SV_OUT_COUNT];  // last time each output went high
    uint32_t t_high[SV_OUT_COUNT];
    unsigned power_ups;
    uint32_t t_power_up[16], t_power_down[16];  // POWER_ON edges, the first 16
    unsigned power_downs;
    bool trigger_ok;  // the heartbeat rose just before every POWER_ON in repeat mode
} board_t;

static board_t b;
static sv_t sv;

// The controllers drive the bus after 50 ms of ~CAS or PHI2 (#262, #276; up
// to 52 ms with their windows). With some reserve.
#define CLOCKS_BEFORE_RELEASE_MS 100u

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
    b.card_standard = -1;
    b.clock_result = SV_PASS;
    b.u301_result = SV_PASS;
    b.ready_result = SV_PASS;
    b.rom_result = b.version_result = SV_SKIP;
    b.rom_which = 2;
    b.phi0_hz = 985249;
    b.t_u301 = NEVER;
    b.t_ready_first = NEVER;
    b.boot_reason = SV_BOOT_POWER_ON;
    b.clear_result = SV_PASS;
    b.clear_reset_low = true;
    b.trigger_ok = true;
}

static bool rail(unsigned i) {
    if (b.rail_stuck_on) {
        return true;
    }
    if (b.rail_dead[i] || b.rail_lost[i]) {
        return false;
    }
    const uint32_t dt = b.now - b.t_power_change;
    if (!b.out[SV_OUT_POWER_ON] && b.t_power_change != 0 && dt >= b.rail_down_ms &&
        (dt < b.rail_down_ms + b.rail_stays[i] ||
         (dt < b.rail_down_ms + b.rail_stays[i] + b.rail_noise && (dt + i) % 7 == 0))) {
        return true;
    }
    return b.out[SV_OUT_POWER_ON] ? dt >= b.rail_up_ms : dt < b.rail_down_ms && b.t_power_change != 0;
}

static unsigned run_unpowered;
static unsigned released_early;

// Brings the latch up to date: after everything that moves ~RESET.
static void line_moved(void) {
    const bool high = sv_hw_get(SV_IN_RESET_LINE);
    b.fell = b.fell || (b.line_was && !high);
    b.line_was = high;
}

// Something outside pulls ~RESET low, and lets go before anybody looks.
static void pulse(void) {
    line_moved();
    b.ext_reset = true;
    line_moved();
    b.ext_reset = false;
    line_moved();
}

bool sv_hw_reset_fell(bool clear) {
    line_moved();
    const bool fell = b.fell;
    b.fell = fell && !clear;
    if (b.pulse_in_look && clear) {
        b.pulse_in_look = false;
        pulse();
    }
    return fell;
}

uint32_t sv_hw_now_ms(void) {
    return b.now;
}

void sv_hw_set(sv_out_t out, bool level) {
    if (b.trip_set && out == b.trip_out && level) {
        // The interrupt between set()'s check and the pin.
        b.trip_set = false;
        b.rail_lost[0] = true;
        for (unsigned i = 0; i < SV_WATCH_SAMPLES; i++) {
            sv_watch_tick(&sv);
        }
    }
    const bool was = b.out[out];
    if (out == SV_OUT_POWER_ON && level != b.out[out]) {
        b.t_power_change = b.now;
    }
    if (level != b.out[out]) {
        b.toggles[out]++;
    }
    if (out == SV_OUT_RESET_HOLD && !level && b.out[out] &&
        (!b.clocks_on || b.now - b.t_clocks_on < CLOCKS_BEFORE_RELEASE_MS)) {
        released_early++;  // the controllers may not drive the bus yet (checked after every test)
    }
    if (out == SV_OUT_RUN_U1401 && level && !b.out[out]) {
        b.cdone_at_run = b.cdone;
    }
    if ((out == SV_OUT_RUN_U1401 || out == SV_OUT_RUN_CIA1 || out == SV_OUT_RUN_CIA2) && level && !b.out[out] &&
        !(rail(0) && rail(1) && rail(2))) {
        run_unpowered++;  // a controller started with a rail off (checked after every test)
    }
    b.out[out] = level;
    line_moved();
    if (level && b.first_high[out] == NEVER) {
        b.first_high[out] = b.now;
    }
    if (!level) {
        b.last_low[out] = b.now;
        b.seq_low[out] = ++b.seq;
    }
    if (level && !was) {
        b.seq_high[out] = ++b.seq;
        b.t_high[out] = b.now;
    }
    if (out == SV_OUT_POWER_ON && level != was) {
        if (level) {
            if (b.power_ups < 16) {
                b.t_power_up[b.power_ups] = b.now;
            }
            b.power_ups++;
            // In repeat mode GPIO32 is the scope trigger: it must have
            // risen in this same millisecond, just before.
            if (sv.cfg.repeat_on_ms &&
                !(b.out[SV_OUT_HEARTBEAT] && b.t_high[SV_OUT_HEARTBEAT] == b.now &&
                  b.seq_high[SV_OUT_HEARTBEAT] < b.seq_high[SV_OUT_POWER_ON])) {
                b.trigger_ok = false;
            }
        } else {
            if (b.power_downs < 16) {
                b.t_power_down[b.power_downs] = b.now;
            }
            b.power_downs++;
        }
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
    if (b.lose_while_counting) {
        b.rail_lost[b.lose_while_counting - 1] = true;
        for (unsigned i = 0; i < SV_WATCH_SAMPLES; i++) {
            sv_watch_tick(&sv);
        }
    }
    b.now += b.count_ms;
    const bool running = b.clocks_on && rail(1) && b.vic;
    if (!running || (in == SV_IN_PHI2 && !(b.cpu && rail(0)))) {
        return 0;
    }
    const double hz = b.phi0_hz * (1.0 + b.phi0_ppm / 1e6);
    return (uint32_t)(hz * window_us / 1e6);
}

void sv_hw_standard(int *standard, uint32_t *phi0_hz) {
    b.standard_calls++;
    if (b.out[SV_OUT_POWER_ON] || !b.out[SV_OUT_RESET_HOLD] || b.clock_calls) {
        b.standard_late = true;
    }
    if (b.card_standard >= 0) {
        *standard = b.card_standard;
        *phi0_hz = b.card_standard ? 1022727 : 985249;
    }
}

sv_result_t sv_hw_clock_program(int standard) {
    b.clock_calls++;
    if (b.clock_result == SV_PASS) {
        b.programmed = standard;
    }
    return b.clock_result;
}

sv_result_t sv_hw_clock_outputs(bool on) {
    if (on && (b.programmed < 0 || b.outputs_fail)) {
        return SV_FAIL;
    }
    if (on && b.outputs_lost) {
        b.outputs_lost--;
        return SV_FAIL;
    }
    if (!on) {
        b.seq_clocks_off = ++b.seq;
    }
    if (on && !b.clocks_on) {
        b.t_clocks_on = b.now;
    }
    b.clocks_on = on;
    return SV_PASS;
}

sv_result_t sv_hw_u301_load(void) {
    b.t_u301 = b.now;
    b.now += b.u301_ms;
    if (b.u301_result == SV_PASS) {
        b.cdone = true;
    }
    return b.u301_result;
}

sv_result_t sv_hw_controllers_ready(uint8_t run, unsigned *which) {
    b.ready_run = run;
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

sv_result_t sv_hw_rom_check(bool stubs, unsigned *which) {
    b.rom_stubs = stubs;
    b.rom_calls++;
    *which = b.rom_which;
    return b.rom_result;
}

sv_result_t sv_hw_version_check(uint8_t run, unsigned *which) {
    b.version_run = run;
    *which = 3;
    return b.version_result;
}

void sv_hw_controller_settings(uint8_t run, int standard) {
    b.settings_calls++;
    b.settings_run = run;
    b.settings_standard = standard;
    if (!b.out[SV_OUT_RESET_HOLD] || b.ready_pending) {
        b.settings_early = true;
    }
}

sv_result_t sv_hw_clear_ram(bool start, uint32_t left_ms) {
    b.clear_left = left_ms;
    b.clear_sure_until = b.now + left_ms;
    if (start) {
        b.clear_starts++;
    } else {
        b.clear_polls++;
    }
    if (sv_hw_get(SV_IN_RESET_LINE)) {
        b.clear_reset_low = false;
    }
    if (b.clear_pending) {
        b.clear_pending--;
        return SV_PENDING;
    }
    return b.clear_result;
}

uint32_t sv_hw_activity(void) {
    return b.activity;
}

sv_boot_reason_t sv_hw_boot_reason(void) {
    return b.boot_reason;
}

void sv_hw_log(const char *line) {
    b.held_logs += strstr(line, "held low from outside") != NULL;
    if (b.verbose) {
        printf("    [%6lu] %s\n", (unsigned long)b.now, line);
    }
}

// ---- Test helpers ----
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

// One millisecond: a pass of the main loop and two ticks of the rail watch.
static void step_ms(void) {
    line_moved();
    sv_step(&sv);
    for (unsigned i = 0; i < 1000 / SV_WATCH_TICK_US; i++) {
        sv_watch_tick(&sv);
    }
    b.now++;
}

static void run(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        step_ms();
    }
}

// Runs until `state` or `ms` have passed; returns whether it got there.
static bool run_until(sv_state_t state, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        if (sv.state == state) {
            return true;
        }
        step_ms();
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
        step_ms();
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
    CHECK(hi[SV_OUT_RUN_U1401] + 1 >= hi[SV_OUT_POWER_ON] + b.rail_up_ms + sv.cfg.rails_settle_ms,
          "the controllers run only once the rails are up and settled: RUN %lu ms after POWER_ON",
          (unsigned long)(hi[SV_OUT_RUN_U1401] - hi[SV_OUT_POWER_ON]));
    CHECK(hi[SV_OUT_RUN_U1401] <= b.t_ready_first && b.t_ready_first < lo[SV_OUT_RESET_HOLD],
          "readiness asked after RUN, with ~RESET held");
    CHECK(b.t_clocks_on > hi[SV_OUT_POWER_ON] + b.rail_up_ms && b.t_clocks_on >= b.t_ready_first,
          "clock outputs on after the rails and the controllers: %lu", (unsigned long)b.t_clocks_on);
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
    const unsigned t0 = b.toggles[SV_OUT_HEARTBEAT];
    run(2000);
    const unsigned n = b.toggles[SV_OUT_HEARTBEAT] - t0;
    CHECK(n == 20, "heartbeat at 5 Hz while it waits: %u toggles in 2 s", n);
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
    CHECK(b.last_low[SV_OUT_POWER_ON] - b.first_high[SV_OUT_POWER_ON] <= 501, "off after the 500 ms timeout: %lu",
          (unsigned long)(b.last_low[SV_OUT_POWER_ON] - b.first_high[SV_OUT_POWER_ON]));
    safe_off("+9V");
}

// U601 holds the input switch off for up to 280 ms after the 12 V input is
// good (#333), and the supervisor may be up long before that.
static void test_rails_late(void) {
    board_reset();
    b.rail_up_ms = 400;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "late rails still start: %s", sv_state_name(sv.state));
}

static void test_pgood_lost(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(100);
    b.rail_lost[0] = true;
    const uint32_t t = b.now;
    run(3);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_PGOOD, "state %s error %d", sv_state_name(sv.state), sv.error);
    CHECK(b.t_power_change - t <= 1, "switched off within 1.5 ms: %lu", (unsigned long)(b.t_power_change - t));
    safe_off("PGOOD lost");
    // CAN+5V lost while running.
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.rail_lost[1] = true;
    run(3);
    CHECK(sv.error == SV_ERR_CAN5V, "CAN+5V lost: error %d", sv.error);
}

// The review of #235: the main loop can stop (USB serial, a library), so
// the rail watch must switch off by itself, from its timer interrupt.
static void test_rail_watch_without_main_loop(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.rail_lost[2] = true;
    for (unsigned i = 0; i < SV_WATCH_SAMPLES; i++) {
        sv_watch_tick(&sv);
    }
    CHECK(!b.out[SV_OUT_POWER_ON] && !b.out[SV_OUT_PLA_ENABLE] && b.out[SV_OUT_RESET_HOLD],
          "off from the interrupt alone: POWER_ON %d PLA_ENABLE %d RESET_HOLD %d", b.out[SV_OUT_POWER_ON],
          b.out[SV_OUT_PLA_ENABLE], b.out[SV_OUT_RESET_HOLD]);
    CHECK(!b.out[SV_OUT_RUN_U1401] && !b.out[SV_OUT_RUN_CIA1] && !b.out[SV_OUT_RUN_CIA2], "RUN low");
    CHECK(sv.state == SV_RUNNING && b.clocks_on, "the rest waits for the main loop");
    run(1);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_9V, "state %s error %d", sv_state_name(sv.state), sv.error);
    safe_off("+9V lost, main loop stopped");
}

// One or two low samples are a glitch; three in a row (1 to 1.5 ms) trip.
static void test_rail_glitch(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    for (unsigned n = 1; n < SV_WATCH_SAMPLES; n++) {
        b.rail_lost[0] = true;
        for (unsigned i = 0; i < n; i++) {
            sv_watch_tick(&sv);
        }
        b.rail_lost[0] = false;
        run(5);
        CHECK(sv.state == SV_RUNNING && b.out[SV_OUT_POWER_ON], "%u low samples: state %s", n,
              sv_state_name(sv.state));
    }
    // Low samples of different rails do not add up.
    b.rail_lost[0] = true;
    sv_watch_tick(&sv);
    sv_watch_tick(&sv);
    b.rail_lost[0] = false;
    b.rail_lost[1] = true;
    sv_watch_tick(&sv);
    b.rail_lost[1] = false;
    run(5);
    CHECK(sv.state == SV_RUNNING, "two rails, one sample each: %s", sv_state_name(sv.state));
    b.rail_lost[0] = true;
    run(3);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_PGOOD, "three samples: state %s error %d",
          sv_state_name(sv.state), sv.error);
}

// The interrupt can trip in the middle of a step: the step must not switch
// anything on afterwards (here PLA_ENABLE, set at the end of clock-check).
static void test_rail_trip_inside_a_step(void) {
    board_reset();
    b.lose_while_counting = 3;  // +9V
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_9V, "error %d", sv.error);
    CHECK(b.first_high[SV_OUT_PLA_ENABLE] == NEVER, "PLA_ENABLE never high");
    CHECK(b.last_low[SV_OUT_RESET_HOLD] == NEVER, "~RESET never released");
    safe_off("+9V lost while counting");
}

// The order of shut_down() (#48, #86, and the review of #235): ~RESET low,
// PLA_ENABLE low, the three RUN lines low, POWER_ON low, then the clock
// outputs over I2C.
static void test_shutdown_order(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    // A soft reset in which ~RESET does not go low (code 61) goes through
    // shut_down() and stays in fault, which sets nothing again.
    sv_request_reset(&sv);
    run(1);
    b.q1301_open = true;
    const unsigned s0 = b.seq;
    CHECK(run_until(SV_FAULT, 1000) && sv.error == SV_ERR_RESET_NOT_LOW, "state %s error %d",
          sv_state_name(sv.state), sv.error);
    const unsigned *lo = b.seq_low;
    CHECK(b.out[SV_OUT_RESET_HOLD], "~RESET held");
    CHECK(lo[SV_OUT_PLA_ENABLE] > s0 && lo[SV_OUT_PLA_ENABLE] < lo[SV_OUT_RUN_U1401], "PLA_ENABLE before RUN");
    CHECK(lo[SV_OUT_RUN_U1401] > s0 && lo[SV_OUT_RUN_U1401] < lo[SV_OUT_POWER_ON] &&
              lo[SV_OUT_RUN_CIA1] < lo[SV_OUT_POWER_ON] && lo[SV_OUT_RUN_CIA2] < lo[SV_OUT_POWER_ON],
          "the controllers in reset before POWER_ON");
    CHECK(lo[SV_OUT_POWER_ON] < b.seq_clocks_off, "POWER_ON before the clock outputs (I2C)");
}

static void test_clock_outputs_fail(void) {
    board_reset();
    b.outputs_fail = true;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_CLOCK_SYNTH, "error %d", sv.error);
    CHECK(b.first_high[SV_OUT_POWER_ON] != NEVER, "after POWER_ON");
    CHECK(b.first_high[SV_OUT_PLA_ENABLE] == NEVER, "PLA_ENABLE never high");
    safe_off("clock outputs");
}

static void test_clock_outputs_second_attempt(void) {
    board_reset();
    b.outputs_lost = 1;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "one lost transfer: %s", sv_state_name(sv.state));
}

// Loading U301 takes its own time, not the rails'.
static void test_u301_slow(void) {
    board_reset();
    b.u301_ms = 45;
    sv_config_t cfg;
    sv_default_config(&cfg);
    b.rail_up_ms = cfg.rails_up_timeout_ms - 10;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s error %d", sv_state_name(sv.state), sv.error);
}

// The rail watch's interrupt just before an output goes high: nothing may
// stay on until the next step.
static void test_trip_inside_set(void) {
    static const sv_out_t outs[] = {SV_OUT_RUN_U1401, SV_OUT_RUN_CIA1, SV_OUT_RUN_CIA2, SV_OUT_PLA_ENABLE};
    for (unsigned i = 0; i < sizeof(outs) / sizeof(outs[0]); i++) {
        board_reset();
        start();
        b.trip_out = outs[i];
        b.trip_set = true;
        for (unsigned ms = 0; ms < 3000 && b.trip_set; ms++) {
            b.now++;
            sv_step(&sv);
            if (!b.trip_set) {
                CHECK(!b.out[outs[i]] && !b.out[SV_OUT_POWER_ON], "output %u off again at once", (unsigned)outs[i]);
            }
        }
        CHECK(!b.trip_set, "output %u was tried", (unsigned)outs[i]);
        CHECK(run_until(SV_FAULT, 10) && sv.error == SV_ERR_PGOOD, "state %s", sv_state_name(sv.state));
        run_unpowered = 0;  // the pulse itself is what the test makes
    }
}

static void test_ntsc(void) {
    board_reset();
    b.phi0_hz = 1022727;
    sv_config_t cfg;
    sv_default_config(&cfg);
    cfg.standard = 1;
    cfg.phi0_hz = 1022727;
    sv_init(&sv, &cfg);
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    CHECK(b.programmed == 1, "NTSC programmed: %d", b.programmed);
    CHECK(sv.phi0_count == 10227 && sv.phi2_count == 10227, "counts %lu %lu", (unsigned long)sv.phi0_count,
          (unsigned long)sv.phi2_count);
    // A PAL VIC-II with NTSC set.
    board_reset();
    b.phi0_hz = 985249;
    sv_init(&sv, &cfg);
    CHECK(run_until(SV_FAULT, 3000), "PAL chip: state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_PHI0_FREQ, "error %d", sv.error);
}

static void test_soft_reset(void) {
    // A `reset` during the start-up is dropped, not kept for later.
    board_reset();
    start();
    CHECK(run_until(SV_RESET_WAIT, 3000), "state %s", sv_state_name(sv.state));
    sv_request_reset(&sv);
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(50);
    CHECK(sv.state == SV_RUNNING && sv.soft_resets == 0, "no late reset: %s", sv_state_name(sv.state));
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
    // A press that is held on (#97's hotkey) reads as held all the way;
    // ~RESET stays low until it is let go, and before 5 s it stays a soft
    // reset.
    CHECK(!sv_button_held(&sv), "not held");
    b.button = true;
    run(60);
    bool held = true, released = false;
    for (unsigned i = 0; i < 2000; i++) {
        held = held && sv_button_held(&sv);
        released = released || sv.state == SV_RELEASE_CHECK;
        run(1);
    }
    CHECK(held && !released && sv.state == SV_SOFT_RESET && sv.soft_resets == 2, "held for 2 s: %d", held);
    b.button = false;
    run(60);
    CHECK(!sv_button_held(&sv) && !sv.cold && b.clear_starts == 0, "let go");
    CHECK(run_until(SV_RUNNING, 100) && sv.soft_resets == 2, "running again: %s", sv_state_name(sv.state));
    // Over USB. PLAY of the virtual Datasette stays down all the way (#100).
    CHECK(sv_c64_on(&sv), "on while running");
    sv_request_reset(&sv);
    run(1);
    CHECK(sv.state == SV_SOFT_RESET, "USB reset: %s", sv_state_name(sv.state));
    bool on = true, checked = false;
    for (unsigned i = 0; i < 1000 && sv.state != SV_RUNNING; i++) {
        on = on && sv_c64_on(&sv);
        checked = checked || sv.state == SV_RELEASE_CHECK;
        run(1);
    }
    CHECK(sv.state == SV_RUNNING, "back to running: %s", sv_state_name(sv.state));
    CHECK(on && checked, "on through the release check: %d %d", on, checked);
    sv_t off = sv;
    off.state = SV_FAULT;
    CHECK(!sv_c64_on(&off), "off in fault");
}

static void test_external_reset(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv_c64_running(&sv), "the C64 runs");
    b.ext_reset = true;
    CHECK(!sv_c64_running(&sv), "the line itself counts, before the next step");
    run(50);
    CHECK(sv.state == SV_RUNNING && !sv_c64_running(&sv) && sv_c64_on(&sv), "low: on, but not running");
    b.ext_reset = false;
    CHECK(!sv_c64_running(&sv), "released: not before a step has seen it");
    run(50);
    CHECK(sv.state == SV_RUNNING && sv.ext_resets == 1, "logged once, still running: %s %lu",
          sv_state_name(sv.state), (unsigned long)sv.ext_resets);
    CHECK(sv_c64_running(&sv), "the C64 runs again");
    // A reset asked for while the line is low (a program started just then):
    // it takes over, and the C64 runs after it.
    b.ext_reset = true;
    run(50);
    sv_request_reset(&sv);
    run(50);
    CHECK(sv.state == SV_SOFT_RESET && !sv_c64_running(&sv), "soft reset: %s", sv_state_name(sv.state));
    b.ext_reset = false;
    CHECK(run_until(SV_RUNNING, 1000) && sv_c64_running(&sv) && sv.ext_resets == 2, "running: %s",
          sv_state_name(sv.state));
}

// A pulse from outside that is over before the state machine looks (#373).
static void test_short_external_reset(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    // The supervisor's own pulses do not count.
    run(100);
    CHECK(sv.ext_resets == 0 && sv_c64_running(&sv), "after the start-up: %lu", (unsigned long)sv.ext_resets);
    sv_request_reset(&sv);
    run(2);
    CHECK(run_until(SV_RUNNING, 1000), "soft reset");
    CHECK(sv_c64_running(&sv), "running at once");
    sv_request_cold_reset(&sv);
    run(2);
    CHECK(run_until(SV_RUNNING, 1000), "cold reset");
    run(100);
    CHECK(sv.ext_resets == 0 && sv.soft_resets == 2 && sv_c64_running(&sv), "own resets: %lu", (unsigned long)sv.ext_resets);

    pulse();
    CHECK(sv_hw_get(SV_IN_RESET_LINE) && !sv_c64_running(&sv), "known before the next step");
    CHECK(!sv_c64_running(&sv), "and asking does not forget it");
    run(1);
    CHECK(sv.state == SV_RUNNING && sv.ext_resets == 1 && !sv_c64_running(&sv) && sv_c64_on(&sv),
          "counted, still on: %s %lu", sv_state_name(sv.state), (unsigned long)sv.ext_resets);
    run(19);
    CHECK(!sv_c64_running(&sv), "not settled yet");
    run(2);
    CHECK(sv_c64_running(&sv) && sv.ext_resets == 1, "over after 20 ms");
    pulse();
    run(1);
    CHECK(sv.ext_resets == 2, "the next one: %lu", (unsigned long)sv.ext_resets);
    run(50);

    // Between the look at the latch and the look at the level.
    b.pulse_in_look = true;
    run(1);
    CHECK(!b.pulse_in_look && !sv_c64_running(&sv), "not lost");
    run(1);
    CHECK(sv.ext_resets == 3, "found by the next look: %lu", (unsigned long)sv.ext_resets);
    run(50);

    // A button that bounces for 15 ms at both ends is one reset.
    for (unsigned end = 0; end < 2; end++) {
        for (unsigned i = 0; i < 5; i++) {
            pulse();
            run(3);
        }
        b.ext_reset = !end;
        run(100);
    }
    CHECK(sv.ext_resets == 4 && sv_c64_running(&sv), "a bouncing button: %lu", (unsigned long)sv.ext_resets);
}

// Pulses around the supervisor's own release.
static void test_short_external_reset_at_release(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(100);
    // While Q1301 holds the line: nothing to see.
    sv_request_reset(&sv);
    run(100);
    pulse();
    CHECK(run_until(SV_RELEASE_CHECK, 1000), "release");
    // After the release, before `running`: part of the same reset. The C64
    // is not in `running` until the line has settled, so nothing is lost.
    pulse();
    run(10);
    CHECK(sv.state == SV_RELEASE_CHECK && !sv_c64_running(&sv), "settling: %s", sv_state_name(sv.state));
    pulse();
    run(15);
    CHECK(sv.state == SV_RELEASE_CHECK && sv.error == SV_ERR_NONE, "still: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 10) && sv.ext_resets == 0 && sv_c64_running(&sv), "one reset: %lu",
          (unsigned long)sv.ext_resets);
    // Low for 1 ms only, right at the release, and the contact bounces later.
    sv_request_reset(&sv);
    run(2);
    CHECK(run_until(SV_RELEASE_CHECK, 1000), "release");
    pulse();
    b.ext_reset = true;
    run(1);
    b.ext_reset = false;
    run(5);
    pulse();
    run(10);
    CHECK(sv.state == SV_RELEASE_CHECK, "settling: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 20) && sv.ext_resets == 0, "one reset: %lu", (unsigned long)sv.ext_resets);
    // The first moment of `running`: another reset.
    pulse();
    run(1);
    CHECK(sv.state == SV_RUNNING && sv.ext_resets == 1 && !sv_c64_running(&sv), "in `running`: %lu",
          (unsigned long)sv.ext_resets);
    run(100);

    // Held after the release, then let go with bounces: counted once.
    b.ext_reset = true;
    sv_request_reset(&sv);
    run(700);
    CHECK(sv_reset_held(&sv) && sv.ext_resets == 2, "held: %lu", (unsigned long)sv.ext_resets);
    b.ext_reset = false;
    for (unsigned i = 0; i < 5; i++) {
        run(3);
        pulse();
    }
    CHECK(sv_reset_held(&sv), "bouncing: %s", sv_state_name(sv.state));
    run(100);
    CHECK(sv_c64_running(&sv) && sv.ext_resets == 2 && sv.error == SV_ERR_NONE, "one reset: %lu",
          (unsigned long)sv.ext_resets);

    // A line that never settles, but is high at every look, is shown too.
    sv_request_reset(&sv);
    run(2);
    CHECK(run_until(SV_RELEASE_CHECK, 1000), "release");
    for (unsigned i = 0; i < 110; i++) {
        pulse();
        run(1);
    }
    CHECK(sv_reset_held(&sv) && sv.error == SV_ERR_RESET_STUCK && sv.ext_resets == 3, "unsteady: %s error %d",
          sv_state_name(sv.state), sv.error);
    run(30);
    CHECK(sv_c64_running(&sv) && sv.ext_resets == 3, "steady again: %s", sv_state_name(sv.state));
}

static void test_reset_line_faults(void) {
    board_reset();
    b.q1301_open = true;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv.error == SV_ERR_RESET_NOT_LOW, "Q1301 open: error %d", sv.error);
}

// ---- Something outside holds ~RESET after the release (#368) ----

// The board waits, on, with code 62 shown.
static void check_held(const char *when) {
    CHECK(sv.state == SV_RELEASE_CHECK && sv_reset_held(&sv) && sv.error == SV_ERR_RESET_STUCK,
          "%s: state %s error %d", when, sv_state_name(sv.state), sv.error);
    CHECK(b.out[SV_OUT_POWER_ON] && b.clocks_on && b.out[SV_OUT_PLA_ENABLE] && b.out[SV_OUT_RUN_U1401] &&
              b.out[SV_OUT_RUN_CIA1] && b.out[SV_OUT_RUN_CIA2] && !b.out[SV_OUT_RESET_HOLD],
          "%s: all on, Q1301 off", when);
    CHECK(sv_c64_on(&sv) && !sv_c64_running(&sv) && sv_flash_write_allowed(&sv), "%s: on, but not running", when);
}

static void check_let_go(const char *when) {
    const unsigned offs = b.power_downs;
    b.ext_reset = false;
    run(2);
    CHECK(sv.state == SV_RELEASE_CHECK && !sv_c64_running(&sv), "%s: settling: %s", when, sv_state_name(sv.state));
    run(20);  // reset_quiet_ms (#373)
    CHECK(sv.state == SV_RUNNING && sv_c64_running(&sv) && sv.error == SV_ERR_NONE && !sv_reset_held(&sv),
          "%s: let go: state %s error %d", when, sv_state_name(sv.state), sv.error);
    CHECK(!b.out[SV_OUT_LED_ERR] && b.out[SV_OUT_LED_RDY] && b.power_downs == offs, "%s: LEDs as normal", when);
}

static void start_held(void) {
    board_reset();
    b.ext_reset = true;
    start();
    CHECK(run_until(SV_RELEASE_CHECK, 3000), "state %s", sv_state_name(sv.state));
    run(20);
}

static void test_reset_held_at_start(void) {
    start_held();
    check_held("start-up");
    // Code 62 on the ERR LED: 6 and 2 flashes in 7 s. RDY goes on blinking.
    run(7000 - (b.now - sv.t_state) % 7000);
    unsigned flashes = 0, blinks = 0;
    for (unsigned i = 0; i < 7000; i++) {
        const bool err = b.out[SV_OUT_LED_ERR], rdy = b.out[SV_OUT_LED_RDY];
        run(1);
        flashes += b.out[SV_OUT_LED_ERR] && !err;
        blinks += b.out[SV_OUT_LED_RDY] && !rdy;
    }
    CHECK(flashes == 8 && blinks == 14, "ERR %u flashes, RDY %u", flashes, blinks);
    run(600000);  // no limit
    check_held("10 minutes");
    CHECK(b.held_logs == 1 && sv.ext_resets == 1 && b.power_ups == 1, "logged once: %u %lu", b.held_logs,
          (unsigned long)sv.ext_resets);
    check_let_go("start-up");

    // Let go within the 10 ms of the release check: nothing to report.
    board_reset();
    b.ext_reset = true;
    start();
    CHECK(run_until(SV_RELEASE_CHECK, 3000), "state %s", sv_state_name(sv.state));
    run(8);
    check_let_go("8 ms");
    CHECK(b.held_logs == 0 && sv.ext_resets == 0, "not reported");
}

static void test_reset_held_after_soft_reset(void) {
    // A button on the user port, held for longer than the soft reset.
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(100);
    b.ext_reset = true;
    run(100);
    CHECK(sv.state == SV_RUNNING && sv.ext_resets == 1, "an external reset");
    sv_request_reset(&sv);
    run(600);
    check_held("soft reset");
    CHECK(b.held_logs == 1 && sv.ext_resets == 1, "the same external reset: %lu", (unsigned long)sv.ext_resets);
    run(5000);
    // `reset` again: a full pulse of its own. The source lets go in the
    // middle of it, and the C64 still sees all 500 ms.
    sv_request_reset(&sv);
    run(2);
    CHECK(sv.state == SV_SOFT_RESET && sv.error == SV_ERR_NONE && b.out[SV_OUT_RESET_HOLD], "`reset` while held: %s",
          sv_state_name(sv.state));
    run(200);
    b.ext_reset = false;
    uint32_t low = 202;
    while (!sv_hw_get(SV_IN_RESET_LINE) && low < 2000) {
        run(1);
        low++;
    }
    CHECK(low >= 500 && low <= 510, "~RESET low for %lu ms after `reset`", (unsigned long)low);
    CHECK(run_until(SV_RUNNING, 10) && sv.soft_resets == 2, "running");

    // The button while held: the hotkey's press, then a cold reset.
    b.ext_reset = true;
    sv_request_reset(&sv);
    run(600);
    check_held("held again");
    b.button = true;
    run(2500);
    CHECK(sv.state == SV_SOFT_RESET && sv_button_held(&sv) && !sv.cold, "the button: %s", sv_state_name(sv.state));
    b.button = false;
    run(100);
    check_held("after the button");
    CHECK(b.clear_starts == 0, "no cold reset");
    b.clear_pending = 30;
    b.button = true;
    run(5100);
    b.button = false;
    run(100);
    check_held("after 5 s");
    CHECK(b.clear_starts == 1 && b.clear_reset_low && sv.cold_resets == 1 && !sv.cold, "a cold reset, with ~RESET low");
    sv_request_cold_reset(&sv);
    run(700);
    check_held("after `cold`");
    CHECK(b.clear_starts == 2 && b.clear_reset_low, "`cold`");
    check_let_go("after the resets");
    run(1000);
    CHECK(sv.state == SV_RUNNING && b.power_ups == 1, "and it stays: %s", sv_state_name(sv.state));
}

static void test_reset_held_and_rails(void) {
    // A rail that fails while waiting: off as always. By itself again only
    // after 10 s, as while running.
    for (unsigned i = 0; i < 3; i++) {
        for (unsigned longer = 0; longer < 2; longer++) {
            start_held();
            run(longer ? 11000 : 2000);
            check_held("before the fault");
            b.rail_lost[i] = true;
            run(3);
            CHECK(sv.state == SV_FAULT && sv.error == (sv_error_t)(SV_ERR_PGOOD + i), "rail %u: %s %d", i,
                  sv_state_name(sv.state), sv.error);
            safe_off("rail lost while held");
            b.rail_lost[i] = false;
            run(5000);
            if (longer) {
                CHECK(sv.dip_restarts == 1, "a dip");
                check_held("started again");
            } else {
                CHECK(sv.state == SV_FAULT, "stays off: %s", sv_state_name(sv.state));
            }
        }
    }
}

static void test_reset_held_and_commands(void) {
    start_held();
    sv_request_restart(&sv);
    run(2);
    safe_off("restart while held");
    CHECK(sv.error == SV_ERR_NONE, "error %d", sv.error);
    run(3000);
    check_held("restarted");
    sv_request_off(&sv);
    run(2);
    safe_off("off while held");
    CHECK(sv.state == SV_OFF && sv.error == SV_ERR_NONE, "off: %s %d", sv_state_name(sv.state), sv.error);
    // `bringup hold on` acts at the next start-up.
    start_held();
    sv.cfg.hold = true;
    run(1000);
    check_held("hold on");
    sv_request_restart(&sv);
    run(2);
    CHECK(run_until(SV_HELD, 3000) && sv.error == SV_ERR_NONE && b.out[SV_OUT_RESET_HOLD], "held by the supervisor: %s",
          sv_state_name(sv.state));
    // The repeat mode goes on, with the rails cut after its time.
    board_reset();
    b.ext_reset = true;
    start();
    sv.cfg.repeat_off_ms = 200;
    sv.cfg.repeat_on_ms = 1000;
    CHECK(run_until(SV_REPEAT_OFF, 3000) && sv.error == SV_ERR_NONE, "cut: %s %d", sv_state_name(sv.state), sv.error);
    safe_off("repeat mode");
    run(5000);
    CHECK(sv.cfg.repeat_on_ms && b.power_ups >= 4 && b.held_logs >= 3, "repeats: %u", b.power_ups);
    CHECK(b.t_power_down[1] - b.t_power_up[1] <= 1002, "on for %lu ms",
          (unsigned long)(b.t_power_down[1] - b.t_power_up[1]));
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

// The input fails for a moment (#111), and the supervisor starts again, at every
// millisecond of a start-up and of the run after it, with the rails partly up:
// each falls when it likes. The clock synthesizer keeps its supply and its
// outputs. The new start-up may switch on only from rails that were all off for
// 100 ms, with the synthesizer and U301 set up again.
static void test_reset_with_rails_partly_up(void) {
    static const struct {
        uint32_t stays[3];
        unsigned noise;
        bool stuck;
    } falls[] = {{{0, 0, 0}, 0, false},     {{300, 0, 0}, 0, false}, {{0, 300, 0}, 0, false}, {{0, 0, 300}, 0, false},
                 {{700, 20, 350}, 0, false}, {{30, 60, 90}, 200, false}, {{0, 0, 1500}, 0, true}};
    unsigned bad = 0, on = 0;
    for (unsigned k = 0; k < sizeof(falls) / sizeof(falls[0]); k++) {
        for (uint32_t at = 1; at < 900; at++) {
            board_reset();
            start();
            run(at);
            // The supervisor is in reset: no pin is driven. U1305 holds it for 130 ms at least.
            const bool was_on = b.out[SV_OUT_POWER_ON];
            on += was_on;
            memcpy(b.rail_stays, falls[k].stays, sizeof(b.rail_stays));
            b.rail_noise = falls[k].noise;
            for (unsigned i = 0; i < SV_OUT_COUNT; i++) {
                b.out[i] = false;
            }
            if (was_on) {
                b.t_power_change = b.now;
            }
            b.cdone = false;
            b.now += 130;
            b.first_high[SV_OUT_POWER_ON] = NEVER;
            b.clock_calls = 0;
            b.t_u301 = NEVER;
            start();
            uint32_t t_rail = b.now;  // one last read on
            bool clocks = false;
            while (b.first_high[SV_OUT_POWER_ON] == NEVER && sv.state != SV_FAULT && b.now < 10000) {
                if (rail(0) || rail(1) || rail(2)) {
                    t_rail = b.now;
                }
                step_ms();
                clocks |= b.clocks_on;
            }
            if (was_on && falls[k].stuck) {
                bad += sv.state != SV_FAULT || sv.error != SV_ERR_RAILS_STUCK_ON || b.out[SV_OUT_POWER_ON];
                continue;
            }
            const bool order = b.first_high[SV_OUT_POWER_ON] != NEVER && b.first_high[SV_OUT_POWER_ON] - t_rail >= 100 &&
                               b.clock_calls == 1 && b.t_u301 != NEVER && !clocks;
            if ((!order || !run_until(SV_RUNNING, 3000)) && bad++ < 5) {
                printf("    rails %u, reset after %lu ms: %s error %d, on %lu ms after the last rail was\n", k,
                       (unsigned long)at, sv_state_name(sv.state), sv.error,
                       (unsigned long)(b.first_high[SV_OUT_POWER_ON] - t_rail));
            }
        }
    }
    CHECK(bad == 0, "%u start-ups went wrong", bad);
    CHECK(on > 1000, "the rails were on in %u of them", on);
}

// The same, but the supervisor lives on, and one rail drops for 2 ms: after
// each, everything is off with that rail's code, or the C64 runs.
static void test_dip_at_every_step(void) {
    unsigned faults = 0, runs = 0;
    for (unsigned r = 0; r < 3; r++) {
        for (uint32_t at = 1; at < 900; at++) {
            board_reset();
            start();
            run(at);
            b.rail_lost[r] = true;
            run(2);
            b.rail_lost[r] = false;
            run(1);  // the step that finds what the rail watch has done
            (void)run_until(SV_RUNNING, 3000);
            if (sv.state == SV_RUNNING) {
                runs++;
                CHECK(rail(0) && rail(1) && rail(2) && b.clocks_on && b.out[SV_OUT_PLA_ENABLE], "%lu: runs half",
                      (unsigned long)at);
            } else {
                faults++;
                CHECK(sv.state == SV_FAULT && sv.error == (sv_error_t)(SV_ERR_PGOOD + r), "%lu: %s error %d",
                      (unsigned long)at, sv_state_name(sv.state), sv.error);
                safe_off("dip in the start-up");
            }
        }
    }
    CHECK(faults > 1000 && runs > 100, "%u faults, %u runs", faults, runs);
}

// ---- Bring-up options (#256) ----

static void test_bringup_defaults(void) {
    sv_config_t c;
    sv_default_config(&c);
    CHECK(!sv_bringup_active(&c), "no bring-up option on by default");
    CHECK(c.run_mask == SV_RUN_ALL && !c.skip_phi0 && !c.skip_phi2 && !c.hold && c.repeat_on_ms == 0,
          "defaults: all RUN lines, both checks, no hold, no repeat");
    c.stubs = true;
    CHECK(sv_bringup_active(&c), "stubs count as an option");
    c.stubs = false;
    c.hold = true;
    CHECK(sv_bringup_active(&c), "hold counts as an option");
    // The normal start with the defaults asks the hooks for all three.
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    CHECK(b.ready_run == SV_RUN_ALL && b.version_run == SV_RUN_ALL && b.rom_calls == 1,
          "hooks asked for all controllers: %u %u, ROM %u", b.ready_run, b.version_run, b.rom_calls);
}

static void test_bringup_skip_checks(void) {
    // No VIC-II: no PHI0 and so no PHI2. With both checks skipped the
    // start-up goes on with the rails and clocks on.
    board_reset();
    b.vic = false;
    start();
    sv.cfg.skip_phi0 = sv.cfg.skip_phi2 = true;
    CHECK(run_until(SV_RUNNING, 3000), "no VIC-II, both skipped: %s error %d", sv_state_name(sv.state), sv.error);
    CHECK(sv.phi0_count == 0 && sv.phi2_count == 0, "counted anyway: %lu %lu", (unsigned long)sv.phi0_count,
          (unsigned long)sv.phi2_count);
    // Only PHI0 skipped: the 6510 check still runs and finds no PHI2.
    board_reset();
    b.vic = false;
    start();
    sv.cfg.skip_phi0 = true;
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_NO_PHI2, "no VIC-II, PHI0 skipped: error %d", sv.error);
    safe_off("PHI0 skipped, no PHI2");
    // PHI0 skipped with a VIC-II: PHI2 is checked against the standard.
    board_reset();
    start();
    sv.cfg.skip_phi0 = true;
    CHECK(run_until(SV_RUNNING, 3000), "PHI0 skipped, VIC-II fitted: %s", sv_state_name(sv.state));
    board_reset();
    b.phi0_ppm = 20000;  // 2 %: the wrong crystal, PHI2 follows it
    start();
    sv.cfg.skip_phi0 = true;
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_NO_PHI2,
          "PHI0 skipped, PHI2 2 %% off the standard: error %d", sv.error);
    // No 6510: the PHI2 check skipped, the PHI0 check still runs.
    board_reset();
    b.cpu = false;
    start();
    sv.cfg.skip_phi2 = true;
    CHECK(run_until(SV_RUNNING, 3000), "no 6510, PHI2 skipped: %s error %d", sv_state_name(sv.state), sv.error);
    board_reset();
    b.cpu = false;
    b.vic = false;
    start();
    sv.cfg.skip_phi2 = true;
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_NO_PHI0, "PHI2 skipped, no VIC-II: error %d", sv.error);
}

static void test_bringup_run_mask(void) {
    board_reset();
    start();
    sv.cfg.run_mask = SV_RUN_U1401;
    CHECK(run_until(SV_RUNNING, 3000), "U1401 only: %s", sv_state_name(sv.state));
    CHECK(b.out[SV_OUT_RUN_U1401] && b.first_high[SV_OUT_RUN_CIA1] == NEVER && b.first_high[SV_OUT_RUN_CIA2] == NEVER,
          "RUN only for U1401");
    CHECK(b.first_high[SV_OUT_RUN_U1401] > b.first_high[SV_OUT_POWER_ON], "and after the rails");
    CHECK(b.ready_run == SV_RUN_U1401 && b.version_run == SV_RUN_U1401 && b.rom_calls == 1,
          "hooks asked for U1401 only: %u %u, ROM %u", b.ready_run, b.version_run, b.rom_calls);
    board_reset();
    start();
    sv.cfg.run_mask = SV_RUN_CIA1 | SV_RUN_CIA2;
    CHECK(run_until(SV_RUNNING, 3000), "the CIA controllers only: %s", sv_state_name(sv.state));
    CHECK(b.first_high[SV_OUT_RUN_U1401] == NEVER && b.out[SV_OUT_RUN_CIA1] && b.out[SV_OUT_RUN_CIA2],
          "RUN for CIA 1 and CIA 2");
    CHECK(b.rom_calls == 0, "no ROM check without U1401: %u", b.rom_calls);
    board_reset();
    start();
    sv.cfg.run_mask = 0;
    CHECK(run_until(SV_RUNNING, 3000), "no controller: %s", sv_state_name(sv.state));
    CHECK(b.first_high[SV_OUT_RUN_U1401] == NEVER && b.first_high[SV_OUT_RUN_CIA1] == NEVER &&
              b.first_high[SV_OUT_RUN_CIA2] == NEVER,
          "no RUN line");
    sv_request_restart(&sv);
    run(1);
    safe_off("restart with no controller");
}

static void test_bringup_stubs(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000) && !b.rom_stubs, "stubs are refused by default");
    board_reset();
    start();
    sv.cfg.stubs = true;
    CHECK(run_until(SV_RUNNING, 3000) && b.rom_stubs, "the option reaches the ROM check");
}

// The one-time start for writing the ROM images (#52).
static void test_service_start(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "runs");
    const unsigned roms = b.rom_calls;
    sv_request_service(&sv);
    run(1);
    safe_off("service start");
    b.first_high[SV_OUT_RUN_CIA1] = b.first_high[SV_OUT_RUN_CIA2] = b.first_high[SV_OUT_PLA_ENABLE] = NEVER;
    CHECK(sv.service && run_until(SV_HELD, 3000), "ends in held: %s", sv_state_name(sv.state));
    run(500);
    CHECK(sv.state == SV_HELD && b.out[SV_OUT_RESET_HOLD] && b.out[SV_OUT_POWER_ON] && b.out[SV_OUT_RUN_U1401],
          "U1401 runs, ~RESET low");
    CHECK(b.first_high[SV_OUT_RUN_CIA1] == NEVER && b.first_high[SV_OUT_RUN_CIA2] == NEVER &&
              b.first_high[SV_OUT_PLA_ENABLE] == NEVER && !b.clocks_on,
          "nothing else runs");
    CHECK(b.ready_run == SV_RUN_U1401 && b.version_run == SV_RUN_U1401 && b.rom_calls == roms,
          "U1401 asked, but not for its ROM images");
    sv_request_restart(&sv);
    run(1);
    CHECK(!sv.service && run_until(SV_RUNNING, 3000) && b.rom_calls == roms + 1, "then a normal start");
    CHECK(b.out[SV_OUT_RUN_CIA1] && b.out[SV_OUT_RUN_CIA2], "with all controllers");
    // The last request counts.
    sv_request_service(&sv);
    sv_request_restart(&sv);
    run(1);
    CHECK(!sv.service, "a restart replaces it");
    // From a fault, and whatever run_mask says; a fault ends it.
    CHECK(run_until(SV_RUNNING, 3000), "runs");
    sv.cfg.run_mask = SV_RUN_CIA1;
    sv_request_service(&sv);
    CHECK(run_until(SV_POWER_UP, 3000), "on its way");
    b.rail_up_ms = NEVER;
    b.t_power_change = b.now;
    CHECK(run_until(SV_FAULT, 3000) && !sv.service, "a fault ends it: %s", sv_state_name(sv.state));
    b.rail_up_ms = 5;
    sv_request_service(&sv);
    CHECK(run_until(SV_POWER_UP, 3000) && sv.service && run_until(SV_HELD, 3000) && b.out[SV_OUT_RUN_U1401],
          "from a fault");
}

// The one-time start for writing a controller's firmware (#343).
static void test_program_start(void) {
    static const struct {
        uint8_t run;
        sv_out_t out;
    } units[3] = {{SV_RUN_U1401, SV_OUT_RUN_U1401}, {SV_RUN_CIA1, SV_OUT_RUN_CIA1}, {SV_RUN_CIA2, SV_OUT_RUN_CIA2}};
    for (unsigned i = 0; i < 3; i++) {
        board_reset();
        start();
        CHECK(run_until(SV_RUNNING, 3000), "runs");
        const unsigned roms = b.rom_calls;
        b.ready_run = b.version_run = 0;
        sv_request_program(&sv, units[i].run);
        run(1);
        safe_off("program start");
        for (unsigned k = 0; k < SV_OUT_COUNT; k++) {
            b.first_high[k] = NEVER;
        }
        CHECK(sv.program == units[i].run && run_until(SV_HELD, 3000), "ends in held: %s", sv_state_name(sv.state));
        run(500);
        CHECK(sv.state == SV_HELD && b.out[SV_OUT_RESET_HOLD] && b.out[SV_OUT_POWER_ON] && b.out[units[i].out],
              "it runs, ~RESET low");
        for (unsigned k = 0; k < 3; k++) {
            CHECK(k == i || b.first_high[units[k].out] == NEVER, "controller %u stays in reset", k);
        }
        CHECK(b.first_high[SV_OUT_PLA_ENABLE] == NEVER && !b.clocks_on, "nothing else runs");
        CHECK(b.ready_run == 0 && b.version_run == 0 && b.rom_calls == roms, "and nothing is asked");
        sv_request_restart(&sv);
        run(1);
        CHECK(!sv.program && !sv.service && run_until(SV_RUNNING, 3000) && b.ready_run == SV_RUN_ALL,
              "then a normal start");
    }
    // The last request counts.
    sv_request_program(&sv, SV_RUN_CIA1);
    sv_request_service(&sv);
    run(1);
    CHECK(!sv.program && sv.service && run_until(SV_HELD, 3000) && b.ready_run == SV_RUN_U1401, "a service start");
    sv_request_program(&sv, SV_RUN_CIA1);
    sv_request_restart(&sv);
    run(1);
    CHECK(!sv.program && !sv.service, "a restart replaces it");
    sv_request_program(&sv, SV_RUN_CIA1);
    CHECK(run_until(SV_HELD, 3000) && sv.program, "again");
    sv_request_off(&sv);
    run(1);
    CHECK(sv.state == SV_OFF && !sv.program, "off ends it");
    // A rail that fails ends it, with that controller off.
    sv_request_program(&sv, SV_RUN_CIA1);
    CHECK(run_until(SV_POWER_UP, 3000), "on its way");
    b.rail_up_ms = NEVER;
    b.t_power_change = b.now;
    CHECK(run_until(SV_FAULT, 3000) && !sv.program && !sv.service && !b.out[SV_OUT_RUN_CIA1], "a fault ends it");
    b.rail_up_ms = 5;
}

static void test_bringup_hold(void) {
    board_reset();
    start();
    sv.cfg.hold = true;
    CHECK(run_until(SV_HELD, 3000), "held on request: %s", sv_state_name(sv.state));
    run(2000);
    CHECK(sv.state == SV_HELD, "stays held: %s", sv_state_name(sv.state));
    CHECK(b.out[SV_OUT_POWER_ON] && b.clocks_on && b.out[SV_OUT_RESET_HOLD], "rails and clocks on, ~RESET held");
    CHECK(b.out[SV_OUT_PLA_ENABLE], "PLA_ENABLE high: U301 is loaded");
    CHECK(sv_flash_write_allowed(&sv), "settings can be saved while held");
    sv.cfg.hold = false;
    sv_request_restart(&sv);
    CHECK(run_until(SV_RUNNING, 3000), "without hold after a restart: %s", sv_state_name(sv.state));
}

static void test_bringup_repeat(void) {
    board_reset();
    start();
    sv.cfg.repeat_on_ms = 700;
    sv.cfg.repeat_off_ms = 300;
    run(6000);
    CHECK(b.power_ups >= 4, "repeats: %u power-ups in 6 s, n=%lu", b.power_ups, (unsigned long)sv.repeats);
    CHECK(sv.repeats == b.power_ups, "counted: %lu", (unsigned long)sv.repeats);
    CHECK(b.trigger_ok, "GPIO32 rises just before each POWER_ON");
    unsigned bad_on = 0, bad_off = 0;
    for (unsigned i = 0; i + 1 < b.power_ups && i < 15; i++) {
        if (b.t_power_down[i] - b.t_power_up[i] != 700) {
            bad_on++;
        }
        // Off for 300 ms, then rails-down (the rails read off by then, and
        // 100 ms more), the clock and U301 steps: at least 400 ms.
        if (b.t_power_up[i + 1] - b.t_power_down[i] < 400) {
            bad_off++;
        }
    }
    CHECK(bad_on == 0, "each power-up lasts 700 ms: %u wrong, the first %lu", bad_on,
          (unsigned long)(b.t_power_down[0] - b.t_power_up[0]));
    CHECK(bad_off == 0, "and the rails are off at least 400 ms in between: %u wrong, the first %lu", bad_off,
          (unsigned long)(b.t_power_up[1] - b.t_power_down[0]));
    CHECK(b.out[SV_OUT_HEARTBEAT] == b.out[SV_OUT_POWER_ON], "GPIO32 follows POWER_ON");
    // The reset button during the off time ends the repeat mode; the next
    // start-up is a normal one.
    CHECK(run_until(SV_REPEAT_OFF, 2000), "state %s", sv_state_name(sv.state));
    b.button = true;
    run(30);
    b.button = false;
    CHECK(sv.cfg.repeat_on_ms == 0, "repeat mode ended by the button");
    CHECK(run_until(SV_RUNNING, 3000), "a normal start: %s", sv_state_name(sv.state));
    const unsigned n = b.power_ups;
    run(3000);
    CHECK(sv.state == SV_RUNNING && b.power_ups == n, "and it stays on: %s", sv_state_name(sv.state));
    // A fault ends the repeat as well: everything off, the code on ERR.
    board_reset();
    b.vic = false;
    start();
    sv.cfg.repeat_on_ms = 700;
    sv.cfg.repeat_off_ms = 300;
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_NO_PHI0, "no VIC-II in repeat mode: error %d", sv.error);
    run(3000);
    CHECK(sv.state == SV_FAULT && b.power_ups == 1, "stays in fault: %s, %u power-ups", sv_state_name(sv.state),
          b.power_ups);
    safe_off("repeat mode fault");
    CHECK(sv.cfg.repeat_on_ms == 0, "the fault ended the repeat mode: %lu", (unsigned long)sv.cfg.repeat_on_ms);
    {
        // The heartbeat blinks again while the fault shows (README, LEDs).
        const unsigned h = b.toggles[SV_OUT_HEARTBEAT];
        run(3000);
        CHECK(b.toggles[SV_OUT_HEARTBEAT] - h >= 5, "heartbeat in fault: %u toggles in 3 s",
              b.toggles[SV_OUT_HEARTBEAT] - h);
    }
    // Recovered with the reset button, the board stays on (review of #263).
    b.vic = true;
    b.button = true;
    run(30);
    b.button = false;
    CHECK(run_until(SV_RUNNING, 3000), "a normal start after the fault: %s", sv_state_name(sv.state));
    {
        const unsigned n = b.power_ups;
        run(4000);
        CHECK(sv.state == SV_RUNNING && b.power_ups == n, "and it stays on: %s, %u more power-ups",
              sv_state_name(sv.state), b.power_ups - n);
    }
    // A short on time (20 ms) cuts the start-up before PLA_ENABLE and the
    // release of ~RESET, for the rail ramps alone.
    board_reset();
    start();
    sv.cfg.repeat_on_ms = 20;
    sv.cfg.repeat_off_ms = 200;
    run(3000);
    CHECK(b.power_ups >= 3 && b.first_high[SV_OUT_PLA_ENABLE] == NEVER && b.out[SV_OUT_RESET_HOLD] &&
              b.toggles[SV_OUT_RESET_HOLD] == 1,
          "20 ms on: %u power-ups, never PLA_ENABLE high or ~RESET released (%u, %u)", b.power_ups,
          b.first_high[SV_OUT_PLA_ENABLE] == NEVER, b.toggles[SV_OUT_RESET_HOLD]);
    CHECK(b.trigger_ok, "the trigger before each POWER_ON");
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
    CHECK(b.first_high[SV_OUT_RUN_CIA1] > b.first_high[SV_OUT_POWER_ON], "the controllers ran with the rails on");
    safe_off("controllers");
    board_reset();
    b.rom_result = SV_FAIL;
    start();
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_ROM_KERNAL, "ROM: error %d", sv.error);
    board_reset();
    b.rom_result = SV_FAIL;
    b.rom_which = 0;
    start();
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_U1401_READY, "no answer to the ROM check: error %d", sv.error);
    board_reset();
    b.version_result = SV_FAIL;
    start();
    b.rom_result = SV_FAIL;
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_CIA2_VERSION, "version: error %d", sv.error);
    CHECK(b.rom_calls == 0, "the ROM check came before the version check");
}

// Each start-up asks for the standard before it programs the clocks, and uses
// it for them, the PHI0 check and the CIA controllers (#156).
static void test_standard_from_card(void) {
    board_reset();
    b.card_standard = 1;
    b.phi0_hz = 1022727;
    start();  // the configuration says PAL
    CHECK(run_until(SV_RUNNING, 3000), "NTSC card: %s, error %d", sv_state_name(sv.state), sv.error);
    CHECK(b.standard_calls == 1 && !b.standard_late && b.programmed == 1 && b.settings_standard == 1,
          "asked %u times, clocks %d, CIAs %d", b.standard_calls, b.programmed, b.settings_standard);
    sv_request_reset(&sv);
    run(2);
    CHECK(run_until(SV_RUNNING, 1000) && b.standard_calls == 1, "a soft reset keeps the clocks");
    // Another card, then `restart`.
    b.card_standard = 0;
    b.phi0_hz = 985249;
    b.clock_calls = 0;
    sv_request_restart(&sv);
    run(2);
    CHECK(run_until(SV_RUNNING, 4000) && b.standard_calls == 2 && !b.standard_late && b.programmed == 0 &&
              b.settings_standard == 0, "PAL card: %s, clocks %d", sv_state_name(sv.state), b.programmed);
    // PHI0 is checked against the card's standard.
    board_reset();
    b.card_standard = 1;
    start();
    CHECK(run_until(SV_FAULT, 3000) && sv.error == SV_ERR_PHI0_FREQ, "PAL's PHI0 with an NTSC card: error %d", sv.error);
}

// `usb on` (#96): off from any state, and off it stays until a start is asked
// for and the SD card is back.
static void test_off(void) {
    static const uint32_t after[] = {0, 50, 130, 400, 700, 2000};
    for (unsigned i = 0; i < sizeof(after) / sizeof(after[0]); i++) {
        board_reset();
        start();
        run(after[i]);
        const char *const from = sv_state_name(sv.state);
        sv_request_off(&sv);
        run(2);
        CHECK(sv.state == SV_OFF, "from %s: %s", from, sv_state_name(sv.state));
        safe_off("off");
        run(5000);
        CHECK(sv.state == SV_OFF && !b.out[SV_OUT_POWER_ON] && !b.out[SV_OUT_LED_ERR], "stays off");
        CHECK(sv_flash_write_allowed(&sv), "settings can be written");
        sv_request_reset(&sv);
        sv_request_cold_reset(&sv);
        run(100);
        CHECK(sv.state == SV_OFF, "a reset does not start it");
        sv_request_restart(&sv);
        CHECK(run_until(SV_RUNNING, 4000), "restart: %s", sv_state_name(sv.state));
    }
    // A PC has the card: button and restart wait for it.
    for (unsigned button = 0; button < 2; button++) {
        sv_request_off(&sv);
        run(2);
        sv_keep_off(&sv, true);
        run(1000);
        CHECK(!sv_start_waiting(&sv), "nothing asked yet");
        if (button) {
            b.button = true;
            run(100);
            b.button = false;
        } else {
            sv_request_restart(&sv);
        }
        run(3000);
        CHECK(sv.state == SV_OFF && sv_start_waiting(&sv) && !b.out[SV_OUT_POWER_ON], "waits: %s", sv_state_name(sv.state));
        sv_keep_off(&sv, false);
        CHECK(run_until(SV_RUNNING, 4000) && !sv_start_waiting(&sv), "then it starts: %s", sv_state_name(sv.state));
        run(500);
        CHECK(sv.state == SV_RUNNING, "once");
    }
    // `usb on` again takes a waiting start back; a fault and the repeat mode end.
    sv_request_off(&sv);
    run(2);
    sv_keep_off(&sv, true);
    sv_request_restart(&sv);
    run(10);
    sv_request_off(&sv);
    run(2);
    sv_keep_off(&sv, false);
    run(1000);
    CHECK(sv.state == SV_OFF, "the start was taken back: %s", sv_state_name(sv.state));
    board_reset();
    b.rail_dead[1] = true;
    start();
    CHECK(run_until(SV_FAULT, 3000), "fault");
    sv_request_off(&sv);
    run(2);
    CHECK(sv.state == SV_OFF && sv.error == SV_ERR_NONE, "from a fault: %s", sv_state_name(sv.state));
    board_reset();
    start();
    sv.cfg.repeat_off_ms = 100;
    sv.cfg.repeat_on_ms = 200;
    run(3000);
    sv_request_off(&sv);
    const unsigned ups = b.power_ups;
    run(3000);
    CHECK(sv.state == SV_OFF && b.power_ups == ups, "repeat mode: %s", sv_state_name(sv.state));
}

// The CIA controllers get the video standard in every start-up, also after a
// restart, while ~RESET is low (#293). A soft reset leaves them alone.
static void test_controller_settings(void) {
    for (int standard = 0; standard < 2; standard++) {
        board_reset();
        b.ready_pending = 100;
        b.phi0_hz = standard ? 1022727 : 985249;
        start();
        sv.cfg.standard = standard;
        sv.cfg.phi0_hz = b.phi0_hz;
        CHECK(run_until(SV_RUNNING, 3000), "standard %d: %s", standard, sv_state_name(sv.state));
        CHECK(b.settings_calls == 1 && b.settings_standard == standard && b.settings_run == SV_RUN_ALL && !b.settings_early,
              "standard %d: %u calls, told %d, RUN 0x%02x", standard, b.settings_calls, b.settings_standard, b.settings_run);
        sv_request_reset(&sv);
        run(2);
        CHECK(run_until(SV_RUNNING, 1000) && b.settings_calls == 1, "a soft reset does not restart them");
        // The other standard from the next start-up on.
        sv.cfg.standard = !standard;
        sv.cfg.phi0_hz = b.phi0_hz = standard ? 985249 : 1022727;
        b.ready_pending = 100;
        sv_request_restart(&sv);
        run(2);
        CHECK(run_until(SV_RUNNING, 4000) && b.settings_calls == 2 && b.settings_standard == !standard && !b.settings_early,
              "restart: %u calls, told %d", b.settings_calls, b.settings_standard);
    }
    // Wrong firmware: it may not know the register.
    board_reset();
    b.version_result = SV_FAIL;
    start();
    CHECK(run_until(SV_FAULT, 3000) && b.settings_calls == 0, "told a controller with the wrong firmware");
}

// The clocks start only once the controllers are ready. However late that is,
// ~RESET stays low long enough for them to see the clocks and drive the bus,
// in every start-up. The soft reset leaves the clocks on.
static void test_late_controllers(void) {
    for (unsigned ms = 0; ms < 2000; ms += ms >= 300 && ms < 560 ? 1 : 50) {
        board_reset();
        b.count_ms = ms % 2 ? 10 : 0;
        b.ready_pending = ms;
        start();
        CHECK(run_until(SV_RUNNING, 4000), "ready after %u ms: %s", ms, sv_state_name(sv.state));
        const uint32_t power = b.last_low[SV_OUT_RESET_HOLD] - b.first_high[SV_OUT_POWER_ON];
        const uint32_t clocks = b.last_low[SV_OUT_RESET_HOLD] - b.t_clocks_on;
        CHECK(power >= 500 && clocks >= CLOCKS_BEFORE_RELEASE_MS,
              "ready after %u ms: ~RESET released %lu ms after POWER_ON, %lu ms after the clocks", ms,
              (unsigned long)power, (unsigned long)clocks);
        CHECK(power <= 510 || clocks <= CLOCKS_BEFORE_RELEASE_MS + 40, "and not much later: %lu, %lu ms",
              (unsigned long)power, (unsigned long)clocks);
    }
    // A soft reset: the clocks go on, so the gates stay open.
    const uint32_t t_clocks = b.t_clocks_on;
    sv_request_reset(&sv);
    run(2);
    CHECK(sv.state == SV_SOFT_RESET && b.clocks_on, "soft reset: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 1000) && b.t_clocks_on == t_clocks, "the clocks never stopped");
    // A cold reset too.
    b.clear_pending = 30;
    sv_request_cold_reset(&sv);
    run(2);
    CHECK(sv.state == SV_SOFT_RESET && sv.cold && b.clocks_on, "cold reset: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 1000) && b.t_clocks_on == t_clocks, "the clocks never stopped");
    // A restart, also out of a soft reset: the clocks stop and start again.
    for (unsigned i = 0; i < 2; i++) {
        if (i) {
            sv_request_reset(&sv);
            run(100);
        }
        b.ready_pending = 1500;
        const uint32_t before = b.t_clocks_on;
        sv_request_restart(&sv);
        run(2);
        CHECK(!b.clocks_on && b.out[SV_OUT_RESET_HOLD], "restart: clocks off, ~RESET low");
        CHECK(run_until(SV_RUNNING, 4000) && b.t_clocks_on > before, "restarted: %s", sv_state_name(sv.state));
    }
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

// Presses the button for `ms`, then releases it.
static void press(uint32_t ms) {
    b.button = true;
    run(ms);
    b.button = false;
}

// How long ~RESET reads low from now on, until it is released (or `max`).
static uint32_t reset_low_for(uint32_t max) {
    uint32_t n = 0;
    while (n < max && !sv_hw_get(SV_IN_RESET_LINE)) {
        sv_step(&sv);
        b.now++;
        n++;
    }
    return n;
}

static void test_reset_button_held(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    // Held 4.9 s: ~RESET low as long, and not a cold reset.
    b.button = true;
    run(4900);
    CHECK(sv.state == SV_SOFT_RESET && !sv_hw_get(SV_IN_RESET_LINE), "held: %s", sv_state_name(sv.state));
    b.button = false;
    CHECK(run_until(SV_RUNNING, 1000), "released: %s", sv_state_name(sv.state));
    CHECK(sv.cold_resets == 0 && b.clear_starts == 0, "not cold: %lu", (unsigned long)sv.cold_resets);
}

static void test_cold_reset_button(void) {
    board_reset();
    b.clear_pending = 30;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    const unsigned toggles = b.toggles[SV_OUT_LED_RDY];
    b.button = true;
    run(5500);
    CHECK(sv.cold && b.clear_starts == 1, "cold after 5 s: %d %u", sv.cold, b.clear_starts);
    CHECK(b.toggles[SV_OUT_LED_RDY] - toggles >= 4, "RDY blinks at 5 Hz once armed: %u toggles",
          b.toggles[SV_OUT_LED_RDY] - toggles);
    CHECK(!sv_hw_get(SV_IN_RESET_LINE), "~RESET still low while held");
    b.button = false;
    CHECK(run_until(SV_RUNNING, 1000), "released: %s", sv_state_name(sv.state));
    CHECK(b.clear_reset_low, "the RAM was cleared with ~RESET low");
    CHECK(b.clear_polls == 30, "polled until done: %u", b.clear_polls);
    CHECK(sv.cold_resets == 1 && sv.soft_resets == 1, "one cold reset: %lu %lu", (unsigned long)sv.cold_resets,
          (unsigned long)sv.soft_resets);
    CHECK(b.out[SV_OUT_LED_RDY], "RDY on again");
}

// The button is let go in the middle of the clear, and the clear takes
// longer than the soft reset's pulse: ~RESET waits for it.
static void test_reset_waits_for_clear(void) {
    for (unsigned pending = 1; pending < 500; pending += 83) {
        board_reset();
        start();
        CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
        b.clear_pending = pending;
        b.button = true;
        for (unsigned ms = 0; b.clear_starts == 0 && ms < 6000; ms++) {
            run(1);
        }
        CHECK(b.clear_starts == 1, "cold");
        b.button = false;
        while (b.clear_pending) {
            CHECK(!sv_hw_get(SV_IN_RESET_LINE) && sv.state == SV_SOFT_RESET, "%u polls to go: ~RESET went high",
                  b.clear_pending);
            if (sv.state != SV_SOFT_RESET) {
                break;
            }
            run(1);
        }
        CHECK(run_until(SV_RUNNING, 1000) && b.clear_reset_low, "released: %s", sv_state_name(sv.state));
    }
    // Given up: ~RESET was low for as long as every call was told.
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.clear_pending = 100000;
    b.button = true;
    run(5100);
    CHECK(b.clear_starts == 1, "cold");
    b.button = false;
    while (b.clear_left && sv.state == SV_SOFT_RESET) {
        const uint32_t until = b.clear_sure_until;
        run(1);
        CHECK(!sv_hw_get(SV_IN_RESET_LINE) || (int32_t)(b.now - until) >= 0, "~RESET high %lu ms early",
              (unsigned long)(until - b.now));
    }
    CHECK(run_until(SV_RUNNING, 1000), "given up: %s", sv_state_name(sv.state));
}

// A rail drops during the clear: no trace of the cold reset after that.
static void test_clear_cut_off(void) {
    board_reset();
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    b.clear_pending = 100000;
    sv_request_cold_reset(&sv);
    run(50);
    CHECK(sv.state == SV_SOFT_RESET && b.out[SV_OUT_LED_ACT], "clearing: %s", sv_state_name(sv.state));
    b.rail_lost[0] = true;
    run(300);
    CHECK(sv.state == SV_FAULT && !b.out[SV_OUT_LED_ACT], "ACT on in %s", sv_state_name(sv.state));
    b.rail_lost[0] = false;
    sv_request_restart(&sv);
    CHECK(run_until(SV_RUNNING, 5000), "restarted: %s", sv_state_name(sv.state));
    run(300);
    CHECK(!b.out[SV_OUT_LED_ACT] && b.out[SV_OUT_LED_RDY], "running again: ACT %d RDY %d", b.out[SV_OUT_LED_ACT],
          b.out[SV_OUT_LED_RDY]);
}

static void test_cold_reset_usb(void) {
    board_reset();
    b.clear_pending = 50;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    sv_request_cold_reset(&sv);
    run(2);  // RUNNING takes the request, SOFT_RESET starts the clearing
    CHECK(sv.state == SV_SOFT_RESET && b.clear_starts == 1, "started: %s %u", sv_state_name(sv.state),
          b.clear_starts);
    CHECK(b.out[SV_OUT_LED_ACT], "ACT on while U1401 clears");
    const uint32_t low = reset_low_for(2000) + 2;
    CHECK(low >= 495 && low <= 505, "~RESET low %lu ms: the soft reset pulse", (unsigned long)low);
    CHECK(run_until(SV_RUNNING, 100) && b.clear_reset_low, "running: %s", sv_state_name(sv.state));
    // U1401 does not finish: given up after 500 ms, still a reset.
    board_reset();
    b.clear_pending = 100000;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    sv_request_cold_reset(&sv);
    run(1);
    CHECK(run_until(SV_RUNNING, 2000), "timeout: %s", sv_state_name(sv.state));
    CHECK(b.clear_polls >= 499 && b.clear_polls <= 501, "polled for 500 ms: %u", b.clear_polls);
    // No link yet: a soft reset.
    board_reset();
    b.clear_result = SV_SKIP;
    start();
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    sv_request_cold_reset(&sv);
    run(1);
    CHECK(run_until(SV_RUNNING, 2000) && sv.soft_resets == 1, "skipped: %s", sv_state_name(sv.state));
    // Not while starting.
    board_reset();
    start();
    run(50);
    sv_request_cold_reset(&sv);
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(50);
    CHECK(sv.state == SV_RUNNING && sv.soft_resets == 0 && b.clear_starts == 0,
          "a request during the start-up is dropped: %lu", (unsigned long)sv.soft_resets);
}

static void test_power_dip(void) {
    board_reset();
    b.boot_reason = SV_BOOT_BROWN_OUT;
    start();
    CHECK(sv.boot_reason == SV_BOOT_BROWN_OUT, "boot reason %s", sv_boot_reason_name(sv.boot_reason));
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(11000);
    // The input dips: CAN+5V goes first, the supervisor survives.
    b.rail_lost[1] = true;
    run(3);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_CAN5V, "fault %d", sv.error);
    safe_off("dip");
    CHECK(!sv_flash_write_allowed(&sv), "no flash writes right after the drop");
    b.rail_lost[1] = false;
    run(500);
    CHECK(sv.state == SV_FAULT, "waits 1 s: %s", sv_state_name(sv.state));
    run(600);
    CHECK(sv.state != SV_FAULT && sv.dip_restarts == 1, "restarted by itself: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 3000), "running again: %s", sv_state_name(sv.state));
    CHECK(sv_flash_write_allowed(&sv), "flash writes allowed again");
    // A short run: no restart.
    run(2000);
    b.rail_lost[0] = true;
    run(3);
    b.rail_lost[0] = false;
    run(5000);
    CHECK(sv.state == SV_FAULT && sv.error == SV_ERR_PGOOD, "after 2 s of running it stays off: %s",
          sv_state_name(sv.state));
    // At most three in a row.
    board_reset();
    start();
    unsigned restarts = 0;
    for (unsigned i = 0; i < 5; i++) {
        if (!run_until(SV_RUNNING, 4000)) {
            break;
        }
        run(10500);
        b.rail_lost[2] = true;
        run(3);
        b.rail_lost[2] = false;
        run(1100);
        if (sv.state != SV_FAULT) {
            restarts++;
        }
    }
    CHECK(restarts == 3 && sv.state == SV_FAULT && sv.error == SV_ERR_9V, "%u restarts, then off", restarts);
    // The button starts it again, and resets the count.
    press(40);
    CHECK(run_until(SV_RUNNING, 3000) && sv.dip_restarts == 0, "button: %s", sv_state_name(sv.state));
}

static void test_flash_write_allowed(void) {
    board_reset();
    start();
    run(5);
    CHECK(!sv_flash_write_allowed(&sv), "not during the start-up: %s", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    CHECK(sv_flash_write_allowed(&sv), "while running");
    b.rail_lost[1] = true;  // between two steps
    CHECK(!sv_flash_write_allowed(&sv), "not with CAN+5V low");
    b.rail_lost[1] = false;
    sv_request_reset(&sv);
    run(1);
    CHECK(!sv_flash_write_allowed(&sv), "not during a soft reset");
    board_reset();
    b.u301_result = SV_SKIP;
    start();
    CHECK(run_until(SV_HELD, 3000) && sv_flash_write_allowed(&sv), "held: %s", sv_state_name(sv.state));
}

static void test_act_led(void) {
    board_reset();
    start();
    run(3);
    b.activity++;  // during the start-up: not shown
    run(20);
    CHECK(!b.out[SV_OUT_LED_ACT], "activity not shown while starting (%s)", sv_state_name(sv.state));
    CHECK(run_until(SV_RUNNING, 3000), "state %s", sv_state_name(sv.state));
    run(200);
    CHECK(!b.out[SV_OUT_LED_ACT], "off when idle");
    b.activity++;
    run(1);
    CHECK(b.out[SV_OUT_LED_ACT], "on with a byte of the drive");
    run(98);
    CHECK(b.out[SV_OUT_LED_ACT], "still on after 99 ms");
    run(2);
    CHECK(!b.out[SV_OUT_LED_ACT], "off 100 ms after it");
    // A load: a byte every 2 ms keeps it on.
    unsigned off = 0;
    for (unsigned i = 0; i < 500; i++) {
        if (i % 2 == 0) {
            b.activity++;
        }
        run(1);
        off += !b.out[SV_OUT_LED_ACT];
    }
    CHECK(off == 0, "steady during a load: off %u ms", off);
}

static void test_panic_levels(void) {
    bool out[SV_OUT_COUNT];
    sv_panic_levels(out);
    CHECK(out[SV_OUT_RESET_HOLD] && !out[SV_OUT_POWER_ON] && !out[SV_OUT_PLA_ENABLE], "safe: ~RESET held, rails off");
    CHECK(!out[SV_OUT_RUN_U1401] && !out[SV_OUT_RUN_CIA1] && !out[SV_OUT_RUN_CIA2], "controllers in reset");
    CHECK(out[SV_OUT_HEARTBEAT] && out[SV_OUT_LED_ERR] && !out[SV_OUT_LED_RDY] && !out[SV_OUT_LED_ACT],
          "heartbeat and ERR steady on");
    // No state of the state machine looks like that: ERR is never steady
    // on, and the heartbeat always blinks.
    board_reset();
    b.vic = false;
    start();
    CHECK(run_until(SV_FAULT, 3000), "state %s", sv_state_name(sv.state));
    unsigned on = 0;
    for (unsigned i = 0; i < 10000; i++) {
        run(1);
        on += b.out[SV_OUT_LED_ERR] && b.out[SV_OUT_HEARTBEAT];
    }
    CHECK(on < 10000 && b.toggles[SV_OUT_HEARTBEAT] > 10, "a fault blinks: %u", on);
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
        {"rails late", test_rails_late},
        {"rail lost while running", test_pgood_lost},
        {"rail watch without the main loop", test_rail_watch_without_main_loop},
        {"rail glitch", test_rail_glitch},
        {"rail trip inside a step", test_rail_trip_inside_a_step},
        {"shutdown order", test_shutdown_order},
        {"clock outputs fail", test_clock_outputs_fail},
        {"clock outputs at the second attempt", test_clock_outputs_second_attempt},
        {"U301 slow", test_u301_slow},
        {"rail trip inside set()", test_trip_inside_set},
        {"NTSC", test_ntsc},
        {"soft reset", test_soft_reset},
        {"external reset", test_external_reset},
        {"short external reset", test_short_external_reset},
        {"short external reset at the release", test_short_external_reset_at_release},
        {"reset line faults", test_reset_line_faults},
        {"~RESET held from outside at the start-up", test_reset_held_at_start},
        {"~RESET held from outside after a soft reset", test_reset_held_after_soft_reset},
        {"~RESET held from outside: rails", test_reset_held_and_rails},
        {"~RESET held from outside: commands", test_reset_held_and_commands},
        {"rails stuck on", test_rails_stuck_on},
        {"rails still up at boot", test_rails_still_up_at_boot},
        {"a reset at every step, with rails partly up", test_reset_with_rails_partly_up},
        {"a dip at every step", test_dip_at_every_step},
        {"controllers, ROM and versions", test_controllers},
        {"off for the USB drive", test_off},
        {"video standard from the SD card", test_standard_from_card},
        {"video standard for the CIA controllers", test_controller_settings},
        {"controllers ready late", test_late_controllers},
        {"restart from a fault", test_restart_from_fault},
        {"bring-up defaults", test_bringup_defaults},
        {"bring-up: skip the PHI0 and PHI2 checks", test_bringup_skip_checks},
        {"bring-up: RUN lines", test_bringup_run_mask},
        {"bring-up: stub ROM images", test_bringup_stubs},
        {"service start", test_service_start},
        {"program start", test_program_start},
        {"bring-up: held on request", test_bringup_hold},
        {"bring-up: repeat mode", test_bringup_repeat},
        {"reset button held", test_reset_button_held},
        {"cold reset by the button", test_cold_reset_button},
        {"~RESET waits for the clear", test_reset_waits_for_clear},
        {"a clear that is cut off", test_clear_cut_off},
        {"cold reset over USB", test_cold_reset_usb},
        {"power dip", test_power_dip},
        {"flash writes", test_flash_write_allowed},
        {"ACT LED", test_act_led},
        {"panic levels", test_panic_levels},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int before = failures;
        printf("%s\n", tests[i].name);
        board_reset();
        b.verbose = verbose;
        run_unpowered = 0;
        released_early = 0;
        tests[i].fn();
        CHECK(run_unpowered == 0, "%s: a RUN line went high with a rail off, %u times", tests[i].name, run_unpowered);
        CHECK(released_early == 0, "%s: ~RESET released too soon after the clocks, %u times", tests[i].name,
              released_early);
        if (failures != before) {
            printf("  %d failed\n", failures - before);
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
