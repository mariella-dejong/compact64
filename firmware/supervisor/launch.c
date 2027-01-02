// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's side of the C64 launcher, see launch.h.

#include "launch.h"

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64sd_lock.h"

// mailbox.inc: offsets in the request and the answer, commands and kinds.
enum { REQ_SEQ = 0, REQ_CMD = 1, REQ_ARG = 2, REQ_MAGIC = 4, REQ_VERSION = 8 };
enum { RSP_SEQ = 0, RSP_STATUS = 1, RSP_TOTAL = 2, RSP_FIRST = 4, RSP_COUNT = 6, RSP_FLAGS = 7, RSP_SELECT = 8 };
enum { RSP_TEXT = 16, RSP_ENTRIES = 48, E_KIND = 0, E_FLAGS = 1, E_SIZE = 2, E_NAME = 4 };
enum { CMD_LIST = 1, CMD_OPEN = 2, CMD_BACK = 3, CMD_RUN = 4, CMD_LOAD = 5, CMD_QUIT = 6 };
enum { STATUS_OK = 0, STATUS_ERROR = 1 };
enum {
    KIND_NONE = 0,
    KIND_DIR = 1,
    KIND_D64 = 2,
    KIND_T64 = 3,
    KIND_TAP = 4,
    KIND_PRG = 5,
    KIND_SEQ = 6,
    KIND_USR = 7,
    KIND_REL = 8,
    KIND_OTHER = 9,
};
#define NO_SIZE 0xFFFFu

// The KERNAL's keyboard buffer (KEYD, 10 keys) and its count (NDX).
#define KEYD 0x0277u
#define NDX 0x00C6u

#ifdef LAUNCHER_RSP_SIZE
// Built with the generated launcher.h: the layout must be the same.
_Static_assert(LAUNCHER_MB_REQ == LAUNCH_MB_REQ && LAUNCHER_MB_RSP == LAUNCH_MB_RSP &&
                   LAUNCHER_RSP_SIZE == LAUNCH_RSP_SIZE && LAUNCHER_PAGE_ENTRIES == LAUNCH_PAGE &&
                   LAUNCHER_RSP_TEXT == LAUNCH_MB_RSP + RSP_TEXT && LAUNCHER_RSP_ENTRIES == LAUNCH_MB_RSP + RSP_ENTRIES &&
                   LAUNCHER_REQ_MAGIC == LAUNCH_MB_REQ + REQ_MAGIC && LAUNCHER_MB_VERSION == LAUNCH_MB_VERSION &&
                   LAUNCHER_CMD_QUIT == CMD_QUIT && LAUNCHER_KIND_OTHER == KIND_OTHER,
               "launch.c and mailbox.inc agree");
#endif

static void logf_(launch_t *l, const char *fmt, ...) {
    if (!l->cfg.log) {
        return;
    }
    char line[120];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(line, sizeof(line), fmt, ap);
    va_end(ap);
    l->cfg.log(l->cfg.ctx, line);
}

const char *launch_state_name(launch_state_t s) {
    switch (s) {
    case LAUNCH_IDLE:
        return "idle";
    case LAUNCH_RESET:
        return "reset";
    case LAUNCH_SENT:
        return "sent";
    case LAUNCH_COMMIT:
        return "commit";
    case LAUNCH_SERVE:
        return "serve";
    case LAUNCH_TAPE:
        return "tape";
    }
    return "unknown";
}

void launch_default_config(launch_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->poll_ms = 20;
    cfg->reset_ms = 2000;
    cfg->commit_ms = 8000;
    cfg->start_ms = 3000;
    cfg->lock_ms = 200;
    cfg->keys_poll_ms = 50;
    cfg->keys_retry_ms = 1000;
    cfg->keys_ms = 3000;
}

void launch_init(launch_t *l, const launch_config_t *cfg) {
    memset(l, 0, sizeof(*l));
    l->cfg = *cfg;
    strcpy(l->path, "/");
}

static void enter(launch_t *l, launch_state_t s, uint32_t now) {
    l->state = s;
    l->t_state = now;
    l->gone = l->external = false;
}

void launch_c64_stopped(launch_t *l) {
    if (l->state == LAUNCH_SERVE || l->state == LAUNCH_COMMIT || l->state == LAUNCH_TAPE) {
        l->gone = true;
    } else if (l->state == LAUNCH_RESET || l->state == LAUNCH_SENT) {
        l->seen_reset = true;
    }
}

void launch_external_reset(launch_t *l) {
    if (l->state != LAUNCH_IDLE) {
        l->gone = l->external = true;
    }
}

void launch_user_reset(launch_t *l) {
    if (l->state == LAUNCH_RESET || l->state == LAUNCH_SENT || l->state == LAUNCH_COMMIT || l->state == LAUNCH_TAPE) {
        l->gone = l->external = true;
    }
}

// The text of an error, kept in ASCII upper case; the launcher shows the
// same in PETSCII.
static void set_error(launch_t *l, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(l->error_text, sizeof(l->error_text), fmt, ap);
    va_end(ap);
    for (char *p = l->error_text; *p; p++) {
        if (*p >= 'a' && *p <= 'z') {
            *p = (char)(*p - 'a' + 'A');
        }
    }
}

static void fail(launch_t *l, uint32_t now, const char *fmt, ...) {
    va_list ap;
    va_start(ap, fmt);
    char text[LAUNCH_TEXT_LEN + 1];
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    set_error(l, "%s", text);
    l->failures++;
    l->tape_keys = 0;
    logf_(l, "launch failed in=%s error=\"%s\"", launch_state_name(l->state), l->error_text);
    if (l->state == LAUNCH_RESET || l->state == LAUNCH_SENT || l->state == LAUNCH_COMMIT) {
        (void)ul_abort(l->cfg.link, l->session);
    }
    enter(l, LAUNCH_IDLE, now);
}

ul_mode_t launch_mode_for(uint16_t load, uint32_t end, bool load_only) {
    if (load_only) {
        return UL_MODE_NONE;
    }
    if (load == 0x0801u) {
        return UL_MODE_BASIC;
    }
    if (load < 0x0334u && end > 0x0300u) {
        return UL_MODE_AUTOSTART;  // covers some of the vectors at $0300 to $0333
    }
    return UL_MODE_NONE;
}

