// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Set-up and helpers of the supervisor's hardware layer (hw.cpp), for the
// sketch. The state machine itself only uses sv_hw.h.

#ifndef SV_HW_BOARD_H
#define SV_HW_BOARD_H

#include <stdint.h>

// Pins into the safe state, I2C0 for the clock synthesizer, the PIO edge
// counter. Call first in setup().
void hw_init(void);

// The video standard for the clock synthesizer: 0 PAL, 1 NTSC.
void hw_set_standard(int standard);
int hw_standard(void);
// The expected PHI0 of a standard, from Compact64Clock.
uint32_t hw_phi0_hz(int standard);

// Prints the last event lines over USB serial.
void hw_print_log(void);

#endif
