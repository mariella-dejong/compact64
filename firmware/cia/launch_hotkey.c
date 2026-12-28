// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The launcher hotkey (#12, #97), see launch_hotkey.h.

#include "launch_hotkey.h"

void launch_hotkey_init(launch_hotkey_t *h) {
    h->down = false;
    h->presses = 0;
}

bool launch_hotkey_report(launch_hotkey_t *h, const uint8_t *report, size_t len) {
    if (len < 2) {
        return false;
    }
    const size_t end = len < 8 ? len : 8;
    bool key = false;
    for (size_t i = 2; i < end; i++) {
        if (report[i] >= 0x01 && report[i] <= 0x03) {
            return false;  // phantom state: keep what was down
        }
        if (report[i] == LAUNCH_HOTKEY_USAGE) {
            key = true;
        }
    }
    const bool down = key && (report[0] & LAUNCH_HOTKEY_MODS);
    const bool fired = down && !h->down;
    h->down = down;
    if (fired) {
        h->presses++;
    }
    return fired;
}

void launch_hotkey_unplug(launch_hotkey_t *h) {
    h->down = false;
}

bool launch_hotkeys_report(launch_hotkeys_t *all, unsigned instance, const uint8_t *report, size_t len) {
    return instance < LAUNCH_HOTKEY_INSTANCES && launch_hotkey_report(&all->h[instance], report, len);
}

void launch_hotkeys_unplug(launch_hotkeys_t *all, unsigned instance) {
    if (instance < LAUNCH_HOTKEY_INSTANCES) {
        launch_hotkey_unplug(&all->h[instance]);
    }
}
