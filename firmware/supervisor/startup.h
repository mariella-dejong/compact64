// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Start-up state machine of the supervisor (U1301, #48): it keeps every rail
// except +3V3 off until the checks have passed, switches the system on in a
// fixed order, releases ~RESET last, and switches everything off again when
// a rail fails (#111), starting again by itself after a dip of the input.
// It also makes the soft and the cold reset (#88), drives the status LEDs
// (#55, with ACT shared with the virtual drive's activity) and the
// heartbeat LED (#132), and says when the flash may be written (#111).
//
// Plain C without the Pico SDK: the hardware is behind sv_hw.h, so the same
// code runs in the host tests (tools/supervisor/test). sv_step() is called
// from the main loop. Its longest steps block: reading the video
// standard from the SD card (up to about 1.5 s, #156), programming the clock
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
    SV_RELEASE_CHECK,  // ~RESET released: waits until it reads high (sv_reset_held())
    SV_RUNNING,        // the C64 runs
    SV_SOFT_RESET,     // ~RESET held low by a soft reset (#88)
    SV_HELD,           // rails and clocks on, but ~RESET held: U301 not loaded, or on request (bring-up)
    SV_REPEAT_OFF,     // repeat mode (bring-up): everything off for repeat_off_ms, then again
    SV_FAULT,          // everything off, error code on the ERR LED
    SV_OFF,            // everything off on request (#96: a PC may have the SD card)
    SV_STATE_COUNT,
} sv_state_t;

// Why the supervisor itself started, from the RP2350's reset status
// (POWMAN CHIP_RESET); only logged and shown in `status`: every start-up
// runs the same full sequence (#111).
typedef enum {
    SV_BOOT_UNKNOWN,
    SV_BOOT_POWER_ON,   // power-on reset: +3V3 came up
    SV_BOOT_BROWN_OUT,  // the core supply dropped below the brown-out level
    SV_BOOT_RUN_PIN,    // RUN pulled low: the reset button SW1302
    SV_BOOT_WATCHDOG,   // watchdog, also a software reboot
    SV_BOOT_DEBUGGER,   // reset from SWD
    SV_BOOT_GLITCH,     // supply glitch detector
    SV_BOOT_REASON_COUNT,
} sv_boot_reason_t;

const char *sv_boot_reason_name(sv_boot_reason_t reason);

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
    SV_ERR_U1401_VERSION = 44,   // firmware version (#53), board or clock (#386)
    SV_ERR_CIA1_VERSION = 45,
    SV_ERR_CIA2_VERSION = 46,
    SV_ERR_ROM_BASIC = 51,       // ROM image missing or invalid (#52)
    SV_ERR_ROM_KERNAL = 52,
    SV_ERR_ROM_CHAR = 53,
    SV_ERR_RESET_NOT_LOW = 61,   // ~RESET reads high while Q1301 holds it
    SV_ERR_RESET_STUCK = 62,     // ~RESET stays low after the release: no fault, shown while it lasts (#368)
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
    // ~RESET low longer than this after the release: held from outside. Pulses
    // without end, with the line high at every look: ten times this.
    uint32_t release_check_ms;
    uint32_t reset_quiet_ms;          // a reset from outside is over once ~RESET was high this long, without an edge
    uint32_t soft_reset_ms;           // soft reset pulse
    uint32_t debounce_ms;             // reset button
    unsigned clock_attempts;          // tries to program the clock synthesizer
    // Cold reset (#88).
    uint32_t cold_press_ms;           // the reset button held this long: cold reset
    uint32_t clear_ram_timeout_ms;    // for U1401 to clear the RAM
    // Power dips (#111).
    uint32_t dip_min_run_ms;          // a rail lost after running this long: restart by itself
    uint32_t dip_restart_ms;          // ... this long after the fault
    unsigned dip_restarts_max;        // at most this often until a manual restart
    uint32_t flash_quiet_ms;          // no flash writes this long after a rail dropped
    // ACT LED (#55, #99).
    uint32_t act_hold_ms;             // ACT stays on this long after activity
    // Bring-up options (#256, the plan on #158). All off by default; the
    // normal start-up is then unchanged.
    bool skip_phi0;                   // no PHI0 check (VIC-II not fitted): no code 22 or 24
    bool skip_phi2;                   // no PHI2 check (6510 not fitted): no code 23
    uint8_t run_mask;                 // the RUN lines raised: SV_RUN_..., SV_RUN_ALL by default
    bool stubs;                       // start with stub ROM images too (#52)
    bool hold;                        // stop in `held`, also with U301 loaded
    uint32_t repeat_on_ms;            // repeat mode: switch off this long after POWER_ON; 0 off
    uint32_t repeat_off_ms;           // ... stay off this long, then start again
} sv_config_t;

// The RUN lines, for run_mask and the controller hooks.
#define SV_RUN_U1401 0x01u
#define SV_RUN_CIA1 0x02u
#define SV_RUN_CIA2 0x04u
#define SV_RUN_ALL 0x07u

