// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The board side of the virtual Datasette (tape.h, #100): the Compact64Tape
// deck on the cassette lines GPIO24 to GPIO27 (pins.h), PIO2, a free DMA
// channel on DMA_IRQ_1 of core 0, and the SD card of sd_hw.h.

#ifndef TAPE_HW_H
#define TAPE_HW_H

#include <stdbool.h>
#include <stdint.h>

#include "tape.h"

#ifdef __cplusplus
extern "C" {
#endif

// How long a flash write waits at most for the deck (tape_hw_flash_wait):
// two handovers of a KERNAL tape with the default ring.
#define TAPE_HW_FLASH_WAIT_MS 1200u

// Claims the PIO state machine and the DMA channel, on core 0. False if
// they are not free, or when built with COMPACT64_DATASETTE=0
// (Compact64Tape.h): then tape_hw() is NULL and the cassette lines stay
// inputs.
bool tape_hw_init(FRESULT (*mount)(void *ctx), void (*card_failed)(void *ctx),
                  bool (*c64_running)(void *ctx));
// The deck's service, or NULL without one.
sv_tape_t *tape_hw(void);
// The video standard of the C64 (0 PAL, 1 NTSC): only the timing
// C64TAPE_TARGET_CYCLES depends on it; the default plays in real time.
void tape_hw_set_standard(int standard);
// From the main loop, every pass.
void tape_hw_poll(void);
// The C64 has left `running` (sv_tape_c64_stopped()).
void tape_hw_c64_stopped(void);
// The card is going away: for sd_hw_on_unmount(), with the card's lock held.
void tape_hw_card_gone(void);
// The flash-write rule of #243. tape_hw_flash_ok() does not wait: a settings
// save that has to wait for the tape is done later, from the main loop.
// tape_hw_flash_wait() is for flash_begin() (hw.cpp): true once the deck plays
// on by itself for worst_us (SV_TAPE_ERASE_US or SV_TAPE_PROGRAM_US),
// waiting at most TAPE_HW_FLASH_WAIT_MS and feeding the watchdog; false:
// do not write now (a turbo tape is playing). True without a deck.
bool tape_hw_flash_ok(uint32_t worst_us);
bool tape_hw_flash_wait(uint32_t worst_us);

#ifdef __cplusplus
}
#endif

#endif
