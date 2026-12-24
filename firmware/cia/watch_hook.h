// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA 1 with the USB host: the port pin watcher's hook (cia_bus_watch_hook).
// In a header of its own so that tools/cia/test/usbhost.cpp runs it too.

#ifndef WATCH_HOOK_H
#define WATCH_HOOK_H

#include "board.h"
#include "usb_host.h"
#include "usb_keys.h"

// Every cia_bus_hook_us (1 ms) in the high half of PHI2: the USB host, and
// what its reports ask for: the pulse of RESTORE (#92) and new keys in the
// matrix (#12). The pulse comes first and has a call for itself, so that the
// other work never makes it longer; so has each step of the keys. In
// SCRATCH_Y, with the watcher.
static uint32_t __attribute__((noinline, section(".scratch_y.watch_hook"))) watch_hook(void) {
    if (board_restore_busy()) {
        const uint32_t wait = board_restore_turn();
        if (wait) {
            return wait;
        }
    }
    if (usb_keys_work) {
        const uint32_t wait = usb_keys_turn();
        if (wait) {
            return wait;
        }
    }
    usb_host_hook();
    return 0;
}

#endif
