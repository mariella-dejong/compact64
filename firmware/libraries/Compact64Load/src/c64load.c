// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U1401's side of the direct RAM load, see c64load.h.

#include "c64load.h"

#include <stdio.h>
#include <string.h>

// C64 RAM locations (BASIC V2 and the KERNAL, the same in every stock
// revision; the table on #97).
#define TXTTAB 0x2Bu  // start of BASIC text
#define BASIC_START 0x0801u
#define VARTAB 0x2Du  // end of BASIC text + 1
#define ARYTAB 0x2Fu  // start of the arrays
#define STREND 0x31u  // end of the arrays + 1
#define EAL 0xAEu     // end address + 1 of the last load
#define FA 0xBAu      // the last device number
#define NDX 0xC6u     // keys in the keyboard buffer
#define BLNSW 0xCCu   // 0 while the cursor blinks: the editor waits for a key
#define PNTR 0xD3u    // cursor column
#define TBLX 0xD6u    // cursor row
#define HIBASE 0x0288u // screen memory, high byte
#define SCREEN_SIZE 1000u
#define TIME_LO 0xA2u // jiffy clock, low byte: counts at the start of the interrupt
#define KEYD 0x0277u  // keyboard buffer, 10 bytes
#define VECTORS_LO 0x0300u
#define VECTORS_HI 0x0334u

// ---- CRCs ------------------------------------------------------------------------

static uint16_t crc16_tab[256];
static uint32_t crc32_tab[256];
static bool tabs_done;

static void make_tables(void) {
    for (unsigned i = 0; i < 256; i++) {
        uint16_t c = (uint16_t)(i << 8);
        uint32_t d = i;
        for (unsigned b = 0; b < 8; b++) {
            c = (uint16_t)((c & 0x8000u) ? ((unsigned)c << 1) ^ 0x1021u : (unsigned)c << 1);
            d = (d & 1u) ? (d >> 1) ^ 0xEDB88320u : d >> 1;
        }
        crc16_tab[i] = c;
        crc32_tab[i] = d;
    }
    tabs_done = true;
}

uint16_t c64load_crc16(uint16_t crc, const uint8_t *p, size_t n) {
    while (n--) {
        crc = (uint16_t)(((unsigned)crc << 8) ^ crc16_tab[((crc >> 8) ^ *p++) & 0xFFu]);
    }
    return crc;
}

uint32_t c64load_crc32(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    while (n--) {
        crc = (crc >> 8) ^ crc32_tab[(crc ^ *p++) & 0xFFu];
    }
    return ~crc;
}

// ---- Set-up ----------------------------------------------------------------------

void c64load_default_config(c64load_config_t *cfg) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->chunk_timeout_ms = 1000;
    cfg->ready_timeout_ms = 5000;
    cfg->ready_ms = 200;
    cfg->sample_ms = 10;
    cfg->tick_delay_ms = 4;
    cfg->tick_late_ms = 8;
    cfg->tick_timeout_ms = 100;
}

void c64load_init(c64load_t *t, const c64load_config_t *cfg) {
    if (!tabs_done) {
        make_tables();
    }
    memset(t, 0, sizeof(*t));
    t->cfg = *cfg;
}

static uint8_t peek(const c64load_t *t, uint16_t a) {
    return t->cfg.peek(t->cfg.ctx, a);
}

static void poke(const c64load_t *t, uint16_t a, uint8_t v) {
    t->cfg.poke(t->cfg.ctx, a, v);
}

static uint32_t lock(const c64load_t *t) {
    return t->cfg.lock ? t->cfg.lock(t->cfg.ctx) : 0;
}

static void unlock(const c64load_t *t, uint32_t saved) {
    if (t->cfg.unlock) {
        t->cfg.unlock(t->cfg.ctx, saved);
    }
}

static void fail(c64load_t *t, uint8_t e) {
    t->state = C64LOAD_ERROR;
    t->error = e;
    t->commit_pending = false;
    t->stats.errors++;
}

// ---- The bulk handlers (I2C0 interrupt on U1401) -------------------------------------

