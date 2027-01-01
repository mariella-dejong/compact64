// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Start-up state machine of the supervisor, see startup.h and README.md.

#include "startup.h"

#include <c64heartbeat.h>
#include <stdarg.h>
#include <stdio.h>

#include "sv_hw.h"

static const char *const state_names[SV_STATE_COUNT] = {
    [SV_BOOT] = "boot",
    [SV_RAILS_DOWN] = "rails-down",
    [SV_CLOCK] = "clock",
    [SV_U301] = "u301",
    [SV_POWER_UP] = "power-up",
    [SV_CONTROLLERS] = "controllers",
    [SV_CLOCK_CHECK] = "clock-check",
    [SV_RESET_WAIT] = "reset-wait",
    [SV_RELEASE_CHECK] = "release-check",
    [SV_RUNNING] = "running",
    [SV_SOFT_RESET] = "soft-reset",
    [SV_HELD] = "held",
    [SV_REPEAT_OFF] = "repeat-off",
    [SV_FAULT] = "fault",
    [SV_OFF] = "off",
};

const char *sv_state_name(sv_state_t state) {
    return (unsigned)state < SV_STATE_COUNT ? state_names[state] : "?";
}

static const char *const boot_names[SV_BOOT_REASON_COUNT] = {
    [SV_BOOT_UNKNOWN] = "unknown",     [SV_BOOT_POWER_ON] = "power-on", [SV_BOOT_BROWN_OUT] = "brown-out",
    [SV_BOOT_RUN_PIN] = "run-pin",     [SV_BOOT_WATCHDOG] = "watchdog", [SV_BOOT_DEBUGGER] = "debugger",
    [SV_BOOT_GLITCH] = "glitch",
};

const char *sv_boot_reason_name(sv_boot_reason_t reason) {
    return (unsigned)reason < SV_BOOT_REASON_COUNT ? boot_names[reason] : "?";
}

static sv_error_t rail_missing(void);

// The start-up sequence: it drives ACT itself; in the other states ACT
// shows activity.
static bool starting(sv_state_t state) {
    return state <= SV_RELEASE_CHECK;
}

void sv_default_config(sv_config_t *cfg) {
    *cfg = (sv_config_t){
        .standard = 0,
        .phi0_hz = 985249,
        .rails_down_timeout_ms = 1000,
        .rails_down_settle_ms = 100,
        .controllers_timeout_ms = 2000,
        .rails_up_timeout_ms = 500,
        .rails_settle_ms = 10,
        .clock_start_ms = 10,
        .count_window_us = 10000,
        .freq_tolerance_ppm = 5000,
        .reset_min_ms = 500,
        .reset_clocks_ms = 100,
        .release_check_ms = 10,
        .reset_quiet_ms = 20,
        .soft_reset_ms = 500,
        .debounce_ms = 20,
        .clock_attempts = 2,
        .cold_press_ms = 5000,
        .clear_ram_timeout_ms = 500,
        .dip_min_run_ms = 10000,
        .dip_restart_ms = 1000,
        .dip_restarts_max = 3,
        .flash_quiet_ms = 1000,
        .act_hold_ms = 100,
        .run_mask = SV_RUN_ALL,
    };
}

bool sv_bringup_active(const sv_config_t *cfg) {
    return cfg->skip_phi0 || cfg->skip_phi2 || cfg->run_mask != SV_RUN_ALL || cfg->hold || cfg->stubs || cfg->repeat_on_ms;
}