static const char *mode_name(ul_mode_t m) {
    static const char *const names[] = {"raw", "none", "basic", "sys", "autostart"};
    return (unsigned)m < 5 ? names[m] : "unknown";
}

// ---- Run flow ------------------------------------------------------------------

// The next session number, never 0 (U1401's at power-up).
static uint8_t next_session(launch_t *l) {
    if (!++l->session) {
        l->session = 1;
    }
    return l->session;
}

// `image`: the image that the file comes from, or NULL.
static bool begin_run(launch_t *l, const char *image, uint32_t now) {
    l->disk[0] = '\0';
    if (image && c64media_kind(image) == C64MEDIA_D64) {
        snprintf(l->disk, sizeof(l->disk), "%s", image);
    }
    if (l->len < 3) {
        set_error(l, "EMPTY FILE");
        l->failures++;
        return false;
    }
    const uint16_t load = (uint16_t)(l->buf[0] | l->buf[1] << 8);
    if (load + (l->len - 2) > 0x10000u) {
        set_error(l, "FILE PAST $FFFF");
        l->failures++;
        return false;
    }
    (void)next_session(l);
    l->error_text[0] = '\0';
    l->seen_reset = false;
    l->runs++;
    logf_(l, "launch run load=$%04x end=$%04lx mode=%s sys=%u session=%u", load,
          (unsigned long)(load + l->len - 2), mode_name(l->mode), l->sys, l->session);
    l->cfg.reset_c64(l->cfg.ctx);
    enter(l, LAUNCH_RESET, now);
    if (ul_send_start(&l->send, l->cfg.link, l->session, load, l->buf + 2, l->len - 2) != UL_OK) {
        fail(l, now, "LINK ERROR");
        return false;
    }
    return true;
}

bool launch_run_mem(launch_t *l, const uint8_t *prg, uint32_t len, bool load_only, uint32_t now_ms) {
    if (l->state != LAUNCH_IDLE && l->state != LAUNCH_SERVE) {
        return false;
    }
    if (len > sizeof(l->buf)) {
        set_error(l, "FILE TOO LONG");
        return false;
    }
    memcpy(l->buf, prg, len);
    l->len = len;
    const uint16_t load = len >= 2 ? (uint16_t)(prg[0] | prg[1] << 8) : 0;
    l->mode = launch_mode_for(load, load + (len >= 2 ? len - 2 : 0), load_only);
    l->sys = 0;
    l->is_launcher = false;
    return begin_run(l, NULL, now_ms);
}

// The keys for a .tap go into the keyboard buffer in a commit at READY
// (mode none: nothing typed yet); their number follows in a RAW write once
// that is done (launch_step, LAUNCH_COMMIT). Shift+RUN/STOP types the same.
static bool begin_tape(launch_t *l, bool load_only, uint32_t now) {
    static const char load_run[] = "LOAD\rRUN\r";
    const size_t n = load_only ? 5u : sizeof(load_run) - 1u;
    l->buf[0] = (uint8_t)KEYD;
    l->buf[1] = (uint8_t)(KEYD >> 8);
    memcpy(l->buf + 2, load_run, n);
    l->len = (uint32_t)n + 2u;
    l->mode = UL_MODE_NONE;
    l->sys = 0;
    l->is_launcher = false;
    logf_(l, "launch tape keys=%s", load_only ? "load" : "load,run");
    if (!begin_run(l, NULL, now)) {
        return false;
    }
    l->tape_keys = (uint8_t)n;
    return true;
}

static const char *insert_tape(launch_t *l, const char *path) {
    if (!l->cfg.tape_insert || !l->cfg.tape_play) {
        return "NO DATASETTE";
    }
    return l->cfg.tape_insert(l->cfg.ctx, path);
}

bool launch_run_tape(launch_t *l, const char *path, bool load_only, uint32_t now_ms) {
    if (l->state != LAUNCH_IDLE && l->state != LAUNCH_SERVE) {
        return false;
    }
    const char *err = insert_tape(l, path);
    if (err) {
        set_error(l, "%s", err);
        l->failures++;
        logf_(l, "launch tape %s: \"%s\"", path, l->error_text);
        return false;
    }
    return begin_tape(l, load_only, now_ms);
}

bool launch_start_launcher(launch_t *l, uint32_t now_ms) {
    if (l->state != LAUNCH_IDLE && l->state != LAUNCH_SERVE) {
        return false;
    }
    const uint32_t load = l->cfg.launcher_load;
    // The program, then zeros up to the end of the request area: this
    // clears an old answer and an old "LNCH" left in RAM by an earlier run.
    const uint32_t end = LAUNCH_MB_REQ + LAUNCH_REQ_SIZE;
    if (!l->cfg.launcher || load + l->cfg.launcher_len > LAUNCH_MB_RSP || end - load + 2 > sizeof(l->buf)) {
        set_error(l, "NO LAUNCHER");
        return false;
    }
    memset(l->buf, 0, end - load + 2);
    l->buf[0] = (uint8_t)load;
    l->buf[1] = (uint8_t)(load >> 8);
    memcpy(l->buf + 2, l->cfg.launcher, l->cfg.launcher_len);
    l->len = end - load + 2;
    l->mode = UL_MODE_SYS;
    l->sys = (uint16_t)load;
    l->is_launcher = true;
    logf_(l, "launch launcher");
    return begin_run(l, NULL, now_ms);
}