static void cmd(c64load_t *t, const uint8_t *b, size_t n, uint32_t now) {
    if (n >= 7 && b[0] == C64LOAD_CMD_BEGIN) {
        t->session = b[1];
        t->base = (uint16_t)(b[2] | b[3] << 8);
        t->len = b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16;
        t->next = 0;
        t->generation++;
        t->error = C64LOAD_E_NONE;
        t->commit_pending = false;
        t->crc_checked = false;
        t->typed = t->started = false;
        t->was_not_ready = false;  // READY must come again after this
        t->t_chunk = now;
        t->state = C64LOAD_RECEIVING;
        t->stats.begins++;
        if (t->len == 0 || t->base + t->len > C64LOAD_STAGE_SIZE) {
            fail(t, C64LOAD_E_RANGE);
        }
    } else if (n >= 9 && b[0] == C64LOAD_CMD_COMMIT) {
        if (b[1] != t->session || t->state != C64LOAD_COMPLETE || b[2] > C64LOAD_MODE_AUTOSTART) {
            fail(t, C64LOAD_E_COMMAND);
            return;
        }
        t->mode = b[2];
        t->sys = (uint16_t)(b[3] | b[4] << 8);
        t->crc32 = b[5] | (uint32_t)b[6] << 8 | (uint32_t)b[7] << 16 | (uint32_t)b[8] << 24;
        t->t_commit = now;
        t->state = C64LOAD_WAITING;
        t->crc_checked = false;
        t->commit_pending = true;  // c64load_poll() does the rest
    } else if (n >= 2 && b[0] == C64LOAD_CMD_ABORT) {
        if (b[1] == t->session) {
            t->state = C64LOAD_IDLE;
            t->error = C64LOAD_E_NONE;
            t->commit_pending = false;
        }
    } else {
        t->error = C64LOAD_E_COMMAND;
    }
}

static void data(c64load_t *t, const uint8_t *b, size_t n, uint32_t now) {
    if (t->state != C64LOAD_RECEIVING) {
        if (t->state != C64LOAD_ERROR) {
            t->error = C64LOAD_E_COMMAND;
        }
        return;
    }
    if (n < 6) {
        t->error = C64LOAD_E_CHUNK_CRC;
        t->stats.chunk_errors++;
        return;
    }
    const uint16_t seq = (uint16_t)(b[0] | b[1] << 8);
    const uint32_t len = b[2] ? b[2] : C64LOAD_CHUNK;
    if (n != 5u + len || c64load_crc16(0xFFFFu, b, 3u + len) != (uint16_t)(b[3 + len] | b[4 + len] << 8)) {
        t->error = C64LOAD_E_CHUNK_CRC;
        t->stats.chunk_errors++;
        return;
    }
    if (seq < t->next) {
        return;  // a chunk sent again that is already here
    }
    if (seq > t->next) {
        t->error = C64LOAD_E_SEQUENCE;
        t->stats.chunk_errors++;
        return;
    }
    const uint32_t off = (uint32_t)seq * C64LOAD_CHUNK;
    if (off + len > t->len || (len != C64LOAD_CHUNK && off + len != t->len)) {
        fail(t, C64LOAD_E_RANGE);
        return;
    }
    memcpy(t->cfg.stage + off, b + 3, len);
    t->next = (uint16_t)(seq + 1u);
    t->error = C64LOAD_E_NONE;
    t->t_chunk = now;
    t->stats.chunks++;
    if (off + len == t->len) {
        t->state = C64LOAD_COMPLETE;
    }
}

void c64load_block(c64load_t *t, uint8_t reg, const uint8_t *b, size_t n, uint32_t now_ms) {
    if (t->busy && reg != C64LOAD_REG_PEEK) {
        t->stats.refused++;
        return;
    }
    switch (reg) {
    case C64LOAD_REG_CMD:
        cmd(t, b, n, now_ms);
        break;
    case C64LOAD_REG_DATA:
        data(t, b, n, now_ms);
        break;
    case C64LOAD_REG_PEEK:
        if (n >= 3) {
            t->peek_addr = (uint16_t)(b[0] | b[1] << 8);
            t->peek_n = b[2] >= 1 && b[2] <= C64LOAD_PEEK_MAX ? b[2] : 0;
            t->stats.peeks++;
        }
        break;
    default:
        break;
    }
}

