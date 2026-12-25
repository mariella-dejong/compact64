// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Start-up state machine of the supervisor (U1301, #48): it keeps every rail
// except +3V3 off until the checks have passed, switches the system on in a
// fixed order, releases ~RESET last, and switches everything off again when
// a rail fails (#111). It also makes the soft reset (#88) and drives the
// status LEDs (#55) and the heartbeat LED (#132).
//
// Plain C without the Pico SDK: the hardware is behind sv_hw.h, so the same
// code runs in the host tests (tools/supervisor/test). sv_step() is called
// from the main loop. Its longest steps block: programming the clock
// synthesizer (up to about 210 ms per attempt, two attempts, with the rails
// off), counting PHI0 and PHI2 (20 ms) and loading U301 (about 15 ms). The
// rails do not depend on the main loop: sv_watch_tick() runs from a timer
// interrupt every SV_WATCH_TICK_US and switches everything off by itself.
// firmware/supervisor/README.md describes the states, the timings and the
// LED patterns.

#ifndef SV_STARTUP_H
#define SV_STARTUP_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Result of a step or check behind sv_hw.h. SV_SKIP: not implemented yet;
// it does not stop the start-up (#48: run the checks that are available).
typedef enum {
    SV_PASS,
    SV_FAIL,
    SV_SKIP,
    SV_PENDING,  // still waiting: ask again (controller readiness)
} sv_result_t;

typedef enum {
    SV_OUT_RESET_HOLD,  // GPIO0: high turns on Q1301, which holds ~RESET low
    SV_OUT_POWER_ON,    // GPIO2: high turns on all rails except +3V3
    SV_OUT_PLA_ENABLE,  // GPIO14: high enables U301's outputs
    SV_OUT_RUN_U1401,   // GPIO17
    SV_OUT_RUN_CIA1,    // GPIO16
    SV_OUT_RUN_CIA2,    // GPIO30
    SV_OUT_LED_RDY,     // GPIO21, white
    SV_OUT_LED_ACT,     // GPIO23, green
    SV_OUT_LED_ERR,     // GPIO22, amber
    SV_OUT_HEARTBEAT,   // GPIO32, D1301
    SV_OUT_COUNT,
} sv_out_t;

typedef enum {
    SV_IN_RESET_LINE,  // GPIO1: ~RESET as it is; high = released
    SV_IN_PGOOD,       // GPIO3
    SV_IN_CAN5V,       // GPIO4
    SV_IN_9V,          // GPIO5
    SV_IN_CDONE,       // GPIO31: U301 configured
    SV_IN_BUTTON,      // GPIO15: case reset button, high = pressed
    SV_IN_PHI0,        // GPIO6, counted
    SV_IN_PHI2,        // GPIO7, counted
    SV_IN_COUNT,
} sv_in_t;

typedef enum {
    SV_BOOT,           // set the safe state
    SV_RAILS_DOWN,     // wait until every rail reads off (#111)
    SV_CLOCK,          // program the clock synthesizer, outputs disabled
    SV_U301,           // load U301 (#86)
    SV_POWER_UP,       // POWER_ON high, wait for PGOOD, CAN+5V and +9V
    SV_CONTROLLERS,    // release U1401, U1501, U1601 and wait for them (#229, #52, #53)
    SV_CLOCK_CHECK,    // enable the clocks, count PHI0 and PHI2 (#50)
    SV_RESET_WAIT,     // PLA_ENABLE high, hold ~RESET for its minimum time
    SV_RELEASE_CHECK,  // ~RESET released: it must read high
    SV_RUNNING,        // the C64 runs
    SV_SOFT_RESET,     // ~RESET held low by a soft reset (#88)
    SV_HELD,           // rails and clocks on, but ~RESET held: U301 not loaded (bring-up)
    SV_FAULT,          // everything off, error code on the ERR LED
    SV_STATE_COUNT,
} sv_state_t;

// Error codes: two digits, shown on the ERR LED as two groups of flashes
// (README). The first digit is the group.
typedef enum {
    SV_ERR_NONE = 0,
    SV_ERR_RAILS_STUCK_ON = 11,  // a rail reads on with POWER_ON low (J1307 fitted?)
    SV_ERR_PGOOD = 12,           // +5V or +3V3 not in regulation, did not come up or dropped
    SV_ERR_CAN5V = 13,           // CAN+5V (VIC-II) did not come up or dropped
    SV_ERR_9V = 14,              // +9V (SID) did not come up or dropped
    SV_ERR_CLOCK_SYNTH = 21,     // clock synthesizer: no answer, no lock or wrong registers
    SV_ERR_NO_PHI0 = 22,         // VIC-II missing or not working
    SV_ERR_NO_PHI2 = 23,         // 6510 missing or not working
    SV_ERR_PHI0_FREQ = 24,       // PHI0 at the wrong frequency
    SV_ERR_U301 = 31,            // U301 not configured (CDONE low)
    SV_ERR_U1401_READY = 41,     // RAM and ROM controller not ready
    SV_ERR_CIA1_READY = 42,
    SV_ERR_CIA2_READY = 43,
    SV_ERR_U1401_VERSION = 44,   // firmware version (#53)
    SV_ERR_CIA1_VERSION = 45,
    SV_ERR_CIA2_VERSION = 46,
    SV_ERR_ROM_BASIC = 51,       // ROM image missing or invalid (#52)
    SV_ERR_ROM_KERNAL = 52,
    SV_ERR_ROM_CHAR = 53,
    SV_ERR_RESET_NOT_LOW = 61,   // ~RESET reads high while Q1301 holds it
    SV_ERR_RESET_STUCK = 62,     // ~RESET stays low after the release
} sv_error_t;

