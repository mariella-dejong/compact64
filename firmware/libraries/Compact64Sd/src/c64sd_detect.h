// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Debounce of the SD card's card-detect switch (#96). The caller samples
// the switch (SD_DET on GPIO33, c64sd_rp2350.h) and passes "card present"
// and the time in milliseconds; a change counts once the switch has stayed
// in its new position for debounce_ms. A push-push socket bounces when the
// card is pushed in and again when it springs out.

#ifndef C64SD_DETECT_H
#define C64SD_DETECT_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C64SD_DEBOUNCE_MS 50

typedef enum {
    C64SD_DETECT_NONE = 0,  // no change
    C64SD_DETECT_INSERTED,
    C64SD_DETECT_REMOVED,
} c64sd_detect_event_t;

typedef struct {
    bool present;       // debounced state
    bool raw;           // last sample
    bool started;
    uint32_t since_ms;  // when raw last changed
    uint32_t debounce_ms;
} c64sd_detect_t;

// The first update takes its sample as the state at once (a card that is
// in at power-up gives an INSERTED event).
void c64sd_detect_init(c64sd_detect_t *d, uint32_t debounce_ms);
c64sd_detect_event_t c64sd_detect_update(c64sd_detect_t *d, bool raw_present, uint32_t now_ms);

#ifdef __cplusplus
}
#endif

#endif