uint8_t c64load_read(c64load_t *t, uint8_t reg, uint32_t index) {
    if (reg == C64LOAD_REG_STATUS) {
        if (index == 0) {
            uint8_t flags = 0;
            if (t->ready) {
                flags |= C64LOAD_FLAG_READY;
            }
            const uint8_t req = peek(t, C64LOAD_MB_REQ);
            if (req != t->seen_req) {
                flags |= C64LOAD_FLAG_REQUEST;
                t->seen_req = req;
            }
            if (peek(t, C64LOAD_MB_MAGIC) == 'L' && peek(t, C64LOAD_MB_MAGIC + 1) == 'N' &&
                peek(t, C64LOAD_MB_MAGIC + 2) == 'C' && peek(t, C64LOAD_MB_MAGIC + 3) == 'H') {
                flags |= C64LOAD_FLAG_LAUNCHER;
            }
            if (t->started) {
                flags |= C64LOAD_FLAG_STARTED;
            }
            t->snap[0] = t->state;
            t->snap[1] = t->session;
            t->snap[2] = (uint8_t)t->next;
            t->snap[3] = (uint8_t)(t->next >> 8);
            t->snap[4] = t->error;
            t->snap[5] = flags;
            t->snap[6] = req;
            t->snap[7] = 0;
            t->stats.status_reads++;
        }
        return index < C64LOAD_STATUS_LEN ? t->snap[index] : 0xFF;
    }
    if (reg == C64LOAD_REG_PEEK) {
        return index < t->peek_n ? peek(t, (uint16_t)(t->peek_addr + index)) : 0xFF;
    }
    return 0xFF;
}

// ---- Core 0's main loop -------------------------------------------------------------------

void c64load_ram_cleared(c64load_t *t) {
    const uint32_t saved = lock(t);
    if (t->commit_pending) {
        fail(t, C64LOAD_E_CLEARED);
    }
    unlock(t, saved);
}

bool c64load_ready_now(const c64load_t *t) {
    static const uint8_t ready[6] = {0x12, 0x05, 0x01, 0x04, 0x19, 0x2E};  // "READY." in screen codes
    if (peek(t, BLNSW) != 0 || peek(t, NDX) != 0 || peek(t, PNTR) != 0) {
        return false;
    }
    const uint8_t row = peek(t, TBLX);
    if (row == 0 || row > 24) {
        return false;
    }
    const uint16_t line = (uint16_t)(((unsigned)peek(t, HIBASE) << 8) + (row - 1u) * 40u);
    for (unsigned i = 0; i < sizeof(ready); i++) {
        if (peek(t, (uint16_t)(line + i)) != ready[i]) {
            return false;
        }
    }
    return true;
}

static void copy_range(c64load_t *t, uint32_t lo, uint32_t hi) {
    const uint32_t end = t->base + t->len;
    lo = lo < t->base ? t->base : lo;
    hi = hi > end ? end : hi;
    lo = lo < 2u ? 2u : lo;  // never $0000/$0001: the 6510's own port, and the bank setting
    if (t->cfg.poke_block) {
        if (lo < hi) {
            t->cfg.poke_block(t->cfg.ctx, (uint16_t)lo, &t->cfg.stage[lo - t->base], hi - lo);
        }
        return;
    }
    for (uint32_t a = lo; a < hi; a++) {
        poke(t, (uint16_t)a, t->cfg.stage[a - t->base]);
    }
}

static uint32_t micros(const c64load_t *t) {
    return t->cfg.micros ? t->cfg.micros(t->cfg.ctx) : 0;
}

static void copy_time(c64load_t *t, uint32_t from) {
    t->stats.copy_us = micros(t) - from;
    if (t->stats.copy_us > t->stats.copy_us_max) {
        t->stats.copy_us_max = t->stats.copy_us;
    }
}

static void put16(c64load_t *t, uint16_t a, uint16_t v) {
    poke(t, a, (uint8_t)v);
    poke(t, (uint16_t)(a + 1u), (uint8_t)(v >> 8));
}

// LINKPRG: the line links of a BASIC program, as LOAD sets them, in the
// staging copy.
static void relink(c64load_t *t) {
    uint8_t *s = t->cfg.stage;
    const uint32_t n = t->len;
    uint32_t p = 0;
    for (unsigned lines = 0; lines < 0x8000u && p + 4 < n && s[p + 1] != 0; lines++) {
        uint32_t q = p + 4;
        while (q < n && s[q] != 0) {
            q++;
        }
        if (q >= n) {
            break;
        }
        const uint32_t next = t->base + q + 1;
        s[p] = (uint8_t)next;
        s[p + 1] = (uint8_t)(next >> 8);
        p = q + 1;
    }
}

