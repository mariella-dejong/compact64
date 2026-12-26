// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host stand-in for the Pico SDK's hardware/i2c.h: only what
// firmware/libraries/Compact64Clock uses. clock_test.c implements it.

#ifndef STUB_HARDWARE_I2C_H
#define STUB_HARDWARE_I2C_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

typedef struct i2c_inst i2c_inst_t;

unsigned i2c_init(i2c_inst_t *i2c, unsigned baud);
int i2c_write_timeout_us(i2c_inst_t *i2c, uint8_t addr, const uint8_t *src, size_t len, bool nostop,
                         unsigned timeout_us);
int i2c_read_timeout_us(i2c_inst_t *i2c, uint8_t addr, uint8_t *dst, size_t len, bool nostop, unsigned timeout_us);

#endif
