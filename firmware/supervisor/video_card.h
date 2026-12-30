// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The video standard from the settings file on the SD card (#156, #96):
// `video = PAL` or `video = NTSC` in /compact64.ini (c64set.h). Read at
// every start-up, before the clock synthesizer is programmed. Plain C, so
// that the host test (tools/supervisor/test/video_card_test.c) runs it with
// a model of the card.

#ifndef VIDEO_CARD_H
#define VIDEO_CARD_H

#include <stdint.h>

#include "c64set.h"
#include "fatfs/ff.h"

#ifdef __cplusplus
extern "C" {
#endif

// The card, as in drive_card.h: called with its lock held.
typedef struct {
    void *ctx;
    FRESULT (*mount)(void *ctx);
    void (*card_failed)(void *ctx);  // after a disk error: start the card again at its next use
    uint32_t lock_ms;                // the longest wait for the lock, well below the watchdog's time
} video_card_t;

typedef enum {
    VIDEO_CARD_SET = 0,  // the file says PAL or NTSC; every other result leaves *video alone
    VIDEO_CARD_NONE,     // no card, or it does not start
    VIDEO_CARD_BUSY,     // the other core or a PC has it
    VIDEO_CARD_NO_FILE,
    VIDEO_CARD_NO_LINE,  // no "video" line in the file
    VIDEO_CARD_INVALID,  // it says something other than PAL or NTSC
    VIDEO_CARD_TOO_BIG,  // more than C64SET_MAX_SIZE bytes: not a settings file
    VIDEO_CARD_ERROR,    // the card or its file system cannot be read
} video_card_result_t;

video_card_result_t video_card_read(const video_card_t *c, c64set_video_t *video);
// For the log.
const char *video_card_text(video_card_result_t r);

#ifdef __cplusplus
}
#endif

#endif