// A file that is treated as a BASIC program: also one that is only loaded to
// the start of BASIC, as the user may RUN, LIST or SAVE it (#399). LOAD on a
// C64 does the same.
static bool is_basic(const c64load_t *t) {
    return t->mode == C64LOAD_MODE_BASIC || (t->mode == C64LOAD_MODE_NONE && t->base == BASIC_START);
}

static void type_keys(c64load_t *t, const char *text) {
    const size_t n = strlen(text) < 10 ? strlen(text) : 10;
    for (size_t i = 0; i < n; i++) {
        poke(t, (uint16_t)(KEYD + i), (uint8_t)text[i]);
    }
    poke(t, NDX, (uint8_t)n);  // last: the editor sees a whole buffer
    t->typed = true;
}

// The commit at READY (the design comment on #97), while `busy`. The
// error, or C64LOAD_E_NONE.
static uint8_t commit_at_ready(c64load_t *t) {
    const uint32_t t0 = micros(t);
    const uint16_t txttab = (uint16_t)(peek(t, TXTTAB) | peek(t, TXTTAB + 1) << 8);
    if (txttab != BASIC_START || peek(t, NDX) != 0 || (t->mode == C64LOAD_MODE_BASIC && t->base != txttab)) {
        return C64LOAD_E_POINTERS;
    }
    const uint32_t end = t->base + t->len;
    // The cursor flashes in the screen memory meanwhile (the KERNAL's
    // interrupt); before the copy, which may cover HIBASE.
    const uint32_t screen = (uint32_t)peek(t, HIBASE) << 8;
    copy_range(t, 0x0400u, end);
    copy_range(t, 0, VECTORS_LO);
    copy_range(t, VECTORS_HI, 0x0400u);
    copy_range(t, VECTORS_LO, VECTORS_HI);  // the vectors last, in one burst
    copy_time(t, t0);
    // From $0400 up: below that the KERNAL's interrupt writes meanwhile.
    for (uint32_t a = t->base < 0x0400u ? 0x0400u : t->base; a < end; a++) {
        if (peek(t, (uint16_t)a) != t->cfg.stage[a - t->base] && a - screen >= SCREEN_SIZE) {
            return C64LOAD_E_VERIFY;
        }
    }
    put16(t, EAL, (uint16_t)end);
    poke(t, FA, 8);
    if (is_basic(t)) {
        // The variables begin after the program, and there are none yet.
        put16(t, VARTAB, (uint16_t)end);
        put16(t, ARYTAB, (uint16_t)end);
        put16(t, STREND, (uint16_t)end);
    }
    char keys[12];
    switch (t->mode) {
    case C64LOAD_MODE_BASIC:
        type_keys(t, "RUN\r");
        break;
    case C64LOAD_MODE_SYS:
        snprintf(keys, sizeof(keys), "SYS%u\r", t->sys);
        type_keys(t, keys);
        break;
    case C64LOAD_MODE_AUTOSTART:
        type_keys(t, "\r");
        break;
    default:
        break;
    }
    return C64LOAD_E_NONE;
}

// Runs the pending commit, with interrupts on. The caller has the lock and
// has checked that it may run now; the lock is held again at the end.
static uint32_t commit(c64load_t *t, uint32_t saved) {
    t->busy = true;
    unlock(t, saved);
    const uint32_t t0 = micros(t);
    uint8_t error = C64LOAD_E_NONE;
    if (t->mode == C64LOAD_MODE_RAW) {
        copy_range(t, 0, t->base + t->len);
        copy_time(t, t0);
    } else {
        error = commit_at_ready(t);
    }
    const uint32_t us = micros(t) - t0;
    saved = lock(t);
    t->busy = false;
    if (error != C64LOAD_E_NONE) {
        fail(t, error);
        return saved;
    }
    t->error = C64LOAD_E_NONE;
    t->state = C64LOAD_COMMITTED;
    t->commit_pending = false;
    t->stats.commit_us = us;
    if (us > t->stats.commit_us_max) {
        t->stats.commit_us_max = us;
    }
    return saved;
}

// Milliseconds from `since` to `now`, at least 0. The I2C interrupt may store
// a time while the poll runs that is newer than the poll's own `now`; without
// the sign that would look like 49 days.
static uint32_t elapsed_ms(uint32_t now, uint32_t since) {
    const int32_t d = (int32_t)(now - since);
    return d > 0 ? (uint32_t)d : 0u;
}