// Whether any bring-up option differs from the default.
bool sv_bringup_active(const sv_config_t *cfg);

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
    bool ext_reset;         // ~RESET pulled low by another source, until it was quiet for reset_quiet_ms
    bool release_outside;   // SV_RELEASE_CHECK: something outside has pulled ~RESET since the release
    uint32_t t_reset_low;   // ~RESET last found low, or fallen since the look before
    uint32_t ext_resets;    // count of those
    uint32_t soft_resets;
    uint32_t presses;       // of the reset button, debounced
    uint32_t cold_resets;
    bool cold_request;      // cold reset asked for (USB)
    bool cold;              // this reset clears the RAM
    bool off_request;       // switch off and stay off
    bool keep_off;          // see sv_keep_off()
    bool service_request;   // the restart asked for is a service start
    bool service;           // this start-up is one: see sv_request_service()
    uint8_t program_request; // ... to write this controller's firmware: SV_RUN_..., or 0
    uint8_t program;        // see sv_request_program()
    uint8_t clear;          // RAM clearing: 0 not started, 1 busy, 2 done or given up
    uint32_t t_clear;
    sv_boot_reason_t boot_reason;
    bool booted;            // the boot reason is logged
    bool run_valid;         // t_run is the start of this run
    uint32_t t_run;         // ~RESET released at the end of the last start-up
    bool rail_dropped;      // a rail dropped while on, at t_rail_drop
    uint32_t t_rail_drop;
    bool restart_pending;   // restart by itself at t_restart (a power dip)
    uint32_t t_restart;
    unsigned dip_restarts;
    uint32_t act_count;     // last value of sv_hw_activity()
    uint32_t t_act;
    bool act_seen;
    uint32_t repeats;       // power-ups of the repeat mode since it was set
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
// that its press gave, up to `running` again: for the launcher's hotkey,
// a press of 2 to 5 s (#97).
bool sv_button_held(const sv_t *sv);
// True while the C64 runs or is in a soft reset, from the press to the
// release check: PLAY of the virtual Datasette stays down (#100).
bool sv_c64_on(const sv_t *sv);
// True while the supervisor has released ~RESET, but something outside still
// holds it low (#368): the user port, the serial bus, a cartridge, J1309 or
// a short circuit. The rails and clocks stay on, without a limit in time,
// and `error` is SV_ERR_RESET_STUCK. The reset button, `reset` and `cold`
// work as in `running`.
bool sv_reset_held(const sv_t *sv);
// True in `running` while ~RESET is high: false also while the user port, the
// serial bus or a cartridge holds it low, which leaves the state `running`
// (#336), and for a short time after it (reset_quiet_ms). It reads the line and
// its latched falling edge too, so that it is right between two steps, also
// after a pulse that is already over (#373).
bool sv_c64_running(const sv_t *sv);
// Soft reset of the running system, as the reset button does.
void sv_request_reset(sv_t *sv);
// Cold reset (#88): as the soft reset, and U1401 clears the RAM while
// ~RESET is low.
void sv_request_cold_reset(sv_t *sv);
// Switch everything off and start again (also leaves SV_FAULT and SV_HELD).
void sv_request_restart(sv_t *sv);
// The same, but a service start, to write the ROM images (#52,
// rom_write.h): only U1401 comes out of reset, its ROM images are not
// checked, the clocks stay off, and it ends in SV_HELD, with ~RESET low. One
// time only: a fault or the next restart ends it.
void sv_request_service(sv_t *sv);
// A service start to write the firmware of one controller over SWD (#343,
// firmware_write.h): only the RUN line `run` (one of SV_RUN_...) goes high,
// and nothing is asked of that controller, as its flash may be empty.
void sv_request_program(sv_t *sv, uint8_t run);

// Switch everything off and stay in SV_OFF until the reset button or
// sv_request_restart(). For the SD card as a USB drive (#96).
void sv_request_off(sv_t *sv);
// While `keep` is true, SV_OFF does not end: a restart asked for, also with
// the button, waits (sv_start_waiting()) until the PC has given the card back.
void sv_keep_off(sv_t *sv, bool keep);
bool sv_start_waiting(const sv_t *sv);

// Whether the supervisor may start a write to its flash now (#111): only
// in `running`, `held`, `fault` or `off`, or while something outside holds
// ~RESET (sv_reset_held()), not while a rail that should be up reads
// low (the input is failing: CAN+5V goes first), and not within
// flash_quiet_ms of a rail drop. A write that power cuts anyway is covered
// by the two copies of settings.c.
bool sv_flash_write_allowed(const sv_t *sv);

// The levels for the fault handler (#132): everything off as in a fault,
// ~RESET held, ERR on and the heartbeat steady on. The handler cannot run
// the state machine, so it writes these directly.
void sv_panic_levels(bool out[SV_OUT_COUNT]);

const char *sv_state_name(sv_state_t state);

#ifdef __cplusplus
}
#endif

#endif
