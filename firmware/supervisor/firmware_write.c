// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See firmware_write.h.

#include "firmware_write.h"

#include <c64fwtag.h>
#include <c64versions.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64sd_lock.h"

static const struct {
    const char *name;
    uint8_t major, minor;
    uint16_t min_mhz;
} units[FW_UNITS] = {{"u1401", U1401_VERSION_MAJOR, U1401_VERSION_MINOR, U1401_MIN_MHZ},
                     {"cia1", CIA_VERSION_MAJOR, CIA_VERSION_MINOR, CIA_MIN_MHZ},
                     {"cia2", CIA_VERSION_MAJOR, CIA_VERSION_MINOR, CIA_MIN_MHZ}};

// The start of an RP2350 image: the vector table (stack in RAM, reset vector
// in flash), and the first marker of a boot ROM block within the first 4 KB
// (datasheet, 5.9).
#define BLOCK_START 0xFFFFDED3u
#define TAG_MAX ((uint32_t)C64FWTAG_MAX)

static void result(fw_t *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void result(fw_t *w, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(w->result, sizeof(w->result), fmt, ap);
    va_end(ap);
}

static void enter(fw_t *w, fw_state_t s, uint32_t now) {
    w->state = s;
    w->t_state = now;
}

void fw_init(fw_t *w, const fw_config_t *cfg) {
    memset(w, 0, sizeof(*w));
    w->cfg = *cfg;
    result(w, "-");
}

bool fw_busy(const fw_t *w) {
    return w->state != FW_IDLE;
}

const char *fw_state_name(const fw_t *w) {
    static const char *const names[] = {"idle", "start", "write"};
    return names[w->state];
}

const char *fw_unit_name(fw_unit_t unit) {
    return units[unit].name;
}

bool fw_parse_unit(const char *name, size_t len, fw_unit_t *unit) {
    for (unsigned i = 0; i < FW_UNITS; i++) {
        if (strlen(units[i].name) == len && !memcmp(name, units[i].name, len)) {
            *unit = (fw_unit_t)i;
            return true;
        }
    }
    return false;
}

// `n` bytes at `at`, with the card's lock for just this read.
static FRESULT read_at(fw_t *w, uint32_t at, void *buf, uint32_t n, uint32_t *size) {
    static FIL f;
    w->cfg.keepalive(w->cfg.ctx);
    if (!c64sd_lock_wait(w->cfg.lock_ms)) {
        return FR_LOCKED;
    }
    FRESULT r = w->cfg.mount(w->cfg.ctx);
    if (r == FR_OK) {
        r = f_open(&f, w->path, FA_READ);
    }
    if (r == FR_OK) {
        UINT got = 0;
        const uint32_t s = (uint32_t)f_size(&f);
        const uint32_t want = at >= s ? 0 : s - at < n ? s - at : n;
        r = f_lseek(&f, at);
        if (r == FR_OK) {
            r = f_read(&f, buf, want, &got);
        }
        if (r == FR_OK && (got != want || (!size && want != n))) {
            r = FR_DISK_ERR;  // shorter than when it was checked
        }
        if (size) {
            *size = s;
        }
        f_close(&f);
    }
    if (r == FR_DISK_ERR || r == FR_NOT_READY) {
        w->cfg.card_failed(w->cfg.ctx);
    }
    c64sd_unlock();
    w->cfg.keepalive(w->cfg.ctx);
    return r;
}

static bool image_read(void *ctx, uint32_t offset, void *buf, uint32_t n) {
    return read_at(ctx, offset, buf, n, NULL) == FR_OK;
}

static void image_progress(void *ctx, uint32_t done) {
    ((fw_t *)ctx)->written = done;
}

static c64swd_image_t image(fw_t *w) {
    return (c64swd_image_t){w, w->size, image_read, image_progress};
}

typedef struct {
    char unit[8];
    unsigned major, minor;
    char target[8];  // "board" or "bench"; empty: an image from before #386
    unsigned long hz;
} tag_t;

// The tag (c64fwtag.h) in `text`, which ends in a zero.
static bool parse_tag(const char *text, tag_t *t) {
    int end = 0;
    if (sscanf(text, C64FWTAG_START "%7[a-z0-9]:%3u.%3u;%n", t->unit, &t->major, &t->minor, &end) != 3 || !end) {
        return false;
    }
    text += end;
    end = 0;
    // F_CPU is a long constant in Arduino-Pico, so its text ends in an L.
    if (sscanf(text, "%7[a-z],%9lu%n", t->target, &t->hz, &end) != 2 || !end ||
        text[end + (text[end] == 'L')] != ';') {
        t->target[0] = '\0';
        t->hz = 0;
    }
    return true;
}

// Looks for the tag in the buffer: the last sector's end, then the new bytes.
typedef struct {
    char tail[TAG_MAX + SWF_SECTOR + 1];
    uint32_t len;
    bool found;
    tag_t tag;
} tag_search_t;

// `last`: no more bytes follow. Before that, a tag whose end may be missing
// waits for the next call.
static void search(tag_search_t *t, const void *data, uint32_t n, bool last) {
    const uint32_t keep = t->len < TAG_MAX ? t->len : TAG_MAX;
    memmove(t->tail, t->tail + t->len - keep, keep);
    memcpy(t->tail + keep, data, n);
    t->len = keep + n;
    t->tail[t->len] = '\0';
    static const char start[] = C64FWTAG_START;
    for (uint32_t i = 0; i + (last ? sizeof(start) - 1 : TAG_MAX) <= t->len && !t->found; i++) {
        if (t->tail[i] == start[0] && !memcmp(t->tail + i, start, sizeof(start) - 1)) {
            t->found = parse_tag(t->tail + i, &t->tag);
        }
    }
}

static bool check_file(fw_t *w) {
    static tag_search_t t;
    memset(&t, 0, sizeof(t));
    const tag_t *const tag = &t.tag;
    bool block = false;
    w->size = 1;
    for (uint32_t at = 0; at < w->size; at += SWF_SECTOR) {
        const FRESULT r = read_at(w, at, w->buf, SWF_SECTOR, &w->size);
        if (r == FR_LOCKED) {
            result(w, "the SD card is busy");
            return false;
        }
        if (r == FR_NO_FILE || r == FR_NO_PATH || r == FR_INVALID_NAME) {
            result(w, "no such file on the SD card");
            return false;
        }
        if (r != FR_OK) {
            result(w, "the SD card cannot be read (error %d)", (int)r);
            return false;
        }
        if (w->size < SWF_SECTOR || w->size > SWF_FLASH_SIZE) {
            result(w, "the file has %lu bytes: no firmware image", (unsigned long)w->size);
            return false;
        }
        const uint32_t n = w->size - at < SWF_SECTOR ? w->size - at : SWF_SECTOR;
        if (at == 0) {
            for (unsigned i = 0; i < SWF_SECTOR / 4u; i++) {
                block |= w->buf[i] == BLOCK_START;
            }
            if (!block || w->buf[0] >> 20 != 0x200u || w->buf[1] - 0x10000000u >= w->size) {
                result(w, "no RP2350 image (use the .bin file)");
                return false;
            }
        }
        search(&t, w->buf, n, at + n >= w->size);
    }
    const char *const name = units[w->unit].name;
    const unsigned mhz = (unsigned)(tag->hz / 1000000u);
    if (!t.found) {
        result(w, "no Compact 64 firmware, or one from before #343");
    } else if (strcmp(tag->unit, name)) {
        result(w, "this firmware is for %s, not %s", tag->unit, name);
    } else if (tag->major != units[w->unit].major || tag->minor < units[w->unit].minor) {
        // The start-up would refuse it (#53), and what follows (#386).
        result(w, "version %u.%u does not fit this supervisor, which needs %u.%u", tag->major, tag->minor,
               units[w->unit].major, units[w->unit].minor);
    } else if (!tag->target[0]) {
        result(w, "this firmware does not say what it was built for");
    } else if (strcmp(tag->target, "board")) {
        result(w, "this is a %s build, not one for the main board", tag->target);
    } else if (mhz < units[w->unit].min_mhz) {
        result(w, "this firmware was built for %u MHz, %s needs at least %u", mhz, name, units[w->unit].min_mhz);
    } else {
        char line[96];
        snprintf(line, sizeof(line), "firmware write: %s version %u.%u for %u MHz, %lu bytes", name, tag->major,
                 tag->minor, mhz, (unsigned long)w->size);
        w->cfg.log(w->cfg.ctx, line);
        return true;
    }
    return false;
}

bool fw_begin(fw_t *w, fw_unit_t unit, const char *path, uint32_t now) {
    if (fw_busy(w)) {
        return false;
    }
    w->unit = unit;
    w->written = 0;
    const int n = path && *path ? snprintf(w->path, sizeof(w->path), "%s", path)
                                : snprintf(w->path, sizeof(w->path), FW_FOLDER "/%s.bin", units[unit].name);
    if (n < 0 || (size_t)n >= sizeof(w->path)) {
        result(w, "the path is too long");
        return false;
    }
    if (!check_file(w)) {
        return false;
    }
    result(w, "under way");
    w->cfg.start_service(w->cfg.ctx, unit);
    enter(w, FW_START, now);
    return true;
}

// The end, good or bad. The C64 starts again, unless the service start was
// already ended by something else.
static void finish(fw_t *w, bool restart, uint32_t now) {
    char line[128];
    snprintf(line, sizeof(line), "firmware write: %s: %s", units[w->unit].name, w->result);
    w->cfg.log(w->cfg.ctx, line);
    enter(w, FW_IDLE, now);
    if (restart) {
        w->cfg.restart(w->cfg.ctx);
    }
}

static void flash_failed(fw_t *w, c64swd_flash_error_t e, bool erased, uint32_t now) {
    static const char *const chip[] = {"?", "?", "wrong command", "data arrived wrong", "not erased", "not written",
                                       "no boot ROM functions"};
    const char *const detail = e == C64SWD_FLASH_LINK ? c64swd_error_name(w->flash.link)
                               : e == C64SWD_FLASH_CHIP
                                   ? chip[w->flash.result < sizeof(chip) / sizeof(chip[0]) ? w->flash.result : 0]
                                   : "-";
    result(w, "failed: %s (%s)%s", c64swd_flash_error_name(e), detail,
           erased ? ", no firmware in it now: write again" : ", nothing written");
    c64swd_flash_end(&w->flash);
    finish(w, true, now);
}

void fw_step(fw_t *w, uint32_t now) {
    if (w->state == FW_IDLE) {
        return;
    }
    const fw_service_t s = w->cfg.service(w->cfg.ctx);
    if (s == FW_SERVICE_GONE || (w->state != FW_START && s != FW_SERVICE_READY)) {
        if (w->state == FW_START) {
            result(w, "failed: the service start was ended, nothing written");
        } else {
            result(w, "stopped by another start or a fault: write again");
            c64swd_flash_end(&w->flash);
        }
        finish(w, false, now);
        return;
    }
    const c64swd_image_t img = image(w);
    c64swd_flash_error_t e;
    switch (w->state) {
    case FW_IDLE:
        break;
    case FW_START:
        if (s != FW_SERVICE_READY) {
            if (now - w->t_state >= FW_START_MS) {
                result(w, "failed: the service start took too long, nothing written");
                finish(w, true, now);
            }
            break;
        }
        c64swd_init(&w->swd, &w->cfg.pins[w->unit]);
        e = c64swd_flash_begin(&w->flash, &w->swd, w->cfg.program, w->cfg.program_words);
        if (e) {
            flash_failed(w, e, false, now);
            break;
        }
        e = c64swd_flash_start(&w->flash, &img);
        if (e) {
            flash_failed(w, e, true, now);
            break;
        }
        enter(w, FW_WRITE, now);
        break;
    case FW_WRITE:
        e = c64swd_flash_step(&w->flash, &img);
        if (e == C64SWD_FLASH_PENDING) {
            break;
        }
        if (e) {
            flash_failed(w, e, true, now);
            break;
        }
        c64swd_flash_end(&w->flash);
        result(w, "done, %lu bytes written and compared", (unsigned long)w->size);
        finish(w, true, now);
        break;
    }
}
