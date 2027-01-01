// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See usb_card.h.

#include "usb_card.h"

#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"

// FatFs lets go of the card before c64msc hears of it (launch_card_lend()),
// and gets it back after c64msc has forgotten it, so both hooks have nothing
// to do.
static bool release(void *ctx, bool forced) {
    (void)ctx;
    (void)forced;
    return true;
}

static void acquire(void *ctx, const c64sd_blockdev_t *dev) {
    (void)ctx;
    (void)dev;
}

void usb_card_init(usb_card_t *u, launch_card_t *card, const c64msc_hooks_t *hooks, void (*log)(const char *line)) {
    memset(u, 0, sizeof(*u));
    u->card = card;
    u->log = log;
    c64msc_hooks_t h = *hooks;
    h.release = release;
    h.acquire = acquire;
    c64msc_init(&u->msc, &h);
    c64msc_allow(&u->msc, false);
}

static void lend(usb_card_t *u) {
    if (!c64sd_lock_try()) {
        return;  // the other core reads it: at the next call
    }
    const c64sd_blockdev_t *dev = launch_card_lend(u->card);
    c64sd_unlock();
    if (dev) {
        c64msc_card(&u->msc, dev);
    } else {
        u->failed = true;
        u->log("usb: the SD card does not start");
    }
}

// Back to the firmware. c64msc lets go first, so that the USB side cannot
// be using the card meanwhile.
static void take(usb_card_t *u) {
    if (!c64sd_lock_try()) {
        return;
    }
    c64msc_card(&u->msc, NULL);
    (void)c64msc_poll(&u->msc);
    launch_card_take(u->card);
    c64sd_unlock();
}

void usb_card_step(usb_card_t *u, bool offer, bool attached) {
    launch_card_t *const c = u->card;
    if (!offer || !attached) {
        u->failed = false;  // the next `usb on`, or the cable, tries again
    }
    if (!c->card_in()) {
        u->failed = false;
        if (c->lent) {
            take(u);
        }
    } else if (offer && attached && !c->lent && !u->failed) {
        lend(u);
    }
    c64msc_host(&u->msc, attached);
    c64msc_allow(&u->msc, offer);
    const c64msc_owner_t owner = c64msc_poll(&u->msc);
    if ((owner == C64MSC_USB) != (u->logged == C64MSC_USB)) {
        u->log(owner == C64MSC_USB ? "usb: the PC has the SD card" : "usb: the PC has let go of the SD card");
    }
    u->logged = owner;
    if (c->lent && !offer && owner != C64MSC_USB) {
        take(u);
    }
}

bool usb_card_keeps_off(const usb_card_t *u) { return u->card->lent; }

bool usb_card_pc_holds(const usb_card_t *u) { return c64msc_pc_holds(&u->msc); }

void usb_card_force(usb_card_t *u) { c64msc_take_back(&u->msc); }