#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
static void logf_(const char *fmt, ...) {
    char line[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    sv_hw_log(line);
}

// The levels that switch the system on: never set while the rail watch
// has tripped and sv_step() has not yet taken it (the interrupt can come in
// the middle of a step).
static bool switches_on(sv_out_t out, bool level) {
    switch (out) {
    case SV_OUT_RESET_HOLD:
        return !level;
    case SV_OUT_POWER_ON:
    case SV_OUT_PLA_ENABLE:
    case SV_OUT_RUN_U1401:
    case SV_OUT_RUN_CIA1:
    case SV_OUT_RUN_CIA2:
        return level;
    default:
        return false;
    }
}

static bool is_run(sv_out_t out) {
    return out == SV_OUT_RUN_U1401 || out == SV_OUT_RUN_CIA1 || out == SV_OUT_RUN_CIA2;
}

static void set(sv_t *sv, sv_out_t out, bool level) {
    if (sv->watch.tripped != SV_ERR_NONE && switches_on(out, level)) {
        return;
    }
    if (is_run(out) && level && !sv->rails_on) {
        return;  // never a controller without its rails (see SV_POWER_UP)
    }
    if (sv->out[out] != level) {
        sv->out[out] = level;
        sv_hw_set(out, level);
        // The rail watch's interrupt may have come since the check above and
        // have switched everything off already: then this goes off again.
        if (sv->watch.tripped != SV_ERR_NONE && switches_on(out, level)) {
            sv->out[out] = !level;
            sv_hw_set(out, !level);
        }
    }
}

static void enter(sv_t *sv, sv_state_t state, uint32_t now) {
    sv->state = state;
    sv->t_state = now;
    sv->entered = false;
    logf_("state %s t_ms=%lu", sv_state_name(state), (unsigned long)now);
}

static bool rail_up(sv_in_t in) {
    return sv_hw_get(in);
}

// The rails, in the order of the checks: the first one that is off, or
// SV_ERR_NONE.
static sv_error_t rail_missing(void) {
    if (!rail_up(SV_IN_PGOOD)) {
        return SV_ERR_PGOOD;
    }
    if (!rail_up(SV_IN_CAN5V)) {
        return SV_ERR_CAN5V;
    }
    if (!rail_up(SV_IN_9V)) {
        return SV_ERR_9V;
    }
    return SV_ERR_NONE;
}

static bool any_rail_on(void) {
    return rail_up(SV_IN_PGOOD) || rail_up(SV_IN_CAN5V) || rail_up(SV_IN_9V);
}

static void watch_arm(sv_t *sv, bool on) {
    sv->watch.armed = false;
    for (unsigned i = 0; i < 3; i++) {
        sv->watch.low[i] = 0;
    }
    sv->watch.tripped = SV_ERR_NONE;
    sv->watch.armed = on;
}

// Everything off, in the order of #48 and #86: ~RESET low first, U301's
// outputs off before the rails go, the controllers back into reset last.
// The clock outputs go off over I2C after POWER_ON, so that a slave that
// holds the bus cannot delay the rails; the inputs of U1201 to U1203
// tolerate 3.3 V with CAN+5V off.
static void shut_down(sv_t *sv) {
    const bool clocks = sv->out[SV_OUT_POWER_ON];
    set(sv, SV_OUT_RESET_HOLD, true);
    set(sv, SV_OUT_PLA_ENABLE, false);
    // The controllers into reset before their rails fall: in reset their
    // pins are inputs, so nothing feeds the chips that lose their supply.
    set(sv, SV_OUT_RUN_U1401, false);
    set(sv, SV_OUT_RUN_CIA1, false);
    set(sv, SV_OUT_RUN_CIA2, false);
    set(sv, SV_OUT_POWER_ON, false);
    if (clocks) {
        (void)sv_hw_clock_outputs(false);
    }
    sv->error = SV_ERR_NONE;  // fault() sets its own
    set(sv, SV_OUT_LED_ACT, false);
    if (sv->cfg.repeat_on_ms) {
        set(sv, SV_OUT_HEARTBEAT, false);  // the scope trigger follows POWER_ON
    }
    sv->rails_on = false;
    // A cold reset that was cut off is over: its clear went with U1401's RUN.
    sv->cold = false;
    sv->clear = 0;
    watch_arm(sv, false);
}

void sv_watch_tick(sv_t *sv) {
    sv_watch_t *w = &sv->watch;
    if (!w->armed || w->tripped != SV_ERR_NONE) {
        return;
    }
    static const sv_in_t in[3] = {SV_IN_PGOOD, SV_IN_CAN5V, SV_IN_9V};
    static const sv_error_t code[3] = {SV_ERR_PGOOD, SV_ERR_CAN5V, SV_ERR_9V};
    for (unsigned i = 0; i < 3; i++) {
        if (rail_up(in[i])) {
            w->low[i] = 0;
        } else if (++w->low[i] >= SV_WATCH_SAMPLES) {
            // The order of shut_down(), without the I2C transfer.
            sv_hw_set(SV_OUT_RESET_HOLD, true);
            sv_hw_set(SV_OUT_PLA_ENABLE, false);
            sv_hw_set(SV_OUT_RUN_U1401, false);
            sv_hw_set(SV_OUT_RUN_CIA1, false);
            sv_hw_set(SV_OUT_RUN_CIA2, false);
            sv_hw_set(SV_OUT_POWER_ON, false);
            w->tripped = code[i];
            return;
        }
    }
}

static void fault(sv_t *sv, sv_error_t error, uint32_t now) {
    // A check that failed because a rail has just dropped (#111): the code is the
    // rail's, not that of a chip without its supply.
    if (sv->rails_on) {
        const sv_error_t rail = sv->watch.tripped != SV_ERR_NONE ? sv->watch.tripped : rail_missing();
        error = rail != SV_ERR_NONE ? rail : error;
    }
    shut_down(sv);
    sv->service = false;
    sv->program = 0;
    sv->error = error;
    logf_("fault code=%d in=%s t_ms=%lu", (int)error, sv_state_name(sv->state), (unsigned long)now);
    if (sv->cfg.repeat_on_ms) {
        // A fault ends the repeat mode (#256): the start-up after it (reset
        // button, restart, a dip restart) is a normal one, and GPIO32 is
        // the heartbeat again.
        sv->cfg.repeat_on_ms = 0;
        logf_("repeat ended by fault code=%d after n=%lu", (int)error, (unsigned long)sv->repeats);
    }
    enter(sv, SV_FAULT, now);
}

void sv_init(sv_t *sv, const sv_config_t *cfg) {
    *sv = (sv_t){0};
    if (cfg) {
        sv->cfg = *cfg;
    } else {
        sv_default_config(&sv->cfg);
    }
    sv->state = SV_BOOT;
    sv->t_state = sv_hw_now_ms();
    sv->boot_reason = sv_hw_boot_reason();
    sv->act_count = sv_hw_activity();
}

bool sv_button_held(const sv_t *sv) {
    return sv->button && sv_c64_on(sv);
}

bool sv_c64_on(const sv_t *sv) {
    return sv->state == SV_RUNNING || sv->state == SV_SOFT_RESET || sv->state == SV_RELEASE_CHECK;
}

bool sv_reset_held(const sv_t *sv) {
    return sv->state == SV_RELEASE_CHECK && sv->entered;
}

bool sv_c64_running(const sv_t *sv) {
    return sv->state == SV_RUNNING && !sv->ext_reset && !sv_hw_reset_fell(false) && sv_hw_get(SV_IN_RESET_LINE);
}

void sv_request_reset(sv_t *sv) {
    sv->reset_request = true;
}

void sv_request_restart(sv_t *sv) {
    sv->service_request = false;
    sv->program_request = 0;
    sv->restart_request = true;
}

void sv_request_off(sv_t *sv) {
    sv->restart_request = false;
    sv->service_request = false;
    sv->program_request = 0;
    sv->off_request = true;
}

void sv_keep_off(sv_t *sv, bool keep) {
    sv->keep_off = keep;
}

bool sv_start_waiting(const sv_t *sv) {
    return sv->state == SV_OFF && sv->restart_request;
}

void sv_request_service(sv_t *sv) {
    sv->service_request = true;
    sv->program_request = 0;
    sv->restart_request = true;
}

void sv_request_program(sv_t *sv, uint8_t run) {
    sv->service_request = true;
    sv->program_request = run;
    sv->restart_request = true;
}

void sv_request_cold_reset(sv_t *sv) {
    sv->cold_request = true;
}

bool sv_flash_write_allowed(const sv_t *sv) {
    if (sv->state != SV_RUNNING && sv->state != SV_HELD && sv->state != SV_FAULT && sv->state != SV_OFF &&
        !sv_reset_held(sv)) {
        return false;
    }
    if (sv->rails_on && rail_missing() != SV_ERR_NONE) {
        return false;
    }
    return !sv->rail_dropped || sv_hw_now_ms() - sv->t_rail_drop >= sv->cfg.flash_quiet_ms;
}

void sv_panic_levels(bool out[SV_OUT_COUNT]) {
    for (unsigned i = 0; i < SV_OUT_COUNT; i++) {
        out[i] = i == SV_OUT_RESET_HOLD || i == SV_OUT_LED_ERR || i == SV_OUT_HEARTBEAT;
    }
}

// Debounced button: true once, on a press.
static bool button_pressed(sv_t *sv, uint32_t now) {
    const bool raw = sv_hw_get(SV_IN_BUTTON);
    if (raw != sv->button_raw) {
        sv->button_raw = raw;
        sv->t_button = now;
    }
    if (raw != sv->button && now - sv->t_button >= sv->cfg.debounce_ms) {
        sv->button = raw;
        sv->presses += raw;
        return raw;
    }
    return false;
}

static uint32_t expected_count(const sv_config_t *c) {
    return (uint32_t)((uint64_t)c->phi0_hz * c->count_window_us / 1000000u);
}

static bool within(uint32_t got, uint32_t want, uint32_t ppm) {
    uint32_t tol = (uint32_t)((uint64_t)want * ppm / 1000000u);
    if (tol < 2) {
        tol = 2;  // the count is +/-1 at each end of the window
    }
    return got + tol >= want && got <= want + tol;
}

// #50: with the clocks on and ~RESET low, the VIC-II makes PHI0 and the
// 6510 makes PHI2 from it.
static sv_error_t check_clocks(sv_t *sv) {
    const sv_config_t *c = &sv->cfg;
    const uint32_t want = expected_count(c);
    sv->phi0_count = sv_hw_count_edges(SV_IN_PHI0, c->count_window_us);
    sv->phi2_count = sv_hw_count_edges(SV_IN_PHI2, c->count_window_us);
    logf_("clocks phi0=%lu phi2=%lu expected=%lu window_us=%lu", (unsigned long)sv->phi0_count,
          (unsigned long)sv->phi2_count, (unsigned long)want, (unsigned long)c->count_window_us);
    // Bring-up (#256): a check can be skipped while its chip is not fitted.
    // The counts are still taken and logged.
    if (c->skip_phi0) {
        logf_("bring-up: PHI0 check skipped");
    } else {
        if (sv->phi0_count < want / 10) {
            return SV_ERR_NO_PHI0;
        }
        if (!within(sv->phi0_count, want, c->freq_tolerance_ppm)) {
            return SV_ERR_PHI0_FREQ;
        }
    }
    if (c->skip_phi2) {
        logf_("bring-up: PHI2 check skipped");
    } else if (!within(sv->phi2_count, c->skip_phi0 ? want : sv->phi0_count, c->freq_tolerance_ppm)) {
        // Against PHI0 as counted, or against the standard's value when
        // PHI0 is not checked.
        return SV_ERR_NO_PHI2;
    }
    return SV_ERR_NONE;
}

// RDY, ERR and the heartbeat, from the state and the time in it.
static bool err_pattern(sv_error_t code, uint32_t t) {
    const uint32_t d1 = (uint32_t)code / 10, d2 = (uint32_t)code % 10;
    const uint32_t flash = 500, gap = 1000, pause = 2000;
    const uint32_t period = (d1 + d2) * flash + gap + pause;
    uint32_t p = t % period;
    if (p < d1 * flash) {
        return p % flash < flash / 2;
    }
    p -= d1 * flash + gap;
    if (p < d2 * flash) {  // also false in the gap: p wrapped around
        return p % flash < flash / 2;
    }
    return false;
}

static void update_leds(sv_t *sv, uint32_t now) {
    const uint32_t t = now - sv->t_state;
    bool rdy = false, err = false, fast;
    switch (sv->state) {
    case SV_RUNNING:
        rdy = true;
        fast = false;
        break;
    case SV_SOFT_RESET:
        rdy = sv->cold ? (t / 100) % 2 == 0 : true;  // a cold reset: RDY blinks at 5 Hz
        fast = true;
        break;
    case SV_HELD:
        rdy = (t / 1000) % 2 == 0;  // 0.5 Hz
        fast = true;
        break;
    case SV_FAULT:
        err = err_pattern(sv->error, t);
        fast = false;
        break;
    case SV_OFF:
        // Dark; RDY gives a short flash every 2 s, or blinks fast while a
        // start waits for the PC to give the SD card back.
        rdy = sv->restart_request ? (t / 100) % 2 == 0 : t % 2000 < 50;
        fast = false;
        break;
    default:  // start-up
        rdy = (t / 250) % 2 == 0;  // 2 Hz
        err = sv_reset_held(sv) && err_pattern(sv->error, t);
        fast = true;
        break;
    }
    set(sv, SV_OUT_LED_RDY, rdy);
    set(sv, SV_OUT_LED_ERR, err);
    // ACT (#55, #99): the start-up sequence drives it for its own steps;
    // in the other states it shows activity, stretched to act_hold_ms so
    // that a single byte is visible.
    const uint32_t a = sv_hw_activity();
    if (a != sv->act_count) {
        sv->act_count = a;
        if (!starting(sv->state)) {
            sv->t_act = now;
            sv->act_seen = true;
        }
    }
    if (!starting(sv->state)) {
        set(sv, SV_OUT_LED_ACT,
            sv->clear == 1 || (sv->act_seen && now - sv->t_act < sv->cfg.act_hold_ms));
    }
    // #132: about 1 Hz when running normally (also while showing a fault),
    // about 5 Hz while waiting. From the main loop, so a hang stops it. In
    // the repeat mode it is the scope trigger instead, high while POWER_ON
    // is (#256).
    if (!sv->cfg.repeat_on_ms) {
        set(sv, SV_OUT_HEARTBEAT, c64_heartbeat_level(now, fast));
    }
}

// RAM clearing of a cold reset (#88). Gives up after clear_ram_timeout_ms:
// the reset goes on as a soft reset. That is safe only because U1401 is told
// nothing in the last part of that time (ct_clear_ram()): a clear must not
// reach into the time after ~RESET.
static void step_clear(sv_t *sv, uint32_t now) {
    sv_result_t r;
    if (sv->clear == 0) {
        sv->clear = 1;
        sv->t_clear = now;
        sv->cold_resets++;
        r = sv_hw_clear_ram(true, sv->cfg.clear_ram_timeout_ms);
    } else if (sv->clear == 1) {
        const uint32_t t = now - sv->t_clear;
        r = sv_hw_clear_ram(false, t < sv->cfg.clear_ram_timeout_ms ? sv->cfg.clear_ram_timeout_ms - t : 0);
    } else {
        return;
    }
    switch (r) {
    case SV_PASS:
        logf_("cold reset: RAM cleared after_ms=%lu", (unsigned long)(now - sv->t_clear));
        sv->clear = 2;
        break;
    case SV_SKIP:
        logf_("cold reset: RAM not cleared, U1401 does not run");
        sv->clear = 2;
        break;
    case SV_FAIL:
        logf_("cold reset: U1401 reports an error, RAM not cleared");
        sv->clear = 2;
        break;
    case SV_PENDING:
        if (now - sv->t_clear >= sv->cfg.clear_ram_timeout_ms) {
            logf_("cold reset: RAM not cleared within %lu ms", (unsigned long)sv->cfg.clear_ram_timeout_ms);
            sv->clear = 2;
        }
        break;
    }
}

// The reset button, `reset` and `cold`, while ~RESET is released: true if one
// of them has started a soft reset.
static bool soft_reset_asked(sv_t *sv, uint32_t now) {
    if (!button_pressed(sv, now) && !sv->reset_request && !sv->cold_request) {
        return false;
    }
    sv->reset_request = false;
    sv->cold = sv->cold_request;
    sv->cold_request = false;
    sv->clear = 0;
    sv->soft_resets++;
    sv->error = SV_ERR_NONE;
    set(sv, SV_OUT_RESET_HOLD, true);
    logf_("soft reset n=%lu%s", (unsigned long)sv->soft_resets, sv->cold ? " cold" : "");
    enter(sv, SV_SOFT_RESET, now);
    return true;
}

// Whether something outside has pulled ~RESET low since the last look, also if
// it is high again (#373). Only while the supervisor does not hold the line.
// The latch first: a pulse that begins after it is found by the level, or by
// the latch at the next look.
static bool reset_pulled(sv_t *sv, bool *low, uint32_t now) {
    const bool fell = sv_hw_reset_fell(true);
    *low = !sv_hw_get(SV_IN_RESET_LINE);
    if (fell || *low) {
        sv->t_reset_low = now;
    }
    // The line rises within a microsecond after the supervisor's release, and
    // without another falling edge. Anything else comes from outside.
    if (fell || (*low && now - sv->t_state >= 2)) {
        sv->release_outside = true;
    }
    return fell || *low;
}

// The line has been high, without an edge, for so long that a bouncing
// contact has settled. Until then it is still the same reset.
static bool reset_quiet(const sv_t *sv, uint32_t now) {
    return now - sv->t_reset_low >= sv->cfg.reset_quiet_ms;
}

// The supervisor lets go of ~RESET. The falling edge of its own pulse is
// forgotten first, while Q1301 still holds the line, so no other can come.
static void release_reset(sv_t *sv) {
    (void)sv_hw_reset_fell(true);
    sv->release_outside = false;
    set(sv, SV_OUT_RESET_HOLD, false);
}

// ~RESET is or was low, and the supervisor does not hold it.
static void external_reset(sv_t *sv) {
    if (!sv->ext_reset) {
        sv->ext_reset = true;
        sv->ext_resets++;
        logf_("external reset n=%lu", (unsigned long)sv->ext_resets);
    }
}

static void step_state(sv_t *sv, uint32_t now) {
    const sv_config_t *c = &sv->cfg;
    const uint8_t run = sv->program ? sv->program : sv->service ? SV_RUN_U1401 : c->run_mask;  // the controllers of this start-up
    const uint32_t t = now - sv->t_state;
    sv_result_t r;
    unsigned which = 0;

    switch (sv->state) {
    case SV_BOOT:
        // The safe state (#48, #88): ~RESET held low, rails off, U301 off,
        // the controllers in reset. Set every output, whatever came before.
        for (unsigned i = 0; i < SV_OUT_COUNT; i++) {
            sv->out[i] = i == SV_OUT_RESET_HOLD;
            sv_hw_set((sv_out_t)i, sv->out[i]);
        }
        // The supervisor may have been reset with the outputs on.
        (void)sv_hw_clock_outputs(false);
        sv->rails_on = false;
        sv->u301_loaded = false;
        sv->error = SV_ERR_NONE;
        sv->run_valid = false;
        sv->act_seen = false;
        if (!sv->booted) {
            sv->booted = true;
            logf_("boot reason=%s", sv_boot_reason_name(sv->boot_reason));
        }
        enter(sv, SV_RAILS_DOWN, now);
        sv->t_mark = now;
        break;

    case SV_RAILS_DOWN:
        // #111: after a reset of the supervisor or a short dip the rails may
        // still be up. Start only from rails that are off.
        if (any_rail_on()) {
            sv->t_mark = now;
            if (t >= c->rails_down_timeout_ms) {
                fault(sv, SV_ERR_RAILS_STUCK_ON, now);
            }
        } else if (now - sv->t_mark >= c->rails_down_settle_ms) {
            enter(sv, SV_CLOCK, now);
        }
        break;

    case SV_CLOCK:
        set(sv, SV_OUT_LED_ACT, true);
        sv_hw_standard(&sv->cfg.standard, &sv->cfg.phi0_hz);
        r = SV_FAIL;
        for (unsigned i = 0; i < c->clock_attempts && r != SV_PASS; i++) {
            r = sv_hw_clock_program(c->standard);
            logf_("clock program standard=%d attempt=%u result=%d", c->standard, i + 1, (int)r);
        }
        set(sv, SV_OUT_LED_ACT, false);
        if (r != SV_PASS) {
            fault(sv, SV_ERR_CLOCK_SYNTH, now);
        } else {
            enter(sv, SV_U301, now);
        }
        break;

    case SV_U301:
        // #86: before the controllers run, so that they never see U301's
        // unconfigured outputs.
        set(sv, SV_OUT_LED_ACT, true);
        r = sv_hw_u301_load();
        set(sv, SV_OUT_LED_ACT, false);
        if (r == SV_FAIL || (r == SV_PASS && !sv_hw_get(SV_IN_CDONE))) {
            fault(sv, SV_ERR_U301, now);
            break;
        }
        sv->u301_loaded = r == SV_PASS;
        if (r == SV_SKIP) {
            logf_("u301 not loaded: no loader yet (#86); ~RESET stays low");
        }
        if (c->repeat_on_ms) {
            // Repeat mode: GPIO32 rises just before POWER_ON, as the
            // trigger of an analog scope (#256).
            set(sv, SV_OUT_HEARTBEAT, true);
            sv->repeats++;
            logf_("repeat n=%lu on_ms=%lu off_ms=%lu", (unsigned long)sv->repeats, (unsigned long)c->repeat_on_ms,
                  (unsigned long)c->repeat_off_ms);
        }
        {
            // U301 took up to 45 ms, which are not the rails'.
            const uint32_t on = sv_hw_now_ms();
            set(sv, SV_OUT_POWER_ON, true);
            sv->t_power = on;
            enter(sv, SV_POWER_UP, on);
            sv->t_mark = on;
        }
        break;

    case SV_POWER_UP: {
        const sv_error_t missing = rail_missing();
        if (missing != SV_ERR_NONE) {
            sv->t_mark = now;
            if (t >= c->rails_up_timeout_ms) {
                fault(sv, missing, now);
            }
            break;
        }
        if (now - sv->t_mark < c->rails_settle_ms) {
            break;
        }
        logf_("rails up after_ms=%lu", (unsigned long)(sv->t_mark - sv->t_power));
        sv->rails_on = true;
        watch_arm(sv, true);
        // Q1301 has held ~RESET since boot; with +5V up it must read low.
        if (sv_hw_get(SV_IN_RESET_LINE)) {
            fault(sv, SV_ERR_RESET_NOT_LOW, now);
            break;
        }
        // The controllers run only with the rails up: until then, a pin
        // they drive would feed current into an unpowered chip (U1401's
        // COLORD0 to COLORD3 into the VIC-II, the CIA controllers through
        // their level shifters). ~RESET stays low, so the 6510 waits.
        // Bring-up (#256): only the controllers in run_mask.
        set(sv, SV_OUT_RUN_U1401, (run & SV_RUN_U1401) != 0);
        set(sv, SV_OUT_RUN_CIA1, (run & SV_RUN_CIA1) != 0);
        set(sv, SV_OUT_RUN_CIA2, (run & SV_RUN_CIA2) != 0);
        if (run != SV_RUN_ALL) {
            logf_("RUN only for%s%s%s", run & SV_RUN_U1401 ? " u1401" : "",
                  run & SV_RUN_CIA1 ? " cia1" : "", run & SV_RUN_CIA2 ? " cia2" : "");
        }
        enter(sv, sv->program ? SV_HELD : SV_CONTROLLERS, now);
        break;
    }

    case SV_CONTROLLERS:
        // U1401 loads its ROM images from the EEPROM, then all three report
        // ready (#229), all while ~RESET is held low.
        set(sv, SV_OUT_LED_ACT, true);
        r = sv_hw_controllers_ready(run, &which);
        if (r == SV_PENDING && t < c->controllers_timeout_ms) {
            break;
        }
        set(sv, SV_OUT_LED_ACT, false);
        if (r == SV_PENDING || r == SV_FAIL) {
            fault(sv, (sv_error_t)(SV_ERR_U1401_READY + (which ? which - 1 : 0)), now);
            break;
        }
        // The version first: an older U1401 cannot answer the ROM check.
        if (sv_hw_version_check(run, &which) == SV_FAIL) {
            fault(sv, (sv_error_t)(SV_ERR_U1401_VERSION + (which ? which - 1 : 0)), now);
            break;
        }
        // They start with PAL's 50 Hz for TOD (#293).
        sv_hw_controller_settings(run, c->standard);
        if (sv->service) {
            enter(sv, SV_HELD, now);
            break;
        }
        if ((run & SV_RUN_U1401) && sv_hw_rom_check(c->stubs, &which) == SV_FAIL) {
            fault(sv, which ? (sv_error_t)(SV_ERR_ROM_BASIC + which - 1) : SV_ERR_U1401_READY, now);
            break;
        }
        enter(sv, SV_CLOCK_CHECK, now);
        break;

    case SV_CLOCK_CHECK:
        if (!sv->entered) {
            sv->entered = true;
            // CAN+5V is up: the buffers U1201 to U1203 are powered (#76).
            r = SV_FAIL;
            for (unsigned i = 0; i < c->clock_attempts && r != SV_PASS; i++) {
                r = sv_hw_clock_outputs(true);
            }
            if (r != SV_PASS) {
                fault(sv, SV_ERR_CLOCK_SYNTH, now);
            }
            break;
        }
        if (t < c->clock_start_ms) {
            break;
        }
        {
            const sv_error_t e = check_clocks(sv);
            if (e != SV_ERR_NONE) {
                fault(sv, e, now);
                break;
            }
        }
        sv->t_clocks = sv_hw_now_ms();  // counting took 20 ms
        // #48, #86: U301's outputs on once +5V is good and before ~RESET is
        // released, so that the 6510 starts with RDY, CAEC and the selects.
        if (sv->u301_loaded && sv_hw_get(SV_IN_CDONE)) {
            set(sv, SV_OUT_PLA_ENABLE, true);
        }
        enter(sv, SV_RESET_WAIT, now);
        break;

    case SV_RESET_WAIT:
        // #88: at least the 0.5 s of the old power-on reset (U20B), for
        // disk drives and cartridges. And long enough after the clocks
        // came: the controllers drive the bus only after 50 ms of ~CAS
        // (U1401, #262) or PHI2 (the CIAs, #276), and the 6510 needs them
        // from its first cycle. The clocks start only when the controllers
        // are ready, which may take longer than reset_min_ms.
        if (now - sv->t_power < c->reset_min_ms || now - sv->t_clocks < c->reset_clocks_ms) {
            break;
        }
        if (!sv->out[SV_OUT_PLA_ENABLE] || c->hold) {
            if (c->hold) {
                logf_("bring-up: held on request");
            }
            enter(sv, SV_HELD, now);
            break;
        }
        // A `reset` or `cold` during the start-up does nothing, as the button.
        sv->reset_request = false;
        sv->cold_request = false;
        release_reset(sv);
        sv->run_valid = true;
        sv->t_run = now;
        enter(sv, SV_RELEASE_CHECK, now);
        break;

    case SV_RELEASE_CHECK: {
        // A line that something outside has pulled has to settle first, so
        // that a bouncing contact is not another reset in `running`.
        bool low;
        const bool pulled = reset_pulled(sv, &low, now);
        if (!pulled && (!sv->release_outside || reset_quiet(sv, now))) {
            // The C64 has had at least the full pulse, whoever ended it.
            sv->ext_reset = false;
            sv->error = SV_ERR_NONE;
            enter(sv, SV_RUNNING, now);
            break;
        }
        if (!sv->entered) {
            // Pulses that never end, with the line high at every look, are
            // reported as well, but later than a contact bounces.
            if (t < (low ? 1u : 10u) * c->release_check_ms) {
                break;
            }
            // #368: the user port, the serial bus, a cartridge or J1309 holds
            // the line. As on an original C64, the computer stays in reset
            // until it lets go, with the rails and clocks on. The code is
            // shown meanwhile, as it may be a short circuit.
            sv->entered = true;
            sv->error = SV_ERR_RESET_STUCK;
            external_reset(sv);
            logf_("~RESET held low from outside: waiting, code=%d", (int)sv->error);
        }
        (void)soft_reset_asked(sv, now);
        break;
    }

    case SV_RUNNING: {
        if (soft_reset_asked(sv, now)) {
            break;
        }
        // #88: resets from the user port, the serial bus or a cartridge are
        // logged and leave the state alone; sv_c64_running() is false
        // meanwhile (#336). Every falling edge counts, however short the
        // pulse was (#373), but one that follows within reset_quiet_ms is
        // the same reset.
        bool low;
        if (reset_pulled(sv, &low, now)) {
            external_reset(sv);
        } else if (reset_quiet(sv, now)) {
            sv->ext_reset = false;
        }
        break;
    }

    case SV_SOFT_RESET:
        // ~RESET stays low while the button is held; held for
        // cold_press_ms, it becomes a cold reset (#88). Another press
        // during the pulse does nothing.
        (void)button_pressed(sv, now);
        sv->reset_request = false;
        sv->cold_request = false;
        if (!sv->cold && sv->button && t >= c->cold_press_ms) {
            sv->cold = true;
            logf_("cold reset: the button was held %lu ms", (unsigned long)t);
        }
        if (sv->cold) {
            step_clear(sv, now);
        }
        if (t < c->soft_reset_ms || sv->button || sv->clear == 1) {
            break;
        }
        if (sv_hw_get(SV_IN_RESET_LINE)) {
            fault(sv, SV_ERR_RESET_NOT_LOW, now);
            break;
        }
        release_reset(sv);
        sv->cold = false;
        enter(sv, SV_RELEASE_CHECK, now);
        break;

    case SV_HELD:
        (void)button_pressed(sv, now);
        sv->reset_request = false;
        break;

    case SV_REPEAT_OFF:
        // Repeat mode (#256): everything is off; start again after
        // repeat_off_ms (rails-down then waits until they read off). The
        // reset button ends the repeat mode here: the next start-up is a
        // normal one and stays on.
        sv->reset_request = false;
        sv->cold_request = false;
        if (button_pressed(sv, now)) {
            sv->cfg.repeat_on_ms = 0;
            logf_("repeat ended by the reset button after n=%lu", (unsigned long)sv->repeats);
            enter(sv, SV_BOOT, now);
        } else if (t >= c->repeat_off_ms) {
            enter(sv, SV_BOOT, now);
        }
        break;

    case SV_FAULT:
        sv->reset_request = false;
        sv->cold_request = false;
        if (button_pressed(sv, now)) {
            logf_("restart by the reset button");
            sv->restart_pending = false;
            sv->dip_restarts = 0;
            enter(sv, SV_BOOT, now);
        } else if (sv->restart_pending && (int32_t)(now - sv->t_restart) >= 0) {
            // #111: the rails dropped after a long run, most likely a dip
            // of the input that the supervisor survived. Try again, a few
            // times at most, so that a real fault does not cycle.
            sv->restart_pending = false;
            sv->dip_restarts++;
            logf_("restart after a power dip n=%u", sv->dip_restarts);
            enter(sv, SV_BOOT, now);
        }
        break;

    case SV_OFF:
        sv->reset_request = false;
        sv->cold_request = false;
        if (button_pressed(sv, now)) {
            logf_("start by the reset button");
            sv_request_restart(sv);  // sv_step() takes it, once it may
        }
        break;

    case SV_STATE_COUNT:
        break;
    }
}

void sv_step(sv_t *sv) {
    const uint32_t now = sv_hw_now_ms();
    if (sv->off_request) {
        sv->off_request = false;
        sv->restart_pending = false;
        sv->service = false;
        sv->program = 0;
        sv->run_valid = false;
        sv->cfg.repeat_on_ms = 0;  // it would switch on again
        if (sv->state != SV_OFF) {
            shut_down(sv);
            sv->error = SV_ERR_NONE;
            logf_("off on request");
            enter(sv, SV_OFF, now);
        }
    }
    if (sv->restart_request && !(sv->state == SV_OFF && sv->keep_off)) {
        sv->restart_request = false;
        sv->restart_pending = false;
        sv->dip_restarts = 0;
        sv->service = sv->service_request;
        sv->service_request = false;
        sv->program = sv->program_request;
        sv->program_request = 0;
        shut_down(sv);
        logf_("restart%s", sv->program ? " to write firmware" : sv->service ? " for service" : "");
        enter(sv, SV_BOOT, now);
    }
    // #48, #111: once the rails are up, a rail that drops switches
    // everything off. The timer interrupt has already done the urgent part.
    // If the input is failing, CAN+5V goes first (its regulator drops out
    // at about 10 V in), and the supervisor follows within milliseconds; if
    // it is still there afterwards, it was a dip.
    if (sv->rails_on) {
        const sv_error_t missing = sv->watch.tripped;
        if (missing != SV_ERR_NONE) {
            const bool long_run = sv_c64_on(sv) && sv->run_valid && now - sv->t_run >= sv->cfg.dip_min_run_ms;
            sv->rail_dropped = true;
            sv->t_rail_drop = now;
            fault(sv, missing, now);
            if (long_run && sv->dip_restarts < sv->cfg.dip_restarts_max) {
                sv->restart_pending = true;
                sv->t_restart = now + sv->cfg.dip_restart_ms;
            }
        }
    }
    // Repeat mode (#256): each power-up lasts repeat_on_ms from POWER_ON,
    // whatever state it has reached. A fault ends the repeat mode (fault()).
    if (sv->cfg.repeat_on_ms && sv->out[SV_OUT_POWER_ON] && sv->state != SV_FAULT &&
        now - sv->t_power >= sv->cfg.repeat_on_ms) {
        shut_down(sv);
        logf_("repeat off after_ms=%lu state=%s", (unsigned long)(now - sv->t_power), sv_state_name(sv->state));
        enter(sv, SV_REPEAT_OFF, now);
    }
    step_state(sv, now);
    update_leds(sv, now);
}
