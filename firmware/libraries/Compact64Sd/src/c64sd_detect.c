// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors

#include "c64sd_detect.h"

void c64sd_detect_init(c64sd_detect_t *d, uint32_t debounce_ms) {
    d->present = false;
    d->raw = false;
    d->started = false;
    d->since_ms = 0;
    d->debounce_ms = debounce_ms;
}

c64sd_detect_event_t c64sd_detect_update(c64sd_detect_t *d, bool raw_present, uint32_t now_ms) {
    if (!d->started) {
        d->started = true;
        d->raw = raw_present;
        d->since_ms = now_ms;
        d->present = raw_present;
        return raw_present ? C64SD_DETECT_INSERTED : C64SD_DETECT_NONE;
    }
    if (raw_present != d->raw) {
        d->raw = raw_present;
        d->since_ms = now_ms;
        return C64SD_DETECT_NONE;
    }
    // Unsigned difference: works across the wrap of the millisecond counter.
    if (raw_present != d->present && now_ms - d->since_ms >= d->debounce_ms) {
        d->present = raw_present;
        return raw_present ? C64SD_DETECT_INSERTED : C64SD_DETECT_REMOVED;
    }
    return C64SD_DETECT_NONE;
}
