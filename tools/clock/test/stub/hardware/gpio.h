// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host stand-in for the Pico SDK's hardware/gpio.h: only what
// firmware/libraries/Compact64Clock uses. clock_test.c implements it.

#ifndef STUB_HARDWARE_GPIO_H
#define STUB_HARDWARE_GPIO_H

#include <stdbool.h>

#define GPIO_IN false
#define GPIO_OUT true
#define GPIO_FUNC_I2C 3

void gpio_init(unsigned gpio);
void gpio_set_function(unsigned gpio, int fn);
void gpio_pull_up(unsigned gpio);
void gpio_put(unsigned gpio, bool value);
void gpio_set_dir(unsigned gpio, bool out);
bool gpio_get(unsigned gpio);

#endif
