// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Set-up and helpers of the supervisor's hardware layer (hw.cpp), for the
// sketch. The state machine itself only uses sv_hw.h.

#ifndef SV_HW_BOARD_H
#define SV_HW_BOARD_H

#include <stddef.h>
#include <stdint.h>

#include "settings.h"
#include "startup.h"

// The watchdog period. The longest step of the main loop is one attempt at
// programming the clock synthesizer, about 210 ms, and the watchdog is fed
// before each.
#define HW_WATCHDOG_MS 500u
// How long a reply to a USB serial command waits for the host to take it.
#define HW_REPLY_WAIT_MS 50u

// Pins into the safe state, I2C0 for the clock synthesizer, the PIO edge
// counter. Call first in setup().
void hw_init(void);

// The video standard for the clock synthesizer: 0 PAL, 1 NTSC.
void hw_set_standard(int standard);
int hw_standard(void);
// The expected PHI0 of a standard, from Compact64Clock.
uint32_t hw_phi0_hz(int standard);

// Starts the rail watch: sv_watch_tick(sv) every SV_WATCH_TICK_US from a
// timer interrupt on this core. Call after sv_init().
void hw_watch_start(sv_t *sv);

// A fault on core 1 stopped the virtual drive (#111, #132).
bool hw_core1_faulted(void);

// Starts the hardware watchdog (HW_WATCHDOG_MS); a watchdog reset returns
// GPIO2 to its reset state, which switches the rails off. Feed it once per
// pass of the main loop.
void hw_watchdog_start(void);
void hw_watchdog_feed(void);

// USB serial output that never blocks for long: a line goes out whole, if
// the host takes it within HW_REPLY_WAIT_MS; otherwise it is dropped and
// counted. Once a line has been dropped, the next ones are dropped at once
// until the host reads again. Event lines (sv_hw_log) never wait.
#if defined(__GNUC__)
__attribute__((format(printf, 1, 2)))
#endif
void hw_printf(const char *fmt, ...);
// Lines dropped because the host did not read.
uint32_t hw_usb_dropped(void);

// Asks the controllers in `run` (SV_RUN_...) over the I2C link as the
// start-up does and prints the result; the details are event lines.
void hw_ask_controllers(uint8_t run, bool stubs);

// For other users of the link on I2C0 (launch_hw.cpp). After a failed
// transfer with the SDK's result n: frees the bus if it is stuck, and counts
// and logs that (link_bus.h). After a good read: the address answers again.
void hw_link_failed(uint8_t addr, int n);
void hw_link_good(uint8_t addr);

// Asks U1401 to clear its RAM (#88), waits at most timeout_ms and prints the
// result. Only while the C64 does not run.
void hw_clear_ram_now(uint32_t timeout_ms);

// Prints the last event lines over USB serial.
void hw_print_log(void);

// U301's loader (#86, #257), for `status`.
typedef struct {
    const char *build_id;     // of the embedded u301.bin: the first 16 hex digits of its SHA-256
    bool cdone;               // now
    uint32_t loads, failures; // since start
    unsigned attempts_failed; // in the last load
    uint32_t load_us;         // the last attempt
    const char *status;       // of the last attempt, or "none"
} hw_u301_info_t;
void hw_u301_info(hw_u301_info_t *info);

// The settings in flash (#111, settings.c): load at start (the defaults if
// there is no good copy), save (0, or negative on an error; the caller
// checks sv_flash_write_allowed() first), and where the copy in use is.
void hw_settings_load(sv_settings_t *s);
int hw_settings_save(const sv_settings_t *s);
void hw_settings_info(int *slot, uint32_t *seq);

#endif