// Right after the KERNAL's interrupt, see c64load.h; or at any time if
// there is no wait, or no interrupt seen for tick_timeout_ms (the
// interrupt off: nothing writes then).
static bool in_quiet_time(const c64load_t *t, uint32_t now) {
    if (!t->cfg.tick_delay_ms) {
        return true;
    }
    if (!t->tick_seen || now - t->t_tick > t->cfg.tick_timeout_ms) {
        return elapsed_ms(now, t->t_commit) > t->cfg.tick_timeout_ms;
    }
    const uint32_t since = now - t->t_tick;
    return since >= t->cfg.tick_delay_ms && since <= t->cfg.tick_late_ms;
}

void c64load_poll(c64load_t *t, uint32_t now) {
    // READY detector, a few RAM reads every sample_ms.
    if (now - t->t_sample >= t->cfg.sample_ms) {
        t->t_sample = now;
        const bool sig = c64load_ready_now(t);
        if (!sig) {
            t->was_not_ready = true;
            t->t_ready = now;
        }
        t->ready = sig && now - t->t_ready >= t->cfg.ready_ms;
    }
    // The KERNAL's interrupt, from the jiffy clock: every pass, so that the
    // tick is seen within the main loop's time.
    const uint8_t jiffy = peek(t, TIME_LO);
    if (jiffy != t->jiffy) {
        t->jiffy = jiffy;
        t->tick_seen = true;
        t->t_tick = now;
    }
    if (t->typed && !t->started && peek(t, NDX) == 0) {
        t->started = true;  // the editor took the keys: the program runs
    }

    // The CRC-32 of the whole file, once, with interrupts on: a few ms for
    // 64 KB. Only a BEGIN can change the staging buffer of a pending
    // commit (chunks are refused while WAITING), and a BEGIN moves the
    // generation on. (Changing or copying it takes `busy` instead.)
    bool crc_done = false, crc_ok = false;
    uint32_t gen = 0;
    if (t->commit_pending && !t->crc_checked) {
        crc_done = true;
        gen = t->generation;
        crc_ok = t->crc32 == c64load_crc32(0, t->cfg.stage, t->len);
    }

    uint32_t saved = lock(t);
    if (t->state == C64LOAD_RECEIVING && elapsed_ms(now, t->t_chunk) > t->cfg.chunk_timeout_ms) {
        fail(t, C64LOAD_E_TIMEOUT);
    }
    if (crc_done && t->commit_pending && !t->crc_checked && gen == t->generation) {
        if (crc_ok) {
            t->crc_checked = true;
            if (is_basic(t)) {
                // Now, not in the quiet time that the copy needs.
                t->busy = true;
                unlock(t, saved);
                relink(t);
                saved = lock(t);
                t->busy = false;
            }
        } else {
            fail(t, C64LOAD_E_FILE_CRC);
        }
    }
    if (!t->commit_pending || !t->crc_checked) {
        // nothing to do, or the CRC-32 again at the next poll
    } else if (t->mode == C64LOAD_MODE_RAW) {
        saved = commit(t, saved);
        t->stats.raw_commits++;
    } else if (t->ready && t->was_not_ready && in_quiet_time(t, now)) {
        saved = commit(t, saved);
        if (t->state == C64LOAD_COMMITTED) {
            t->stats.commits++;
        }
        t->stats.commit_tick_ms = t->tick_seen ? now - t->t_tick : ~0u;
    } else if (elapsed_ms(now, t->t_commit) > t->cfg.ready_timeout_ms) {
        fail(t, C64LOAD_E_NO_READY);
    }
    unlock(t, saved);
}

const uint8_t *c64load_take(c64load_t *t, uint32_t len, uint32_t crc32) {
    uint32_t saved = lock(t);
    const bool ok = t->state == C64LOAD_COMPLETE && !t->commit_pending && !t->busy && t->len == len;
    if (ok) {
        t->busy = true;
    }
    unlock(t, saved);
    if (!ok) {
        return NULL;
    }
    if (c64load_crc32(0, t->cfg.stage, len) != crc32) {
        c64load_release(t);
        return NULL;
    }
    return t->cfg.stage;
}

void c64load_release(c64load_t *t) {
    const uint32_t saved = lock(t);
    t->busy = false;
    t->state = C64LOAD_IDLE;
    unlock(t, saved);
}