// Timings and settings; sv_default_config() gives the documented values.
typedef struct {
    int standard;                     // passed to sv_hw_clock_program(): 0 PAL, 1 NTSC
    uint32_t phi0_hz;                 // expected PHI0 for that standard
    uint32_t rails_down_timeout_ms;   // rails must read off within this after boot
    uint32_t rails_down_settle_ms;    // and stay off this long
    uint32_t controllers_timeout_ms;  // for the controllers to report ready
    uint32_t rails_up_timeout_ms;     // from POWER_ON to all rails up
    uint32_t rails_settle_ms;         // all rails up this long before going on
    uint32_t clock_start_ms;          // from the clock outputs on to counting
    uint32_t count_window_us;         // PHI0 and PHI2 counting time
    uint32_t freq_tolerance_ppm;      // PHI0 against phi0_hz, PHI2 against PHI0
    uint32_t reset_min_ms;            // ~RESET low at least this long after POWER_ON
    uint32_t reset_clocks_ms;         // and this long after PHI0 and PHI2 were found good
    uint32_t release_check_ms;        // ~RESET must read high within this
    uint32_t soft_reset_ms;           // soft reset pulse
    uint32_t debounce_ms;             // reset button
    unsigned clock_attempts;          // tries to program the clock synthesizer
} sv_config_t;

// The rail watch (#48, #111). sv_watch_tick() samples PGOOD, CAN5V_PROBE
// and 9V_PROBE from a timer interrupt; a rail that reads low
// SV_WATCH_SAMPLES times in a row trips it. A glitch of one sample does not.
#define SV_WATCH_TICK_US 500u
#define SV_WATCH_SAMPLES 3u

typedef struct {
    volatile bool armed;          // rails up: watching
    volatile uint8_t low[3];      // consecutive low samples: PGOOD, CAN+5V, +9V
    volatile sv_error_t tripped;  // the rail that tripped it, until sv_step() takes it
} sv_watch_t;

typedef struct {
    sv_config_t cfg;
    sv_state_t state;
    sv_error_t error;
    uint32_t t_state;       // entry into the state
    uint32_t t_power;       // POWER_ON high
    uint32_t t_clocks;      // PHI0 and PHI2 found good
    uint32_t t_mark;        // per state: rails last on (SV_RAILS_DOWN), rails up since (SV_POWER_UP)
    bool entered;           // the state's entry actions are done
    bool rails_on;          // monitoring the rails
    bool u301_loaded;       // U301 configured: PLA_ENABLE may go high
    bool reset_request;     // soft reset asked for (USB)
    bool restart_request;   // new start-up asked for (USB)
    bool button;            // debounced button state
    bool button_raw;
    uint32_t t_button;      // last change of the raw button
    bool ext_reset;         // ~RESET seen low from another source
    uint32_t ext_resets;    // count of those
    uint32_t soft_resets;
    uint32_t phi0_count;    // last counts, over count_window_us
    uint32_t phi2_count;
    bool out[SV_OUT_COUNT]; // last levels set
    sv_watch_t watch;       // shared with the timer interrupt
} sv_t;

void sv_default_config(sv_config_t *cfg);
void sv_init(sv_t *sv, const sv_config_t *cfg);
void sv_step(sv_t *sv);

// One sample of the rails, from a timer interrupt every SV_WATCH_TICK_US
// on the core that runs sv_step(). Once tripped, it sets ~RESET low,
// PLA_ENABLE low, the RUN lines low and POWER_ON low itself, at once; the
// next sv_step() does the rest (clock outputs, log, fault code). It touches
// nothing else in `sv`, and works whatever the main loop is doing.
void sv_watch_tick(sv_t *sv);

// True while the reset button is held in `running` or during the soft reset
// that its press gave, up to `running` again: for the 2 s hotkey (#97).
bool sv_button_held(const sv_t *sv);
// True while the C64 runs or is in a soft reset, from the press to the
// release check: PLAY of the virtual Datasette stays down (#100).
bool sv_c64_on(const sv_t *sv);
// Soft reset of the running system, as the reset button does.
void sv_request_reset(sv_t *sv);
// Switch everything off and start again (also leaves SV_FAULT and SV_HELD).
void sv_request_restart(sv_t *sv);

const char *sv_state_name(sv_state_t state);

#ifdef __cplusplus
}
#endif

#endif