void launch_button(launch_t *l, bool held, bool cancel, uint32_t now_ms) {
    if (held) {
        if (!l->held) {
            l->held = true;
            l->cancelled = l->pending = false;
            l->t_held = now_ms;
        }
        l->cancelled = l->cancelled || cancel;
        return;
    }
    if (l->held) {
        l->held = false;
        l->pending = !l->cancelled && now_ms - l->t_held >= LAUNCH_HOTKEY_MS;
        l->t_held = now_ms;
    }
    if (cancel) {
        l->pending = false;
    }
    // The press held ~RESET low, and its release still has to pass the
    // start-up's release check: a reset asked for before `running` could be
    // dropped.
    if (l->pending && l->cfg.c64_running(l->cfg.ctx)) {
        l->pending = false;
        logf_(l, "launch hotkey");
        (void)launch_start_launcher(l, now_ms);
    } else if (l->pending && now_ms - l->t_held > l->cfg.reset_ms) {
        // Something outside holds ~RESET (#368). The launcher must not start
        // whenever it lets go.
        l->pending = false;
        logf_(l, "launch hotkey dropped: the C64 stays in reset");
    }
}

static void keys_failed(launch_t *l) {
    l->keys_errors++;
    if (l->keys_fails < LAUNCH_KEYS_FAILS) {
        l->keys_fails++;
    }
}

// One poll of U1501's EVENTS (#12). A bit stays set until it is cleared,
// so a poll that fails, or a press while a run is under way, loses nothing
// but that press: the bit is cleared once it is taken. If the clear fails,
// the next poll sees the same press again and only clears it.
static void keys_poll(launch_t *l, uint32_t now) {
    if (!l->cfg.keys_poll_ms || !l->cfg.link) {
        return;
    }
    // Not while ~RESET is low or the board is off. keys_clearing stays: a
    // soft reset (#88), such as the launcher's own, does not restart
    // U1501's firmware, so its EVENTS keeps a bit that was not cleared. After
    // a real restart EVENTS is 0, and the first poll that reads 0 forgets it.
    if (!l->cfg.c64_running(l->cfg.ctx)) {
        return;
    }
    // A transfer on a stuck bus takes 25 ms until it is given up: at every
    // 50 ms that would be half of the main loop's time.
    const bool slow = l->keys_fails >= LAUNCH_KEYS_FAILS && l->cfg.keys_retry_ms > l->cfg.keys_poll_ms;
    if (now - l->t_keys < (slow ? l->cfg.keys_retry_ms : l->cfg.keys_poll_ms)) {
        return;
    }
    l->t_keys = now;
    const ul_link_t *k = l->cfg.link;
    const uint8_t reg = LAUNCH_KEYS_REG_EVENTS;
    uint8_t v = 0;
    if (k->write_read(k->ctx, LAUNCH_KEYS_ADDR, &reg, 1, &v, 1) != 0) {
        keys_failed(l);
        return;
    }
    const uint8_t known = LAUNCH_KEYS_EVENT_HOTKEY | LAUNCH_KEYS_EVENT_SWAP;
    if (v & (uint8_t)~known) {
        l->keys_fails = 0;
        return;  // 0xFF: a firmware without EVENTS; other bits are not defined
    }
    const uint8_t pressed = v & (uint8_t)~l->keys_clearing;
    l->keys_clearing &= v;
    if (!v) {
        l->keys_fails = 0;
        return;
    }
    if (pressed & LAUNCH_KEYS_EVENT_SWAP) {
        logf_(l, "launch swap key%s", !l->cfg.swap_disk ? " ignored: no virtual drive"
                                      : l->cfg.swap_disk(l->cfg.ctx) ? "" : " ignored: the last swap still waits");
    }
    if (pressed & LAUNCH_KEYS_EVENT_HOTKEY) {
        l->usb_hotkeys++;
        logf_(l, "launch usb hotkey");
        if (!launch_start_launcher(l, now)) {
            logf_(l, "launch usb hotkey ignored state=%s", launch_state_name(l->state));
        }
    }
    const uint8_t clear[2] = {LAUNCH_KEYS_REG_EVENTS, v};
    l->keys_clearing = k->write(k->ctx, LAUNCH_KEYS_ADDR, clear, sizeof(clear)) != 0 ? v : 0;
    if (l->keys_clearing) {
        keys_failed(l);
    } else {
        l->keys_fails = 0;
    }
}

// ---- The card --------------------------------------------------------------------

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
    case FR_DENIED:
        return "FILE TOO LONG";
    default:
        return "CARD ERROR";
    }
}

static const char *img_text(c64img_status_t s, FRESULT fres) {
    switch (s) {
    case C64IMG_ERR_IO:
        return fres != FR_OK ? fresult_text(fres) : "READ ERROR";
    case C64IMG_ERR_TOO_LONG:
        return "FILE TOO LONG";
    case C64IMG_ERR_NOT_FOUND:
        return "NOT FOUND";
    default:
        return "DAMAGED IMAGE";
    }
}

static void keepalive(launch_t *l) {
    if (l->cfg.keepalive) {
        l->cfg.keepalive(l->cfg.ctx);
    }
}

static bool lock(launch_t *l) {
    keepalive(l);
    const bool ok = c64sd_lock_wait(l->cfg.lock_ms);
    keepalive(l);
    return ok;
}

// After card work, with the lock still held and the files closed: a disk
// error may mean that another card is in the slot, so the card is started
// again at its next use.
static void check_card(launch_t *l, FRESULT r) {
    if ((r == FR_DISK_ERR || r == FR_NOT_READY) && l->cfg.card_failed) {
        logf_(l, "launch card error, it is started again at the next use");
        l->cfg.card_failed(l->cfg.ctx);
    }
}

static uint32_t card_generation(launch_t *l) {
    return l->cfg.card_generation ? l->cfg.card_generation(l->cfg.ctx) : 0;
}

// entries[] is there, and from the card that is in now.
static bool listing_valid(launch_t *l) {
    return l->listed && l->listed_gen == card_generation(l);
}

// path + "/" + name into out. False if it does not fit.
static bool join(char *out, size_t cap, const char *path, const char *name) {
    const int n = snprintf(out, cap, "%s%s%s", path, strcmp(path, "/") ? "/" : "", name);
    return n > 0 && (size_t)n < cap;
}

static int name_cmp(const char *a, const char *b) {
    for (;; a++, b++) {
        int ca = (unsigned char)*a, cb = (unsigned char)*b;
        ca = ca >= 'a' && ca <= 'z' ? ca - 32 : ca;
        cb = cb >= 'a' && cb <= 'z' ? cb - 32 : cb;
        if (ca != cb || !ca) {
            return ca - cb;
        }
    }
}

