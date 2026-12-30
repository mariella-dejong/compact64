// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card of the launcher service (launch.h): starting and mounting it
// on first use, unmounting it when it is taken out or fails, and a
// generation number that tells launch.c when a listing is from an earlier
// card. Plain C, on a c64sd_bus_t, so that the host test
// (tools/supervisor/test/launch_test.c) runs it against a model of the card;
// launch_hw.cpp has the board's bus and card detect.
//
// Watchdog. A card may take 1 s to start (ACMD41) and 500 ms to become
// ready after a command, longer than the supervisor's watchdog allows
// (HW_WATCHDOG_MS, whose reset switches the rails off). Every wait in
// c64sd_card.c looks at the bus's clock on each turn and has a limit, so
// the card is given a bus whose millis() also calls `keepalive`.

#ifndef LAUNCH_CARD_H
#define LAUNCH_CARD_H

#include <stdbool.h>
#include <stdint.h>

#include "c64sd_card.h"
#include "c64sd_detect.h"
#include "c64sd_disk.h"
#include "fatfs/ff.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    c64sd_bus_t raw;            // the bus as given
    c64sd_bus_t bus;            // the same with the keepalive in millis()
    bool (*card_in)(void);      // card detect, not debounced
    void (*keepalive)(void);    // feeds the watchdog
    // Called before the card is unmounted, with its lock held, to close
    // files that stay open (the Datasette's image, #100). NULL: none; set it
    // after launch_card_init().
    void (*unmounting)(void);
    c64sd_card_t card;
    c64sd_blockdev_t dev;
    c64sd_detect_t detect;
    FATFS fs;
    bool mounted;
    bool lent;                  // a PC has it (usb_card.h): no mount until launch_card_take()
    bool removed;               // taken out, not unmounted yet
    uint32_t generation;        // changes when the card is taken out, dropped or mounted
} launch_card_t;

// c must stay where it is afterwards (its bus points to it).
void launch_card_init(launch_card_t *c, const c64sd_bus_t *bus, bool (*card_in)(void), void (*keepalive)(void));
// Starts and mounts the card if it is not mounted. With the card's lock held.
FRESULT launch_card_mount(launch_card_t *c);
// Unmounts the card, so that the next launch_card_mount() starts it again:
// after a read error, which is also what a card swapped faster than the
// debounce time gives. With the card's lock held; `unmounting` closes the
// files that are open.
void launch_card_drop(launch_card_t *c);
// The same after a mount or a read that failed, but not while a PC has the
// card: then the failure is only that, and the card must be left alone.
void launch_card_failed(launch_card_t *c);
// For a PC (#96): unmounts the card and starts it afresh, with or without a
// file system on it. Until launch_card_take(), launch_card_mount() gives
// FR_NOT_READY. NULL if there is no card or it does not start. With the
// card's lock held and its files closed.
const c64sd_blockdev_t *launch_card_lend(launch_card_t *c);
// The PC has let go of it: the next mount starts it again. With the lock held.
void launch_card_take(launch_card_t *c);
// From the main loop: card detect. Does not wait for the card's lock; a
// card that is taken out is unmounted at once or at a later call.
void launch_card_poll(launch_card_t *c, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
