// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See video_card.h.

#include "video_card.h"

#include <stdbool.h>

#include "c64sd_lock.h"

static video_card_result_t failed(const video_card_t *c, FRESULT r) {
    if (r == FR_DISK_ERR || r == FR_NOT_READY) {
        c->card_failed(c->ctx);
    }
    return VIDEO_CARD_ERROR;
}

static video_card_result_t read_file(const video_card_t *c, c64set_video_t *video) {
    static char text[C64SET_MAX_SIZE];
    static FIL f;
    FRESULT r = c->mount(c->ctx);
    if (r != FR_OK) {
        // As mount() has it: no card, or one that does not answer.
        return r == FR_NOT_READY ? VIDEO_CARD_NONE : VIDEO_CARD_ERROR;
    }
    r = f_open(&f, C64SET_PATH, FA_READ);
    if (r == FR_NO_FILE) {
        return VIDEO_CARD_NO_FILE;
    }
    if (r != FR_OK) {
        return failed(c, r);
    }
    UINT n = 0;
    const bool too_big = f_size(&f) > sizeof(text);
    if (!too_big) {
        r = f_read(&f, text, sizeof(text), &n);
    }
    f_close(&f);
    if (too_big) {
        return VIDEO_CARD_TOO_BIG;
    }
    if (r != FR_OK) {
        return failed(c, r);
    }
    c64set_video_source_t source;
    const c64set_video_t v = c64set_video(text, n, &source);
    if (source == C64SET_VIDEO_DEFAULT) {
        return VIDEO_CARD_NO_LINE;
    }
    if (source != C64SET_VIDEO_SET) {
        return VIDEO_CARD_INVALID;
    }
    *video = v;
    return VIDEO_CARD_SET;
}

video_card_result_t video_card_read(const video_card_t *c, c64set_video_t *video) {
    if (!c64sd_lock_wait(c->lock_ms)) {
        return VIDEO_CARD_BUSY;
    }
    const video_card_result_t r = read_file(c, video);
    c64sd_unlock();
    return r;
}

const char *video_card_text(video_card_result_t r) {
    static const char *const text[] = {
        [VIDEO_CARD_SET] = "from " C64SET_PATH,
        [VIDEO_CARD_NONE] = "no SD card, or it does not start",
        [VIDEO_CARD_BUSY] = "SD card busy",
        [VIDEO_CARD_NO_FILE] = "no " C64SET_PATH,
        [VIDEO_CARD_NO_LINE] = "no video line in " C64SET_PATH,
        [VIDEO_CARD_INVALID] = "wrong video value in " C64SET_PATH,
        [VIDEO_CARD_TOO_BIG] = C64SET_PATH " is too big",
        [VIDEO_CARD_ERROR] = "SD card error",
    };
    return text[r];
}
