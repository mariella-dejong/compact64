// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card slot J1302 on the supervisor (U1301), in SPI mode (main board
// README, SD card slot): SPI0 SCK on GPIO34 (through R1316, 33 Ohm, to
// CLK), TX on GPIO35 (CMD), RX on GPIO36 (DAT0), chip select on GPIO39
// (DAT3) as a plain GPIO, card detect on GPIO33. R1317 to R1322 (10k) pull
// CMD, DAT0 to DAT3 and SD_DET up, so the internal pulls stay off.
// GPIO37 and GPIO38 (DAT1, DAT2) are left as inputs.
//
// Card detect: the switch connects SD_DET to the shell (ground). Whether it
// closes or opens when a card goes in is not in the socket's drawing; this
// assumes it closes (low = card in), the usual case. Check on the
// prototype (README, SD card slot) and change C64SD_DET_CARD_LEVEL if not.

#ifndef C64SD_RP2350_H
#define C64SD_RP2350_H

#include <stdbool.h>

#include "c64sd_card.h"

#ifdef __cplusplus
extern "C" {
#endif

#define C64SD_GPIO_DET 33
#define C64SD_GPIO_SCK 34
#define C64SD_GPIO_CMD 35  // SPI0 TX, MOSI
#define C64SD_GPIO_DAT0 36 // SPI0 RX, MISO
#define C64SD_GPIO_DAT1 37
#define C64SD_GPIO_DAT2 38
#define C64SD_GPIO_DAT3 39 // chip select
#ifndef C64SD_DET_CARD_LEVEL
#define C64SD_DET_CARD_LEVEL 0  // SD_DET level with a card in
#endif

// Sets up SPI0 and the pins and fills in bus. CS stays high (not selected).
void c64sd_rp2350_init(c64sd_bus_t *bus);

// The card-detect switch now (not debounced, see c64sd_detect.h).
bool c64sd_rp2350_card_in(void);

#ifdef __cplusplus
}
#endif

#endif
