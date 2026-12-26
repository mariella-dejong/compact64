// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host stand-in for the Pico SDK's pico/time.h: a simulated clock, which
// clock_test.c advances.

#ifndef STUB_PICO_TIME_H
#define STUB_PICO_TIME_H

#include <stdint.h>

uint32_t time_us_32(void);
void sleep_us(uint64_t us);

#endif
