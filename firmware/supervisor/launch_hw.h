// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the launcher service (launch.h): the I2C transport to
// U1401 on I2C0, and the SD card (Compact64Sd) on SPI0.

#ifndef LAUNCH_HW_H
#define LAUNCH_HW_H

#include <stdint.h>

#include "launch.h"

#ifdef __cplusplus
extern "C" {
#endif

void launch_hw_init(void);
// Transport over I2C0 (set up by hw_init(), 400 kHz) to U1401.
extern const ul_link_t launch_hw_link;
// The mount hook: starts and mounts the card if it is not mounted yet.
// Called with the card's lock held.
FRESULT launch_hw_mount(void *ctx);
// The other card hooks of launch_config_t (launch_card.h).
void launch_hw_card_failed(void *ctx);
uint32_t launch_hw_card_generation(void *ctx);
// From the main loop: card detect; a card that is taken out is unmounted.
void launch_hw_poll(uint32_t now_ms);
bool launch_hw_mounted(void);

#ifdef __cplusplus
}
#endif

#endif
