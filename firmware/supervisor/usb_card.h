// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card as a USB drive for a PC (#96) in the supervisor: only while
// the C64 is off (SV_OFF, the `usb on` command). Joins the handover of
// c64msc.h (Compact64Sd) to the card of launch_card.h. Plain C, so that the
// host test (tools/supervisor/test/usb_card_test.c) runs it with a model of
// the card; the USB side is Compact64SdUsb.
//
// A PC that has the card mounted keeps file system data in its memory, so
// the card is not taken from it: a start of the C64 waits
// (usb_card_keeps_off()) until the drive is ejected on the PC, the cable is
// pulled, or usb_card_force().

#ifndef USB_CARD_H
#define USB_CARD_H

#include <stdbool.h>
#include <stdint.h>

#include "c64msc.h"
#include "launch_card.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct {
    c64msc_t msc;
    launch_card_t *card;
    void (*log)(const char *line);
    bool failed;            // this card does not start: not tried again until it is taken out
    c64msc_owner_t logged;
} usb_card_t;

// `hooks` has millis and the lock from c64msc_usb_hooks(); this adds the rest.
void usb_card_init(usb_card_t *u, launch_card_t *card, const c64msc_hooks_t *hooks, void (*log)(const char *line));
// From the main loop, before launch_card_poll(). `offer`: the C64 is off and
// no start waits. `attached`: a PC is there (c64msc_usb_attached()).
void usb_card_step(usb_card_t *u, bool offer, bool attached);
// The card is not back yet: the C64 must stay off.
bool usb_card_keeps_off(const usb_card_t *u);
// A start waits because the PC has the drive mounted.
bool usb_card_pc_holds(const usb_card_t *u);
// Takes the card from the PC now, as if it was pulled out: what the PC has
// not written yet is lost. Only when the user asks for it.
void usb_card_force(usb_card_t *u);

#ifdef __cplusplus
}
#endif

#endif
