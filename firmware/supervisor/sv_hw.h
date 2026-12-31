// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The hardware behind the start-up state machine (startup.c). The sketch
// implements it in hw.c; the host tests in tools/supervisor/test have a
// model of the board instead.

#ifndef SV_HW_H
#define SV_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "startup.h"

#ifdef __cplusplus
extern "C" {
#endif

uint32_t sv_hw_now_ms(void);
void sv_hw_set(sv_out_t out, bool level);
bool sv_hw_get(sv_in_t in);
// Whether ~RESET has fallen since the last call with `clear` true, by the
// hardware's own memory: also when it is high again (#373). It remembers
// every falling edge, the supervisor's own too. With `clear` false it only
// looks. Look here first and at SV_IN_RESET_LINE afterwards: a pulse that
// begins in between is then low, or remembered for the next look.
bool sv_hw_reset_fell(bool clear);
// Rising edges on SV_IN_PHI0 or SV_IN_PHI2 within window_us (blocks).
uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us);

// Clock synthesizer (Compact64Clock): program `standard` with the outputs
// disabled, and verify; enable or disable the outputs.
sv_result_t sv_hw_clock_program(int standard);
// The video standard for this start-up and the PHI0 expected with it (#156),
// asked before the clock synthesizer is programmed. It may read the SD card,
// up to about 1.5 s with a slow one. Whatever it leaves alone stays as it was.
void sv_hw_standard(int *standard, uint32_t *phi0_hz);
sv_result_t sv_hw_clock_outputs(bool on);

// Hooks. Those for pieces that come later return SV_SKIP until done.
// Load U301's configuration over SPI1, with its retries (#86).
sv_result_t sv_hw_u301_load(void);
// The controllers report ready over I2C (#229): SV_PENDING while waiting;
// on SV_FAIL or a timeout *which is the one not ready: 1 U1401, 2 CIA 1,
// 3 CIA 2. Only those in `run` (SV_RUN_...) run, so only they are asked.
sv_result_t sv_hw_controllers_ready(uint8_t run, unsigned *which);
// ROM images present and valid, and no stubs unless `stubs` (#52); *which: 1 BASIC, 2 KERNAL, 3 character ROM,
// 0 no proper answer from U1401. Asked only while U1401 runs, after the version
// check: an older firmware does not have the answer.
sv_result_t sv_hw_rom_check(bool stubs, unsigned *which);
// Firmware of the controllers in `run` up to date (#53); *which as for readiness.
sv_result_t sv_hw_version_check(uint8_t run, unsigned *which);
// Tells the CIA controllers in `run` the video standard (sv_config_t), for
// their TOD clocks (#293). It logs a controller that does not take it; the
// start-up goes on, as only the TOD clocks would be wrong.
void sv_hw_controller_settings(uint8_t run, int standard);

// Cold reset (#88): U1401 sets its RAM and colour RAM to the contents it
// has after its own power-on, while ~RESET is held low, so that nothing
// survives (programs that hook the reset through "CBM80" at $8004, for
// example). Over the I2C link (#229). The first call has start true, then
// it is polled with start false: SV_PENDING while U1401 works, SV_PASS once
// done, SV_FAIL on an error, SV_SKIP while U1401 does not run. U1401 must keep
// serving the VIC-II while it clears, and needs well under clear_ram_timeout_ms.
// left_ms: ~RESET stays low for at least so long from now on; no request may
// go out so late that U1401 could still clear after that.
sv_result_t sv_hw_clear_ram(bool start, uint32_t left_ms);

// A counter that changes on every bit of activity worth showing on ACT:
// bytes of the virtual drive (#99), later SD card access (#96).
uint32_t sv_hw_activity(void);

// Why the supervisor started (only called once, by sv_init()).
sv_boot_reason_t sv_hw_boot_reason(void);

// One line of the event log (USB serial on the board), without newline.
void sv_hw_log(const char *line);

#ifdef __cplusplus
}
#endif

#endif
