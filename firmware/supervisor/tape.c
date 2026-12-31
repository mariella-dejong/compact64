// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual Datasette, see tape.h.

#include "tape.h"

#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "c64sd_lock.h"

static void logf_(sv_tape_t *t, const char *fmt, ...) {
    if (!t->cfg.log) {
        return;
    }
    char line[SV_TAPE_PATH_MAX + 64];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    t->cfg.log(t->cfg.ctx, line);
}

static const char *set_error(sv_tape_t *t, const char *text) {
    snprintf(t->error, sizeof(t->error), "%s", text);
    logf_(t, "tape error \"%s\"", t->error);
    return t->error;
}

void sv_tape_default_config(sv_tape_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->lock_ms = 200;
    cfg->poll_edges = 256;
}

void sv_tape_init(sv_tape_t *t, const sv_tape_config_t *cfg) {
    memset(t, 0, sizeof(*t));
    t->cfg = *cfg;
    t->last_state = C64TAPE_EMPTY;
}

const char *sv_tape_state_name(c64tape_state_t s) {
    switch (s) {
    case C64TAPE_EMPTY:
        return "empty";
    case C64TAPE_STOPPED:
        return "stopped";
    case C64TAPE_PLAYING:
        return "playing";
    }
    return "unknown";
}

bool sv_tape_motor_on(const sv_tape_t *t) {
    const c64tape_port_t *p = t->cfg.deck->port;
    return p->motor_on(p->ctx);
}

bool sv_tape_sense_low(const sv_tape_t *t) {
    const c64tape_port_t *p = t->cfg.deck->port;
    return p->sense_low(p->ctx);
}

static const char *fresult_text(FRESULT r) {
    switch (r) {
    case FR_NOT_READY:
    case FR_DISK_ERR:
    case FR_INVALID_DRIVE:
    case FR_NOT_ENABLED:
        return "NO CARD";
    case FR_TIMEOUT:
    case FR_LOCKED:
        return "CARD BUSY";
    case FR_NO_FILE:
    case FR_NO_PATH:
    case FR_INVALID_NAME:
        return "NOT FOUND";
    case FR_NO_FILESYSTEM:
        return "NO FAT FILE SYSTEM ON THE CARD";
    default:
        return "CARD ERROR";
    }
}

// The deck out and the image closed; the card's lock is held.
static void close_image(sv_tape_t *t) {
    c64tape_eject(t->cfg.deck);
    if (t->open) {
        c64media_image_close(&t->img);
        t->open = false;
    }
    t->path[0] = '\0';
    t->last_state = C64TAPE_EMPTY;
}

// After an access to the image that failed: a disk error takes the tape out
// and has the card started again at the next mount. The card's lock is
// held. True if it was one.
static bool check_card(sv_tape_t *t, FRESULT r) {
    if (r != FR_DISK_ERR && r != FR_NOT_READY) {
        return false;
    }
    close_image(t);
    if (t->cfg.card_failed) {
        t->cfg.card_failed(t->cfg.ctx);
    }
    return true;
}

static void log_stopped(sv_tape_t *t) {
    const c64tape_deck_t *d = t->cfg.deck;
    logf_(t, "tape stopped%s at counter=%03u underruns=%lu",
          d->error ? ": read error" : d->at_end ? ": end of tape" : "", c64tape_position_counter(d),
          (unsigned long)d->underruns);
}