static int entry_cmp(const void *pa, const void *pb) {
    const launch_entry_t *a = pa, *b = pb;
    if ((a->kind == KIND_DIR) != (b->kind == KIND_DIR)) {
        return a->kind == KIND_DIR ? -1 : 1;
    }
    const int c = name_cmp(a->u.name, b->u.name);
    return c ? c : strcmp(a->u.name, b->u.name);
}

static uint8_t kind_of_media(c64media_kind_t k) {
    switch (k) {
    case C64MEDIA_DIR:
        return KIND_DIR;
    case C64MEDIA_PRG:
        return KIND_PRG;
    case C64MEDIA_D64:
        return KIND_D64;
    case C64MEDIA_T64:
        return KIND_T64;
    case C64MEDIA_TAP:
        return KIND_TAP;
    default:
        return KIND_OTHER;
    }
}

static uint8_t kind_of_cbm(uint8_t type) {
    switch (type) {
    case C64IMG_PRG:
        return KIND_PRG;
    case C64IMG_SEQ:
        return KIND_SEQ;
    case C64IMG_USR:
        return KIND_USR;
    case C64IMG_REL:
        return KIND_REL;
    default:
        return KIND_OTHER;
    }
}

// Blocks of 254 bytes, as a 1541 counts them; at most $FFFE.
static uint16_t blocks_of(uint32_t size) {
    const uint32_t b = (size + 253u) / 254u;
    return (uint16_t)(b > 0xFFFEu ? 0xFFFEu : b);
}

static bool add_file(void *ctx, const c64img_file_t *f) {
    launch_t *l = ctx;
    if (l->count >= LAUNCH_MAX_ENTRIES) {
        l->truncated = true;
        return false;
    }
    launch_entry_t *e = &l->entries[l->count++];
    memset(e, 0, sizeof(*e));
    e->kind = kind_of_cbm(f->type);
    e->blocks = f->blocks;
    e->u.file = *f;
    return true;
}

// Fills entries[] for path and image if they are not there yet. NULL, or
// the text of the error. Holds the card's lock throughout.
static const char *list(launch_t *l) {
    if (listing_valid(l)) {
        return NULL;
    }
    l->listed = false;
    l->shown = false;
    l->place_bad = false;
    if (!lock(l)) {
        return "CARD BUSY";
    }
    const char *err = NULL;
    FRESULT disk = FR_OK;
    l->count = 0;
    l->truncated = false;
    const FRESULT m = l->cfg.mount ? l->cfg.mount(l->cfg.ctx) : FR_OK;
    if (m != FR_OK) {
        err = fresult_text(m);
    } else if (l->image[0]) {
        char full[LAUNCH_PATH_MAX];
        if (!join(full, sizeof(full), l->path, l->image)) {
            err = "PATH TOO LONG";
        } else {
            c64img_status_t s = c64media_image_open(&l->img, full);
            if (s == C64IMG_OK) {
                unsigned n = 0;
                s = c64media_image_list(&l->img, add_file, l, &n);
                if (s == C64IMG_OK && l->img.kind == C64MEDIA_PRG) {
                    s = C64IMG_ERR_ARGS;  // not an image of files
                }
            }
            if (s != C64IMG_OK) {
                err = img_text(s, l->img.fres);
                disk = l->img.fres;
            }
            c64media_image_close(&l->img);
        }
    } else {
        FRESULT r = c64media_dir_open(&l->dir, l->path, false);
        if (r == FR_OK) {
            c64media_entry_t e;
            while (c64media_dir_next(&l->dir, &e, &r)) {
                if (l->count % 32u == 0) {
                    keepalive(l);
                }
                if (strlen(e.name) >= LAUNCH_NAME_MAX) {
                    logf_(l, "launch name too long, left out: %.40s...", e.name);
                    continue;
                }
                if (l->count >= LAUNCH_MAX_ENTRIES) {
                    l->truncated = true;
                    break;
                }
                launch_entry_t *x = &l->entries[l->count++];
                memset(x, 0, sizeof(*x));
                x->kind = kind_of_media(e.kind);
                x->blocks = e.kind == C64MEDIA_DIR ? NO_SIZE : blocks_of(e.size);
                strcpy(x->u.name, e.name);
            }
            c64media_dir_close(&l->dir);
        }
        if (r != FR_OK) {
            err = fresult_text(r);
            disk = r;
        } else {
            qsort(l->entries, l->count, sizeof(l->entries[0]), entry_cmp);
        }
    }
    l->listed_gen = card_generation(l);
    l->place_bad = err && m == FR_OK && disk != FR_DISK_ERR && disk != FR_NOT_READY && disk != FR_TIMEOUT;
    if (m == FR_OK) {
        check_card(l, disk);
    }
    c64sd_unlock();
    if (err) {
        l->count = 0;
        return err;
    }
    if (l->truncated) {
        logf_(l, "launch more than %u entries in %s, the rest is left out", LAUNCH_MAX_ENTRIES, l->path);
    }
    l->listed = true;
    return NULL;
}

// Reads entry n (a file) into buf. NULL, or the text of the error.
static const char *read_entry(launch_t *l, unsigned n) {
    const launch_entry_t *e = &l->entries[n];
    if (e->kind == KIND_DIR || e->kind == KIND_D64 || e->kind == KIND_T64) {
        return "NOT A FILE";
    }
    if (e->kind == KIND_TAP) {
        return "TAP: USE THE DATASETTE";
    }
    if (!l->image[0] && e->kind != KIND_PRG) {
        return "NOT A PROGRAM";
    }
    if (l->image[0] && e->kind != KIND_PRG) {
        return "NOT A PRG FILE";
    }
    if (!lock(l)) {
        return "CARD BUSY";
    }
    const char *err = NULL;
    FRESULT disk = FR_OK;
    char full[LAUNCH_PATH_MAX];
    if (!join(full, sizeof(full), l->path, l->image[0] ? l->image : e->u.name)) {
        err = "PATH TOO LONG";
    } else if (!l->image[0]) {
        uint32_t len = 0;
        const FRESULT r = c64media_read_file(full, l->buf, sizeof(l->buf), &len);
        l->len = len;
        if (r != FR_OK) {
            err = fresult_text(r);
            disk = r;
        }
    } else {
        c64img_status_t s = c64media_image_open(&l->img, full);
        if (s == C64IMG_OK) {
            uint32_t len = 0;
            s = c64media_image_read(&l->img, &e->u.file, l->buf, sizeof(l->buf), &len);
            l->len = len;
        }
        if (s != C64IMG_OK) {
            err = img_text(s, l->img.fres);
            disk = l->img.fres;
        }
        c64media_image_close(&l->img);
    }
    check_card(l, disk);
    c64sd_unlock();
    return err;
}

