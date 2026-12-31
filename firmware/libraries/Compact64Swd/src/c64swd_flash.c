// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See c64swd_flash.h.

#include "c64swd_flash.h"

#include <string.h>

#define START_MS 200u     // the program sets up the flash
#define COMMAND_MS 3000u  // erasing a sector can take 400 ms, and the chip runs on its slow start-up clock
#define TRIES 3u          // of a transfer, or of a sector that arrived wrong

#define FIELD(name) (SWF_MAILBOX + (uint32_t)offsetof(swf_mailbox_t, name))

const char *c64swd_flash_error_name(c64swd_flash_error_t e) {
    static const char *const names[] = {"ok",        "wrong size", "image not readable", "SWD error", "program stopped",
                                        "flash error",
                                        "under way"};
    return (unsigned)e < sizeof(names) / sizeof(names[0]) ? names[e] : "?";
}

static uint32_t ms(const c64swd_flash_t *f) { return f->swd->pins.millis(f->swd->pins.ctx); }

static c64swd_flash_error_t link(c64swd_flash_t *f, c64swd_error_t e) {
    f->link = e;
    return e ? C64SWD_FLASH_LINK : C64SWD_FLASH_OK;
}

// RAM can be written and read again as often as needed.
static c64swd_flash_error_t put(c64swd_flash_t *f, uint32_t addr, const uint32_t *words, size_t n) {
    c64swd_error_t e = C64SWD_OK;
    for (unsigned i = 0; i < TRIES; i++) {
        e = c64swd_write(f->swd, addr, words, n);
        if (!e) {
            break;
        }
    }
    return link(f, e);
}

static c64swd_flash_error_t get(c64swd_flash_t *f, uint32_t addr, uint32_t *words, size_t n) {
    c64swd_error_t e = C64SWD_OK;
    for (unsigned i = 0; i < TRIES; i++) {
        e = c64swd_read(f->swd, addr, words, n);
        if (!e) {
            break;
        }
    }
    return link(f, e);
}

// Until the word at `addr` is `want`.
static c64swd_flash_error_t wait(c64swd_flash_t *f, uint32_t addr, uint32_t want, uint32_t limit_ms) {
    const uint32_t t0 = ms(f);
    for (;;) {
        uint32_t v;
        c64swd_flash_error_t e = get(f, addr, &v, 1);
        if (e || v == want) {
            return e;
        }
        bool stopped;
        e = link(f, c64swd_stopped(f->swd, 0, &stopped));
        if (e) {
            return e;
        }
        if (stopped || ms(f) - t0 >= limit_ms) {
            return C64SWD_FLASH_PROGRAM;
        }
    }
}

c64swd_flash_error_t c64swd_flash_begin(c64swd_flash_t *f, c64swd_t *swd, const uint32_t *program, uint32_t words) {
    *f = (c64swd_flash_t){.swd = swd};
    if (words == 0 || words > SWF_CODE_SIZE / 4u) {
        return C64SWD_FLASH_PROGRAM;
    }
    c64swd_error_t s = c64swd_connect(swd);
    if (!s) {
        s = c64swd_rescue(swd);
    }
    if (!s) {
        s = c64swd_halt(swd, 0);
    }
    if (!s) {
        s = c64swd_halt(swd, 1);
    }
    c64swd_flash_error_t e = link(f, s);
    static const swf_mailbox_t empty;
    if (!e) {
        e = put(f, SWF_CODE, program, words);
    }
    for (uint32_t i = 0; i < words && !e; i += 64) {
        uint32_t back[64];
        const uint32_t n = words - i < 64 ? words - i : 64;
        e = get(f, SWF_CODE + 4u * i, back, n);
        if (!e && memcmp(back, program + i, 4u * n)) {
            e = C64SWD_FLASH_PROGRAM;
        }
    }
    if (!e) {
        e = put(f, SWF_MAILBOX, (const uint32_t *)&empty, sizeof(empty) / 4u);
    }
    if (!e) {
        e = link(f, c64swd_start(swd, 0, SWF_CODE, SWF_STACK_TOP));
    }
    if (!e) {
        e = wait(f, FIELD(ready), SWF_READY, START_MS);
        if (e == C64SWD_FLASH_PROGRAM && !get(f, FIELD(result), &f->result, 1) && f->result) {
            e = C64SWD_FLASH_CHIP;
        }
    }
    return e;
}

static c64swd_flash_error_t command(c64swd_flash_t *f, uint32_t what, uint32_t addr, uint32_t crc) {
    const uint32_t c[3] = {what, addr, crc};
    f->addr = addr;
    f->seq++;
    c64swd_flash_error_t e = put(f, FIELD(command), c, 3);
    if (!e) {
        e = put(f, FIELD(seq), &f->seq, 1);
    }
    if (!e) {
        e = wait(f, FIELD(done), f->seq, COMMAND_MS);
    }
    if (!e) {
        e = get(f, FIELD(result), &f->result, 1);
    }
    return e ? e : f->result == SWF_OK ? C64SWD_FLASH_OK : C64SWD_FLASH_CHIP;
}

static c64swd_flash_error_t sector(c64swd_flash_t *f, const c64swd_image_t *image, uint32_t addr) {
    static uint32_t buf[SWF_SECTOR / 4u];
    const uint32_t left = image->size - addr, n = left < SWF_SECTOR ? left : SWF_SECTOR;
    memset(buf, 0xFF, sizeof(buf));
    f->addr = addr;
    if (!image->read(image->ctx, addr, buf, n)) {
        return C64SWD_FLASH_SOURCE;
    }
    const uint32_t crc = swf_crc(buf, SWF_SECTOR / 4u);
    c64swd_flash_error_t e = C64SWD_FLASH_OK;
    for (unsigned i = 0; i < TRIES; i++) {
        e = put(f, SWF_BUFFER, buf, SWF_SECTOR / 4u);
        if (!e) {
            e = command(f, SWF_WRITE, addr, crc);
        }
        if (e != C64SWD_FLASH_CHIP || f->result != SWF_BAD_CRC) {
            break;
        }
    }
    return e;
}

c64swd_flash_error_t c64swd_flash_start(c64swd_flash_t *f, const c64swd_image_t *image) {
    if (image->size == 0 || image->size > SWF_FLASH_SIZE) {
        return C64SWD_FLASH_SIZE;
    }
    f->next = SWF_SECTOR;
    return command(f, SWF_ERASE, 0, 0);
}

c64swd_flash_error_t c64swd_flash_step(c64swd_flash_t *f, const c64swd_image_t *image) {
    const bool last = f->next >= image->size;
    const c64swd_flash_error_t e = sector(f, image, last ? 0 : f->next);
    if (e) {
        return e;
    }
    if (image->progress) {
        image->progress(image->ctx, last ? image->size : f->next);
    }
    f->next += SWF_SECTOR;
    return last ? C64SWD_FLASH_OK : C64SWD_FLASH_PENDING;
}

c64swd_flash_error_t c64swd_flash_write(c64swd_flash_t *f, const c64swd_image_t *image) {
    c64swd_flash_error_t e = c64swd_flash_start(f, image);
    if (!e) {
        do {
            e = c64swd_flash_step(f, image);
        } while (e == C64SWD_FLASH_PENDING);
    }
    return e;
}

void c64swd_flash_end(c64swd_flash_t *f) { c64swd_release(f->swd); }