const char *sv_tape_insert(sv_tape_t *t, const char *path) {
    t->error[0] = '\0';
    if (strlen(path) >= sizeof(t->path)) {
        return set_error(t, "PATH TOO LONG");
    }
    if (!c64sd_lock_wait(t->cfg.lock_ms)) {
        return set_error(t, "CARD BUSY");
    }
    close_image(t);
    const char *err = NULL;
    const FRESULT m = t->cfg.mount ? t->cfg.mount(t->cfg.ctx) : FR_OK;
    if (m != FR_OK) {
        err = fresult_text(m);
    } else {
        const c64img_status_t s = c64media_image_open(&t->img, path);
        if (s != C64IMG_OK) {
            err = s == C64IMG_ERR_NOT_FOUND                  ? "NOT FOUND"
                  : s == C64IMG_ERR_ARGS                       ? "NOT A TAP FILE"  // a folder, or not an image
                  : s == C64IMG_ERR_IO && t->img.fres != FR_OK ? fresult_text(t->img.fres)
                                                               : "DAMAGED TAP FILE";  // also version 3 and later
            if (s == C64IMG_ERR_IO) {
                (void)check_card(t, t->img.fres);
            }
        } else if (t->img.kind != C64MEDIA_TAP) {
            c64media_image_close(&t->img);
            err = "NOT A TAP FILE";
        } else {
            t->open = true;
            const c64tape_status_t ts = c64tape_insert(t->cfg.deck, &t->img.tap);
            if (ts != C64TAPE_OK) {
                close_image(t);
                err = "DAMAGED TAP FILE";
            }
        }
    }
    c64sd_unlock();
    if (err) {
        return set_error(t, err);
    }
    snprintf(t->path, sizeof(t->path), "%s", path);
    t->inserts++;
    t->last_state = C64TAPE_STOPPED;
    logf_(t, "tape inserted %s version=%u platform=%u video=%u bytes=%lu%s", path, t->img.tap.version,
          t->img.tap.platform, t->img.tap.video, (unsigned long)t->img.tap.data_size,
          t->img.tap.size_mismatch ? " size-mismatch" : "");
    return NULL;
}

static bool c64_stopped(void *ctx) {
    const sv_tape_t *t = ctx;
    return t->c64_stopped || (t->cfg.c64_running && !t->cfg.c64_running(t->cfg.ctx));
}

// PLAY, unless the C64 was reset since c64_stopped was cleared.
static const char *play(sv_tape_t *t) {
    t->error[0] = '\0';
    c64tape_deck_t *d = t->cfg.deck;
    if (d->state == C64TAPE_EMPTY) {
        return set_error(t, "NO TAPE");
    }
    if (d->state == C64TAPE_PLAYING) {
        return NULL;
    }
    if (d->at_end) {
        (void)c64tape_rewind(d);  // a tape at its end: play it again from the start
    }
    // PLAY fills the ring: a read of the card.
    if (!c64sd_lock_wait(t->cfg.lock_ms)) {
        return set_error(t, "CARD BUSY");
    }
    const c64tape_status_t s = c64tape_play_unless(d, c64_stopped, t);
    const bool failed = s != C64TAPE_OK && s != C64TAPE_ERR_BUSY && check_card(t, t->img.fres);
    c64sd_unlock();
    if (failed) {
        return set_error(t, "NO CARD");
    }
    if (s == C64TAPE_ERR_BUSY) {
        return set_error(t, "PLAY IS ALREADY PRESSED");
    }
    if (s == C64TAPE_ERR_CANCELLED) {
        return set_error(t, "RESET BEFORE PLAY");
    }
    if (s != C64TAPE_OK) {
        return set_error(t, "TAPE ERROR");
    }
    t->plays++;
    t->last_state = C64TAPE_PLAYING;
    logf_(t, "tape play %s at counter=%03u", t->path, c64tape_position_counter(d));
    return NULL;
}

const char *sv_tape_play(sv_tape_t *t) {
    t->c64_stopped = false;
    return play(t);
}

const char *sv_tape_insert_play(sv_tape_t *t, const char *path) {
    t->c64_stopped = false;
    const char *err = sv_tape_insert(t, path);
    return err ? err : play(t);
}

void sv_tape_c64_stopped(sv_tape_t *t) {
    t->c64_stopped = true;
}

void sv_tape_stop(sv_tape_t *t) {
    c64tape_deck_t *d = t->cfg.deck;
    if (d->state == C64TAPE_PLAYING) {
        c64tape_stop(d);
        logf_(t, "tape stop at counter=%03u underruns=%lu", c64tape_position_counter(d), (unsigned long)d->underruns);
    }
    t->last_state = d->state;
}