// ---- The mailbox -------------------------------------------------------------------

void launch_petscii(uint8_t *out, const char *in, unsigned n) {
    unsigned i = 0;
    for (const unsigned char *p = (const unsigned char *)in; *p && i < n; p++) {
        unsigned char c = *p;
        if (c >= 0x80) {
            if ((c & 0xC0) == 0x80) {
                continue;  // the rest of a UTF-8 sequence
            }
            c = '?';
        } else if (c >= 'a' && c <= 'z') {
            c = (unsigned char)(c - 'a' + 'A');  // upper case set: $41 to $5A are capitals
        } else if (c == '_') {
            c = 0xA4;  // PETSCII's underscore
        } else if (c == '\\' || c == '^' || c == '`' || c == '{' || c == '|' || c == '}' || c == '~' || c < 0x20) {
            c = '?';
        }
        out[i++] = c;
    }
    while (i < n) {
        out[i++] = ' ';
    }
}

static void put16(uint8_t *p, uint16_t v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void title(launch_t *l, uint8_t *out) {
    char t[LAUNCH_PATH_MAX + LAUNCH_NAME_MAX + 2];
    if (l->image[0]) {
        (void)join(t, sizeof(t), l->path, l->image);
    } else {
        snprintf(t, sizeof(t), "%s", l->path);
    }
    if (l->truncated) {
        const size_t n = strlen(t);
        snprintf(t + n, sizeof(t) - n, " (FIRST %u)", LAUNCH_MAX_ENTRIES);
    }
    const size_t n = strlen(t);
    if (n > LAUNCH_TEXT_LEN) {
        // The end of a long path is the part that tells where one is.
        char s[LAUNCH_TEXT_LEN + 1];
        snprintf(s, sizeof(s), "...%s", t + n - (LAUNCH_TEXT_LEN - 3));
        launch_petscii(out, s, LAUNCH_TEXT_LEN);
    } else {
        launch_petscii(out, t, LAUNCH_TEXT_LEN);
    }
}

// The page that starts at `first` (clamped to the last page) into rsp.
static void page(launch_t *l, uint32_t first) {
    const uint16_t total = l->count;
    if (first >= total) {
        first = total ? (uint32_t)(total - 1) / LAUNCH_PAGE * LAUNCH_PAGE : 0;
    }
    const unsigned count = total - first < LAUNCH_PAGE ? total - first : LAUNCH_PAGE;
    uint8_t *r = l->rsp;
    memset(r + 1, 0, LAUNCH_RSP_SIZE - 1);
    r[RSP_STATUS] = STATUS_OK;
    put16(r + RSP_TOTAL, total);
    put16(r + RSP_FIRST, (uint16_t)first);
    r[RSP_COUNT] = (uint8_t)count;
    r[RSP_FLAGS] = 0;
    put16(r + RSP_SELECT, l->select);
    title(l, r + RSP_TEXT);
    for (unsigned i = 0; i < count; i++) {
        const launch_entry_t *e = &l->entries[first + i];
        uint8_t *o = r + RSP_ENTRIES + i * LAUNCH_ENTRY_SIZE;
        o[E_KIND] = e->kind;
        o[E_FLAGS] = 0;
        put16(o + E_SIZE, e->blocks);
        if (l->image[0]) {
            const c64img_file_t *f = &e->u.file;
            for (unsigned k = 0; k < LAUNCH_NAME_LEN; k++) {
                uint8_t c = k < f->name_len ? f->name[k] : ' ';
                o[E_NAME + k] = c == 0xA0 ? ' ' : c < 0x20 ? '?' : c;
            }
        } else {
            launch_petscii(o + E_NAME, e->u.name, LAUNCH_NAME_LEN);
        }
    }
}

// A reset since the launcher asked, also one that has just begun.
static bool reset_since(launch_t *l) {
    l->gone = l->gone || !l->cfg.c64_running(l->cfg.ctx);
    return l->gone;
}

// Writes rsp to the C64 (from offset `from` to `to`), then RSP_SEQ = seq.
static bool answer(launch_t *l, uint8_t seq, unsigned from, unsigned to) {
    if (reset_since(l)) {
        return false;  // that RAM belongs to whatever runs since the reset
    }
    ul_status_t st;
    ul_result_t r = ul_write_raw(l->cfg.link, next_session(l), (uint16_t)(LAUNCH_MB_RSP + from), l->rsp + from,
                                 to - from, &st);
    if (reset_since(l)) {
        return false;  // during the 20 ms of a page
    }
    if (r == UL_OK) {
        l->rsp[RSP_SEQ] = seq;
        r = ul_write_raw(l->cfg.link, next_session(l), LAUNCH_MB_RSP + RSP_SEQ, &l->rsp[RSP_SEQ], 1, &st);
    }
    if (r != UL_OK) {
        // The launcher times out and asks again (F1).
        logf_(l, "launch answer failed result=%s state=%u error=%s", ul_result_name(r), st.state,
              ul_error_name(st.error));
    }
    return r == UL_OK;
}

// An error answer: RSP_STATUS and RSP_TEXT; the page fields stay.
static void answer_error(launch_t *l, uint8_t seq, const char *text) {
    // text may be l->error_text itself: snprintf must not read what it writes.
    char copy[LAUNCH_TEXT_LEN + 1];
    snprintf(copy, sizeof(copy), "%s", text);
    set_error(l, "%s", copy);
    logf_(l, "launch request error \"%s\"", l->error_text);
    l->rsp[RSP_STATUS] = STATUS_ERROR;
    launch_petscii(l->rsp + RSP_TEXT, l->error_text, LAUNCH_TEXT_LEN);
    (void)answer(l, seq, RSP_STATUS, RSP_ENTRIES);
}

static void answer_page(launch_t *l, uint8_t seq, uint32_t first) {
    page(l, first);
    l->shown = answer(l, seq, RSP_STATUS, LAUNCH_RSP_SIZE);
}

static int find_entry(const launch_t *l, const char *name, uint8_t kind) {
    for (unsigned i = 0; i < l->count; i++) {
        if (l->entries[i].kind == kind && !strcmp(l->entries[i].u.name, name)) {
            return (int)i;
        }
    }
    return -1;
}

static void request(launch_t *l, const uint8_t *req, uint32_t now) {
    const uint8_t seq = req[REQ_SEQ], cmd = req[REQ_CMD];
    const uint16_t arg = (uint16_t)(req[REQ_ARG] | req[REQ_ARG + 1] << 8);
    l->requests++;
    l->last_req = seq;
    l->served = true;
    logf_(l, "launch request seq=%u cmd=%u arg=%u", seq, cmd, arg);
    if (cmd == CMD_QUIT) {
        logf_(l, "launch launcher ended");
        enter(l, LAUNCH_IDLE, now);
        return;
    }
    const char *err = list(l);
    if (err && l->place_bad && (l->image[0] || strcmp(l->path, "/"))) {
        // The folder or image is not on this card (any more): the root.
        logf_(l, "launch %s: \"%s\", back to the root", l->path, err);
        strcpy(l->path, "/");
        l->image[0] = '\0';
        l->select = 0;
        err = list(l);
    }
    if (err) {
        // A card that came back later is listed again at the next request.
        answer_error(l, seq, err);
        return;
    }
    if (!l->shown) {
        if (l->select >= l->count) {
            l->select = 0;
        }
        if (cmd == CMD_OPEN || cmd == CMD_RUN || cmd == CMD_LOAD) {
            // The launcher shows a listing that is gone (another card, or an
            // answer that did not arrive); the same index can be another
            // program now. Send what is there instead.
            logf_(l, "launch request for an old page, the new one is sent instead");
            answer_page(l, seq, l->select / LAUNCH_PAGE * LAUNCH_PAGE);
            return;
        }
    }
    switch (cmd) {
    case CMD_LIST:
        if (arg == 0xFFFFu) {
            answer_page(l, seq, l->select / LAUNCH_PAGE * LAUNCH_PAGE);
        } else {
            if (l->select < arg || l->select >= arg + LAUNCH_PAGE) {
                l->select = arg < l->count ? arg : 0;
            }
            answer_page(l, seq, arg);
        }
        break;

    case CMD_OPEN: {
        if (arg >= l->count) {
            answer_error(l, seq, "NO SUCH ENTRY");
            break;
        }
        const launch_entry_t *e = &l->entries[arg];
        char path[LAUNCH_PATH_MAX], image[LAUNCH_NAME_MAX];
        strcpy(path, l->path);
        strcpy(image, l->image);
        if (l->image[0] || (e->kind != KIND_DIR && e->kind != KIND_D64 && e->kind != KIND_T64)) {
            answer_error(l, seq, e->kind == KIND_TAP ? "TAP: USE THE DATASETTE" : "NOT A FOLDER OR IMAGE");
            break;
        }
        if (e->kind == KIND_DIR) {
            if (!join(l->path, sizeof(l->path), path, e->u.name)) {
                answer_error(l, seq, "PATH TOO LONG");
                break;
            }
        } else {
            strcpy(l->image, e->u.name);
        }
        const uint32_t gen = l->listed_gen;
        l->listed = false;
        err = list(l);
        if (err) {
            strcpy(l->path, path);
            strcpy(l->image, image);
            l->listed = false;
            l->shown = !list(l) && l->listed_gen == gen;  // the page it still shows
            answer_error(l, seq, err);
            break;
        }
        l->select = 0;
        answer_page(l, seq, 0);
        break;
    }

    case CMD_BACK: {
        char left[LAUNCH_NAME_MAX];
        uint8_t kind;
        if (l->image[0]) {
            strcpy(left, l->image);
            kind = 0;
            l->image[0] = '\0';
        } else if (strcmp(l->path, "/")) {
            char *slash = strrchr(l->path, '/');
            strcpy(left, slash + 1);
            kind = KIND_DIR;
            if (slash == l->path) {
                slash[1] = '\0';
            } else {
                *slash = '\0';
            }
        } else {
            answer_page(l, seq, l->select / LAUNCH_PAGE * LAUNCH_PAGE);  // the root has no parent
            break;
        }
        l->listed = false;
        err = list(l);
        if (err) {
            answer_error(l, seq, err);
            break;
        }
        int i = -1;
        if (kind) {
            i = find_entry(l, left, kind);
        } else {
            i = find_entry(l, left, KIND_D64);
            i = i >= 0 ? i : find_entry(l, left, KIND_T64);
        }
        l->select = i >= 0 ? (uint16_t)i : 0;
        answer_page(l, seq, l->select / LAUNCH_PAGE * LAUNCH_PAGE);
        break;
    }

    case CMD_RUN:
    case CMD_LOAD: {
        if (arg >= l->count) {
            answer_error(l, seq, "NO SUCH ENTRY");
            break;
        }
        if (l->entries[arg].kind == KIND_TAP && !l->image[0]) {
            // Into the Datasette (#100). No answer if it works: the C64 is
            // reset and LOAD typed, as for a program.
            char full[LAUNCH_PATH_MAX];
            if (!join(full, sizeof(full), l->path, l->entries[arg].u.name)) {
                answer_error(l, seq, "PATH TOO LONG");
                break;
            }
            err = insert_tape(l, full);
            if (reset_since(l)) {
                break;  // a reset meanwhile, as for a program below
            }
            if (err) {
                set_error(l, "%s", err);
                answer_error(l, seq, l->error_text);
                break;
            }
            l->select = arg;
            if (!begin_tape(l, cmd == CMD_LOAD, now)) {
                enter(l, LAUNCH_SERVE, now);
                answer_error(l, seq, l->error_text);
            }
            break;
        }
        err = read_entry(l, arg);
        if (reset_since(l)) {
            break;  // a reset meanwhile: the user does not want it any more
        }
        if (err) {
            answer_error(l, seq, err);
            break;
        }
        if (l->len < 3) {
            answer_error(l, seq, "EMPTY FILE");
            break;
        }
        l->select = arg;
        const uint16_t load = (uint16_t)(l->buf[0] | l->buf[1] << 8);
        l->mode = launch_mode_for(load, load + l->len - 2, cmd == CMD_LOAD);
        l->sys = 0;
        l->is_launcher = false;
        // No answer if it works: the C64 is reset and the program loaded.
        char full[LAUNCH_PATH_MAX];
        const bool in_image = l->image[0] && join(full, sizeof(full), l->path, l->image);
        if (!begin_run(l, in_image ? full : NULL, now)) {
            enter(l, LAUNCH_SERVE, now);
            answer_error(l, seq, l->error_text);
        }
        break;
    }

    default:
        answer_error(l, seq, "UNKNOWN REQUEST");
        break;
    }
}

static void serve(launch_t *l, uint32_t now) {
    if (now - l->t_poll < l->cfg.poll_ms) {
        return;
    }
    l->t_poll = now;
    if (l->gone || !l->cfg.c64_running(l->cfg.ctx)) {
        // A reset: the launcher is gone, whatever RAM still says.
        logf_(l, "launch reset while the launcher runs");
        enter(l, LAUNCH_IDLE, now);
        return;
    }
    if (ul_read_status(l->cfg.link, &l->status) != UL_OK) {
        return;  // try again at the next poll
    }
    const ul_status_t *st = &l->status;
    if (!(st->flags & UL_FLAG_LAUNCHER)) {
        if (l->magic_seen) {
            logf_(l, "launch launcher ended");
            enter(l, LAUNCH_IDLE, now);
        } else if (now - l->t_state > l->cfg.start_ms) {
            fail(l, now, "LAUNCHER DID NOT START");
        }
        return;
    }
    l->magic_seen = true;
    if (l->served && !(st->flags & UL_FLAG_REQUEST) && st->req_seq == l->last_req) {
        return;
    }
    uint8_t req[LAUNCH_REQ_SIZE];
    if (ul_peek(l->cfg.link, LAUNCH_MB_REQ, req, sizeof(req)) != UL_OK) {
        return;
    }
    if (memcmp(&req[REQ_MAGIC], "LNCH", 4) || req[REQ_VERSION] != LAUNCH_MB_VERSION) {
        return;
    }
    if (l->served && req[REQ_SEQ] == l->last_req) {
        return;
    }
    if (!req[REQ_CMD]) {
        return;  // the launcher is starting: its magic is there, its first request is not
    }
    request(l, req, now);
}

void launch_step(launch_t *l, uint32_t now) {
    keys_poll(l, now);
    const uint32_t t = now - l->t_state;
    if (l->external && (l->state == LAUNCH_RESET || l->state == LAUNCH_SENT || l->state == LAUNCH_COMMIT)) {
        // U1401 waits for READY and would take the one after this reset:
        // fail() has it drop the load.
        fail(l, now, "RESET BEFORE LOAD");
        return;
    }
    switch (l->state) {
    case LAUNCH_IDLE:
        break;

    case LAUNCH_RESET: {
        if (!l->cfg.c64_running(l->cfg.ctx)) {
            l->seen_reset = true;
        }
        const ul_result_t r = ul_send_step(&l->send);
        if (r == UL_OK) {
            logf_(l, "launch sent bytes=%lu chunks=%u resends=%u", (unsigned long)l->send.len, l->send.chunks,
                  l->send.resends_total);
            enter(l, LAUNCH_SENT, now);
        } else if (r != UL_PENDING) {
            if (r == UL_ERR_LINK) {
                fail(l, now, "LINK ERROR");
            } else if (r == UL_ERR_RETRIES) {
                fail(l, now, "LOAD: TOO MANY RESENDS");
            } else {
                fail(l, now, "LOAD: %s", ul_error_name(l->send.status.error));
            }
        }
        break;
    }

    case LAUNCH_SENT:
        if (!l->cfg.c64_running(l->cfg.ctx)) {
            l->seen_reset = true;
        } else if (l->seen_reset) {
            // Not earlier: the reset of the drive would come in the middle, and
            // until the copy is done the drive would say that it has no disk.
            // Not later: after COMMIT the program may start at any time.
            if (l->disk[0] && l->cfg.insert_disk) {
                logf_(l, "launch disk %s", l->disk);
                l->cfg.insert_disk(l->cfg.ctx, l->disk);
            }
            if (ul_commit(l->cfg.link, l->session, l->mode, l->sys, l->send.crc32) != UL_OK) {
                fail(l, now, "LINK ERROR");
                break;
            }
            enter(l, LAUNCH_COMMIT, now);
            break;
        }
        if (t > l->cfg.reset_ms) {
            // Also if something outside holds ~RESET (#368): the program must
            // not start whenever it lets go.
            fail(l, now, l->seen_reset ? "RESET HELD LOW" : "NO RESET");
        }
        break;

    case LAUNCH_COMMIT:
        // The keys of a .tap are typed in two steps. A reset in between, seen
        // or hidden in a wait for the card, clears the keyboard buffer, so
        // their number must not follow.
        if (l->tape_keys && (l->gone || !l->cfg.c64_running(l->cfg.ctx))) {
            fail(l, now, "RESET BEFORE LOAD");
            break;
        }
        if (t < l->cfg.poll_ms || now - l->t_poll < l->cfg.poll_ms) {
            break;
        }
        l->t_poll = now;
        if (ul_read_status(l->cfg.link, &l->status) == UL_OK && l->status.session == l->session) {
            if (l->status.state == UL_STATE_COMMITTED) {
                logf_(l, "launch committed t_ms=%lu started=%d", (unsigned long)t,
                      (l->status.flags & UL_FLAG_STARTED) ? 1 : 0);
                if (l->is_launcher) {
                    l->magic_seen = false;
                    l->served = false;
                    enter(l, LAUNCH_SERVE, now);
                } else if (l->tape_keys) {
                    // The keys are in the buffer: now their number.
                    (void)next_session(l);
                    ul_status_t st;
                    if (ul_write_raw(l->cfg.link, l->session, NDX, &l->tape_keys, 1, &st) != UL_OK) {
                        fail(l, now, "LINK ERROR");
                        break;
                    }
                    enter(l, LAUNCH_TAPE, now);
                } else {
                    enter(l, LAUNCH_IDLE, now);
                }
                break;
            }
            if (l->status.state == UL_STATE_ERROR) {
                fail(l, now, "LOAD: %s", ul_error_name(l->status.error));
                break;
            }
        }
        if (t > l->cfg.commit_ms) {
            fail(l, now, "LOAD: NO ANSWER");
        }
        break;

    case LAUNCH_SERVE:
        serve(l, now);
        break;

    case LAUNCH_TAPE: {
        // PLAY once the editor has taken LOAD and Return: then BASIC's
        // LOAD waits for it ("PRESS PLAY ON TAPE"). After a reset NDX is 0
        // too, also after one that was hidden in a wait for the card.
        if (l->gone || !l->cfg.c64_running(l->cfg.ctx)) {
            fail(l, now, "RESET BEFORE LOAD");
            break;
        }
        if (now - l->t_poll < l->cfg.poll_ms) {
            break;
        }
        l->t_poll = now;
        uint8_t ndx;
        if (ul_peek(l->cfg.link, NDX, &ndx, 1) == UL_OK && ndx + 5u <= l->tape_keys) {
            if (!l->cfg.c64_running(l->cfg.ctx)) {
                break;  // a reset since the look above has set NDX to 0; the next step ends the run
            }
            const char *err = l->cfg.tape_play(l->cfg.ctx);
            if (err) {
                fail(l, now, "%s", err);
                break;
            }
            logf_(l, "launch tape play t_ms=%lu", (unsigned long)t);
            l->tape_keys = 0;
            enter(l, LAUNCH_IDLE, now);
            break;
        }
        if (t > l->cfg.keys_ms) {
            fail(l, now, "LOAD NOT TYPED");
        }
        break;
    }
    }
}

const char *launch_split_image(char *line) {
    for (char *p = line; (p = strchr(p, '.')) != NULL; p++) {
        // name_cmp() ignores case.
        char ext[5];
        snprintf(ext, sizeof(ext), "%.4s", p);
        if (p[strlen(ext)] == ' ' && (!name_cmp(ext, ".d64") || !name_cmp(ext, ".t64"))) {
            p[4] = '\0';
            return p + 5;
        }
    }
    return NULL;
}

bool launch_run_path(launch_t *l, const char *path, const char *inner, bool load_only, uint32_t now_ms) {
    if (l->state != LAUNCH_IDLE && l->state != LAUNCH_SERVE) {
        return false;
    }
    if (!inner && c64media_kind(path) == C64MEDIA_TAP) {
        return launch_run_tape(l, path, load_only, now_ms);
    }
    const c64media_kind_t kind = c64media_kind(path);
    if ((kind == C64MEDIA_D64 || kind == C64MEDIA_T64) && (!inner || !inner[0])) {
        set_error(l, "NAME A FILE IN THE IMAGE");
        return false;
    }
    if (!lock(l)) {
        set_error(l, "CARD BUSY");
        return false;
    }
    const char *err = NULL;
    FRESULT disk = FR_OK;
    const FRESULT m = l->cfg.mount ? l->cfg.mount(l->cfg.ctx) : FR_OK;
    uint32_t len = 0;
    if (m != FR_OK) {
        err = fresult_text(m);
    } else if (!inner) {
        const FRESULT r = c64media_read_file(path, l->buf, sizeof(l->buf), &len);
        if (r != FR_OK) {
            err = fresult_text(r);
            disk = r;
        }
    } else {
        c64img_status_t s = c64media_image_open(&l->img, path);
        if (s == C64IMG_OK) {
            // The first file of that name, as LOAD"NAME" finds it.
            l->count = 0;
            l->listed = false;  // entries[] is used for the search
            unsigned n = 0;
            s = c64media_image_list(&l->img, add_file, l, &n);
            int found = -1;
            for (unsigned i = 0; s == C64IMG_OK && i < l->count && found < 0; i++) {
                char ascii[17];
                c64img_name_ascii(&l->entries[i].u.file, ascii);
                if (!name_cmp(ascii, inner)) {
                    found = (int)i;
                }
            }
            if (s == C64IMG_OK && found < 0) {
                s = C64IMG_ERR_NOT_FOUND;
            }
            if (s == C64IMG_OK) {
                s = c64media_image_read(&l->img, &l->entries[found].u.file, l->buf, sizeof(l->buf), &len);
            }
            l->count = 0;
        }
        if (s != C64IMG_OK) {
            err = img_text(s, l->img.fres);
            disk = l->img.fres;
        }
        c64media_image_close(&l->img);
    }
    if (m == FR_OK) {
        check_card(l, disk);
    }
    c64sd_unlock();
    if (err) {
        set_error(l, "%s", err);
        l->failures++;
        logf_(l, "launch run %s: \"%s\"", path, l->error_text);
        return false;
    }
    l->len = len;
    const uint16_t load = len >= 2 ? (uint16_t)(l->buf[0] | l->buf[1] << 8) : 0;
    l->mode = launch_mode_for(load, load + (len >= 2 ? len - 2 : 0), load_only);
    l->sys = 0;
    l->is_launcher = false;
    return begin_run(l, inner ? path : NULL, now_ms);
}
