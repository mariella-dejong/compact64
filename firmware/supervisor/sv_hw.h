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
// Rising edges on SV_IN_PHI0 or SV_IN_PHI2 within window_us (blocks).
uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us);

// Clock synthesizer (Compact64Clock): program `standard` with the outputs
// disabled, and verify; enable or disable the outputs.
sv_result_t sv_hw_clock_program(int standard);
sv_result_t sv_hw_clock_outputs(bool on);

// Hooks for pieces that come later. Each returns SV_SKIP until done.
// Load U301's configuration over SPI1, with its retries (#86).
sv_result_t sv_hw_u301_load(void);
// The controllers report ready over I2C (#229): SV_PENDING while waiting;
// on SV_FAIL or a timeout *which is the one not ready: 1 U1401, 2 CIA 1,
// 3 CIA 2.
sv_result_t sv_hw_controllers_ready(unsigned *which);
// ROM images present and valid (#52); *which: 1 BASIC, 2 KERNAL, 3 character ROM.
sv_result_t sv_hw_rom_check(unsigned *which);
// Firmware of the controllers up to date (#53); *which as for readiness.
sv_result_t sv_hw_version_check(unsigned *which);

// One line of the event log (USB serial on the board), without newline.
void sv_hw_log(const char *line);

#ifdef __cplusplus
}
#endif

#endif