bool sv_tape_eject(sv_tape_t *t) {
    if (!c64sd_lock_wait(t->cfg.lock_ms)) {
        c64tape_eject(t->cfg.deck);  // the lines come free at once; the file waits
        t->last_state = C64TAPE_EMPTY;
        return false;
    }
    const bool had = t->cfg.deck->state != C64TAPE_EMPTY || t->open;
    close_image(t);
    c64sd_unlock();
    if (had) {
        logf_(t, "tape ejected");
    }
    return true;
}

void sv_tape_card_gone(sv_tape_t *t) {
    if (t->cfg.deck->state != C64TAPE_EMPTY || t->open) {
        close_image(t);
        logf_(t, "tape ejected: card out");
    }
}

void sv_tape_poll(sv_tape_t *t) {
    c64tape_deck_t *d = t->cfg.deck;
    if (d->state == C64TAPE_PLAYING) {
        if (c64sd_lock_try()) {
            c64tape_poll(d, t->cfg.poll_edges);
            if (d->state != C64TAPE_PLAYING && d->error != C64TAPE_OK) {
                log_stopped(t);
                t->last_state = d->state;
                if (check_card(t, t->img.fres)) {
                    (void)set_error(t, "NO CARD");
                }
            }
            c64sd_unlock();
            t->polls++;
        } else {
            t->lock_misses++;
        }
    }
    if (t->last_state == C64TAPE_PLAYING && d->state != C64TAPE_PLAYING) {
        log_stopped(t);
    }
    t->last_state = d->state;
    if (d->state == C64TAPE_PLAYING) {
        const bool motor = sv_tape_motor_on(t);
        if (motor != t->last_motor) {
            logf_(t, "tape motor %s at counter=%03u", motor ? "on" : "off", c64tape_position_counter(d));
            t->last_motor = motor;
        }
    } else {
        t->last_motor = false;
    }
}

bool sv_tape_flash_ok(sv_tape_t *t, uint32_t worst_us) {
    sv_tape_poll(t);
    const uint32_t need = worst_us > UINT32_MAX - SV_TAPE_FLASH_MARGIN_US ? UINT32_MAX : worst_us + SV_TAPE_FLASH_MARGIN_US;
    return c64tape_unattended_us(t->cfg.deck) >= need;
}

bool sv_tape_flash_wait(sv_tape_t *t, uint32_t worst_us, uint32_t max_ms, uint32_t (*now_ms)(void *ctx),
                        void (*idle)(void *ctx), void *ctx) {
    const uint32_t t0 = now_ms(ctx);
    for (;;) {
        if (sv_tape_flash_ok(t, worst_us)) {
            t->flash_ok++;
            return true;
        }
        if (now_ms(ctx) - t0 >= max_ms) {
            t->flash_refused++;
            logf_(t, "tape flash write refused: the deck plays on by itself for %lu us, %lu needed",
                  (unsigned long)c64tape_unattended_us(t->cfg.deck), (unsigned long)(worst_us + SV_TAPE_FLASH_MARGIN_US));
            return false;
        }
        if (idle) {
            idle(ctx);
        }
    }
}

void sv_tape_status_line(const sv_tape_t *t, char *out, size_t n) {
    const c64tape_deck_t *d = t->cfg.deck;
    const bool tape = d->state != C64TAPE_EMPTY;
    snprintf(out, n,
             "tape state=%s file=%s counter=%03u pos=%.2fs motor=%s sense=%s end=%d underruns=%lu lock_misses=%lu "
             "flash_ok=%lu flash_refused=%lu error=\"%s\"",
             sv_tape_state_name(d->state), tape ? t->path : "-", tape ? c64tape_position_counter(d) : 0u,
             tape ? c64tape_position_seconds(d) : 0.0, sv_tape_motor_on(t) ? "on" : "off",
             sv_tape_sense_low(t) ? "low" : "high", d->at_end ? 1 : 0, (unsigned long)d->underruns,
             (unsigned long)t->lock_misses, (unsigned long)t->flash_ok, (unsigned long)t->flash_refused, t->error);
}
