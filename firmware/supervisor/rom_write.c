// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See rom_write.h.

#include "rom_write.h"

#include <c64link.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"

// A session number that the launcher does not start with.
#define SESSION 0xE5u

static const struct {
    const char *file, *name;
    uint32_t at, size;
} parts[3] = {{"basic.bin", "BASIC", 0x0000u, 0x2000u},
              {"kernal.bin", "KERNAL", 0x2000u, 0x2000u},
              {"char.bin", "character ROM", 0x4000u, 0x1000u}};

static void result(rw_t *w, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void result(rw_t *w, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(w->result, sizeof(w->result), fmt, ap);
    va_end(ap);
}

static void log_result(rw_t *w) {
    char line[112];
    snprintf(line, sizeof(line), "roms write: %s", w->result);
    w->cfg.log(w->cfg.ctx, line);
}

static void enter(rw_t *w, rw_state_t s, uint32_t now) {
    w->state = s;
    w->t_state = w->t_poll = now;
}

void rw_init(rw_t *w, const rw_config_t *cfg) {
    memset(w, 0, sizeof(*w));
    w->cfg = *cfg;
    result(w, "-");
}

bool rw_busy(const rw_t *w) {
    return w->state != RW_IDLE;
}

const char *rw_state_name(const rw_t *w) {
    static const char *const names[] = {"idle", "start", "send", "store"};
    return names[w->state];
}

// One file into its place. FR_OK with *found false if there is none.
static FRESULT read_part(rw_t *w, const char *folder, unsigned i, bool *found, bool *good) {
    char path[RW_PATH_MAX];
    const size_t len = strlen(folder);
    const int n = snprintf(path, sizeof(path), "%s%s%s", folder, len && folder[len - 1] == '/' ? "" : "/",
                           parts[i].file);
    *found = *good = false;
    if (n < 0 || (size_t)n >= sizeof(path)) {
        return FR_INVALID_NAME;
    }
    FIL f;
    FRESULT r = f_open(&f, path, FA_READ);
    if (r == FR_NO_FILE || r == FR_NO_PATH) {
        return FR_OK;
    }
    if (r != FR_OK) {
        return r;
    }
    *found = true;
    uint8_t *const to = w->buf + parts[i].at;
    const uint32_t size = (uint32_t)f_size(&f);
    if (size != parts[i].size) {
        result(w, "%s has %lu bytes, not %lu", parts[i].file, (unsigned long)size, (unsigned long)parts[i].size);
    } else {
        UINT got = 0;
        r = f_read(&f, to, size, &got);
        if (r == FR_OK && got != size) {
            r = FR_DISK_ERR;
        }
        // A dump of an empty or missing chip.
        *good = r == FR_OK && memcmp(to, to + 1, size - 1) != 0;
        if (r == FR_OK && !*good) {
            result(w, "%s is the same byte throughout", parts[i].file);
        }
    }
    f_close(&f);
    return r;
}

static bool read_files(rw_t *w, const char *folder) {
    memset(w->buf, 0, sizeof(w->buf));
    w->present = 0;
    w->cfg.keepalive(w->cfg.ctx);
    if (!c64sd_lock_wait(w->cfg.lock_ms)) {
        result(w, "the SD card is busy");
        return false;
    }
    bool ok = true;
    FRESULT r = w->cfg.mount(w->cfg.ctx);
    for (unsigned i = 0; i < 3 && r == FR_OK && ok; i++) {
        bool found, good;
        w->cfg.keepalive(w->cfg.ctx);
        r = read_part(w, folder, i, &found, &good);
        ok = !found || good;
        w->present |= (uint8_t)(found && good ? 1u << i : 0);
    }
    if (r != FR_OK) {
        result(w, "the SD card cannot be read (error %d)", (int)r);
        if (r == FR_DISK_ERR || r == FR_NOT_READY) {
            w->cfg.card_failed(w->cfg.ctx);
        }
        ok = false;
    } else if (ok && !w->present) {
        result(w, "no basic.bin, kernal.bin or char.bin in the folder");
        ok = false;
    }
    c64sd_unlock();
    w->cfg.keepalive(w->cfg.ctx);
    // The 6510's reset vector points into the KERNAL itself: this finds
    // files that were swapped.
    if (ok && (w->present & LINK_ROMS_KERNAL) && w->buf[0x3FFD] < 0xE0) {
        result(w, "kernal.bin is no KERNAL: its reset vector is $%02X%02X", w->buf[0x3FFD], w->buf[0x3FFC]);
        ok = false;
    }
    return ok;
}

bool rw_begin(rw_t *w, const char *folder, uint32_t now) {
    if (rw_busy(w)) {
        return false;
    }
    if (!read_files(w, folder && *folder ? folder : RW_FOLDER)) {
        return false;
    }
    for (unsigned i = 0; i < 3; i++) {
        char line[80];
        snprintf(line, sizeof(line), "roms write: %s %s", parts[i].name,
                 w->present & 1u << i ? "read from the card" : "has no file, so the EEPROM will not have it");
        w->cfg.log(w->cfg.ctx, line);
    }
    result(w, "under way");
    w->cfg.start_service(w->cfg.ctx);
    enter(w, RW_START, now);
    return true;
}

// The end, good or bad. The C64 starts again, unless the service start was
// already ended by something else.
static void finish(rw_t *w, bool restart, uint32_t now) {
    log_result(w);
    enter(w, RW_IDLE, now);
    if (restart) {
        w->cfg.restart(w->cfg.ctx);
    }
}

static const char *store_error(uint8_t e) {
    // c64rs_error_t (c64romstore.h)
    static const char *const names[] = {"ok", "the EEPROM does not answer", "the EEPROM's bus is stuck", "empty",
                                        "bad header", "bad layout", "bad image",
                                        "the EEPROM did not keep the data", "bad argument"};
    return e == LINK_STORE_E_STAGE ? "the images did not arrive whole"
           : e < sizeof(names) / sizeof(names[0]) ? names[e]
                                                  : "unknown error";
}

static bool store_state(rw_t *w, uint8_t r[LINK_STORE_READ_LEN]) {
    const uint8_t reg = LINK_REG_STORE;
    if (w->cfg.link->write_read(w->cfg.link->ctx, w->cfg.link->addr, &reg, 1, r, LINK_STORE_READ_LEN) < 0) {
        return false;
    }
    uint8_t sum = 0;
    for (unsigned i = 0; i < LINK_STORE_READ_LEN; i++) {
        sum = (uint8_t)(sum + r[i]);
    }
    return sum == 0 && r[0] <= LINK_STORE_FAILED;
}

static void step_store(rw_t *w, uint32_t now) {
    uint8_t r[LINK_STORE_READ_LEN];
    if (now - w->t_state >= RW_STORE_MS) {
        result(w, "failed: U1401 did not finish");
        finish(w, true, now);
        return;
    }
    if (now - w->t_poll < RW_POLL_MS) {
        return;
    }
    w->t_poll = now;
    if (!store_state(w, r)) {
        return;  // again at the next poll
    }
    if (w->sent && r[1] == w->seq && r[0] != LINK_STORE_IDLE) {
        if (r[0] == LINK_STORE_DONE) {
            result(w, r[3] ? "done, the EEPROM already had these images" : "done, written and read back");
            finish(w, true, now);
        } else if (r[0] == LINK_STORE_FAILED) {
            result(w, "failed: %s", store_error(r[2]));
            finish(w, true, now);
        }
        return;
    }
    // Not asked yet, or the request got lost: the number after U1401's.
    if (!w->sent) {
        w->seq = (uint8_t)(r[1] + 1u);
        w->sent = true;
    }
    uint8_t q[1 + LINK_STORE_WRITE_LEN] = {
        LINK_REG_STORE,
        LINK_STORE_REQUEST,
        w->seq,
        w->present,
        (uint8_t)w->send.crc32,
        (uint8_t)(w->send.crc32 >> 8),
        (uint8_t)(w->send.crc32 >> 16),
        (uint8_t)(w->send.crc32 >> 24),
    };
    uint8_t sum = 0;
    for (unsigned i = 1; i < LINK_STORE_WRITE_LEN; i++) {
        sum = (uint8_t)(sum + q[i]);
    }
    q[LINK_STORE_WRITE_LEN] = (uint8_t)(0u - sum);
    (void)w->cfg.link->write(w->cfg.link->ctx, w->cfg.link->addr, q, sizeof(q));
}

void rw_step(rw_t *w, uint32_t now) {
    if (w->state == RW_IDLE) {
        return;
    }
    const rw_service_t s = w->cfg.service(w->cfg.ctx);
    if (s == RW_SERVICE_GONE || (w->state != RW_START && s != RW_SERVICE_READY)) {
        result(w, w->state == RW_START ? "failed: U1401 did not start, nothing written"
                  : w->state == RW_SEND ? "stopped by another start or a fault, nothing written"
                                        : "stopped by another start or a fault, write again");
        finish(w, false, now);
        return;
    }
    switch (w->state) {
    case RW_IDLE:
        break;
    case RW_START:
        if (s == RW_SERVICE_READY) {
            if (ul_send_start(&w->send, w->cfg.link, SESSION, 0, w->buf, RW_SIZE) == UL_OK) {
                enter(w, RW_SEND, now);
            } else {
                result(w, "failed: no link to U1401, nothing written");
                finish(w, true, now);
            }
        } else if (now - w->t_state >= RW_START_MS) {
            result(w, "failed: the service start took too long, nothing written");
            finish(w, true, now);
        }
        break;
    case RW_SEND: {
        const ul_result_t r = ul_send_step(&w->send);
        if (r == UL_OK) {
            w->sent = false;
            enter(w, RW_STORE, now);
        } else if (r != UL_PENDING) {
            result(w, "failed: sending to U1401: %s, nothing written", ul_result_name(r));
            finish(w, true, now);
        }
        break;
    }
    case RW_STORE:
        step_store(w, now);
        break;
    }
}
