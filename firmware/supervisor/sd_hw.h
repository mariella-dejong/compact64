// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's one SD card on the board: SPI0 and the card detect
// (Compact64Sd) behind launch_card.h, for everything on core 0 that reads
// the card. There must be only one launch_card_t, as FatFs has one drive.
// Its first user is the virtual drive (drive_card.h, #99).

#ifndef SD_HW_H
#define SD_HW_H

#include <stdint.h>

#include "fatfs/ff.h"
#include "launch_card.h"

// Sets up SPI0 and the pins; the card itself is started at the first mount.
// `service` is called again and again while the card is waited for (up to
// 1 s when it starts): it feeds the watchdog and may run the state machine,
// but must not use the card, and should take well under the card's timeouts
// (100 ms).
void sd_hw_init(void (*service)(void));

// `unmounting` is called before the card is unmounted, with its lock held:
// it closes the files that stay open (the Datasette's image, #100).
void sd_hw_on_unmount(void (*unmounting)(void));

// The hooks of drive_card.h, with the card's lock held.
FRESULT sd_hw_mount(void *ctx);
void sd_hw_card_failed(void *ctx);
uint32_t sd_hw_card_generation(void *ctx);
bool sd_hw_card_in(void *ctx);

// The card itself, for usb_card.h.
launch_card_t *sd_hw_card(void);

// From the main loop: card detect; a card that is taken out is unmounted.
void sd_hw_poll(uint32_t now_ms);
bool sd_hw_mounted(void);

#endif
