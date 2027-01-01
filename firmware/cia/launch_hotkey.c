// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The hotkeys on the USB keyboard (#12, #97, #99), see launch_hotkey.h.

#include "launch_hotkey.h"

void launch_hotkey_init(launch_hotkey_t *h) {
    h->down = 0;
    h->presses = 0;
}

uint8_t launch_hotkey_report(launch_hotkey_t *h, const uint8_t *report, size_t len) {
    if (len < 2) {
        return 0;
    }
    const size_t end = len < 8 ? len : 8;
    uint8_t keys = 0;
    for (size_t i = 2; i < end; i++) {
        if (report[i] >= 0x01 && report[i] <= 0x03) {
            return 0;  // phantom state: keep what was down
        }
        if (report[i] == LAUNCH_HOTKEY_USAGE) {
            keys |= LAUNCH_HOTKEY_LAUNCHER;
        }
        if (report[i] == LAUNCH_HOTKEY_SWAP_USAGE) {
            keys |= LAUNCH_HOTKEY_SWAP;
        }
    }
    const uint8_t down = (report[0] & LAUNCH_HOTKEY_MODS) ? keys : 0;
    const uint8_t fired = down & (uint8_t)~h->down;
    h->down = down;
    h->presses += (fired & 1u) + (fired >> 1);
    return fired;
}

void launch_hotkey_unplug(launch_hotkey_t *h) {
    h->down = 0;
}

uint8_t launch_hotkeys_report(launch_hotkeys_t *all, unsigned instance, const uint8_t *report, size_t len) {
    return instance < LAUNCH_HOTKEY_INSTANCES ? launch_hotkey_report(&all->h[instance], report, len) : 0;
}

void launch_hotkeys_unplug(launch_hotkeys_t *all, unsigned instance) {
    if (instance < LAUNCH_HOTKEY_INSTANCES) {
        launch_hotkey_unplug(&all->h[instance]);
    }
}
