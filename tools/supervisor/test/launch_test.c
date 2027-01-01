// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the supervisor's side of the launcher (#97):
// firmware/supervisor/launch.c and u1401_load.c against a model of U1401's
// load registers (the protocol of u1401_load.h, on a 64 KB RAM image), a
// model of the C64's reset and boot, a stand-in for the 6502 launcher that
// writes its requests into that RAM, and a FAT RAM disk with folders,
// .prg, .d64, .t64 and .tap files (Compact64Sd, with the image builders of
// tools/sd/test). The card itself (launch_card.c) runs against the SD card
// model of tools/sd/test, with slow cards and cards that are swapped.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "c64link.h"
#include "c64media.h"
#include "c64sd_disk.h"
#include "c64sd_lock.h"
#include "card_model.h"
#include "fatfs/ff.h"
#include "images.h"
#include "launch.h"
#include "tape.h"
#include "launch_card.h"
#include "u1401_load.h"

static int checks, failures;
static bool verbose;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("  FAIL %s:%d: ", __FILE__, __LINE__); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// ---- Model of U1401 and the C64 ---------------------------------------------------

static uint32_t now;

static struct {
    uint8_t ram[65536];
    uint8_t stage[65536];
    // Session
    uint8_t state, session, error;
    uint16_t base, next;
    uint32_t len, t_chunk;
    uint8_t mode;
    uint16_t sys;
    uint32_t t_commit;
    uint16_t peek_addr;
    uint8_t peek_n;
    uint8_t seen_req;
    bool started;
    // The C64
    bool running, ready;
    uint32_t t_reset;
    uint32_t boot_ms;      // reset to READY
    uint32_t ext_ms;       // ~RESET low this long from outside; 0: 30 ms, the supervisor's own
    bool held;             // something outside holds ~RESET after the supervisor's own reset
    unsigned resets;
    bool reset_later;  // a reset asked for begins in the next pass, as in supervisor.ino
    bool reset_asked;
    char typed[16];        // what the commit typed into the keyboard buffer
    // Faults
    int corrupt_seq, drop_seq;  // once, -1: none
    unsigned fail_at;           // fail transfer number n (0: none)
    bool pulsed;                // ~RESET was low and is high again: latched, until the main loop looks (#373)
    unsigned pulse_at;          // such a pulse at transfer number n (0: never)
    unsigned reset_at;          // ~RESET goes low for 50 ms at transfer number n (0: never)
    bool never_ready;
    bool no_card;
    uint32_t raw_ms;            // U1401's main loop is busy this long before a RAW commit
    uint32_t t_raw;
    // Records
    unsigned transfers, chunks, chunks_before_run, raw_commits, commits;
    uint16_t raw_base[8];
    uint32_t raw_len[8];
    bool raw_seq_last_ok;  // when RSP_SEQ was written, the rest was already there
    // The screen editor and BASIC, for the .tap entries (#100): takes one
    // key every 5 ms from the keyboard buffer; a line LOAD starts a tape
    // load (which then takes no more keys).
    bool editor;
    char line[16];
    size_t line_len;
    bool loading;
    uint32_t t_key, t_load;
    // The cassette port
    bool sense;              // CASS_SENSE low: PLAY pressed
    unsigned plays_early;    // PLAY pressed while BASIC was not in a tape LOAD
    unsigned tape_inserts;
    char tape_path[LAUNCH_PATH_MAX];
    uint32_t t_play;
    bool play_loading;       // BASIC was in LOAD when PLAY was pressed
    uint8_t play_ndx;        // keys left in the buffer then
    unsigned plays;
    const char *play_error;  // the play hook fails with this
} m;

static void model_reset(void) {
    memset(&m, 0, sizeof(m));
    m.running = true;
    m.ready = true;
    m.boot_ms = 300;
    m.corrupt_seq = m.drop_seq = -1;
}

static void copy_in(void) {
    for (uint32_t i = 0; i < m.len; i++) {
        const uint32_t a = m.base + i;
        if (a >= 2) {
            m.ram[a] = m.stage[i];
        }
    }
}

static void type(const char *text) {
    snprintf(m.typed, sizeof(m.typed), "%s", text);
    const size_t n = strlen(text);
    memcpy(&m.ram[0x0277], text, n);
    m.ram[0xC6] = (uint8_t)n;
}

// The commit at READY, as the design comment on #97 describes it.
static void commit_now(void) {
    copy_in();
    const uint32_t end = m.base + m.len;
    m.ram[0xAE] = (uint8_t)end;
    m.ram[0xAF] = (uint8_t)(end >> 8);
    m.ram[0xBA] = 8;
    switch (m.mode) {
    case UL_MODE_BASIC:
        m.ram[0x2D] = (uint8_t)end;
        m.ram[0x2E] = (uint8_t)(end >> 8);
        type("RUN\r");
        break;
    case UL_MODE_SYS: {
        char t[12];
        snprintf(t, sizeof(t), "SYS%u\r", m.sys);
        type(t);
        break;
    }
    case UL_MODE_AUTOSTART:
        type("\r");
        break;
    default:
        m.typed[0] = '\0';
        break;
    }
    m.state = UL_STATE_COMMITTED;
    m.started = m.mode != UL_MODE_NONE;
    m.ready = !m.started;
    m.commits++;
}

static void reset_now(void) {
    m.running = false;
    m.ready = false;
    m.started = false;
    m.loading = false;
    m.line_len = 0;
    m.t_reset = now;
    m.reset_asked = false;
    m.ext_ms = 0;
}

static void editor_tick(void) {
    if (!m.editor || !m.running || !m.ready || m.loading || !m.ram[0xC6] || now - m.t_key < 5) {
        return;
    }
    m.t_key = now;
    const char c = (char)m.ram[0x0277];
    memmove(&m.ram[0x0277], &m.ram[0x0278], 9);
    m.ram[0xC6]--;
    if (c == '\r') {
        m.line[m.line_len] = '\0';
        if (!strcmp(m.line, "LOAD")) {
            m.loading = true;
            m.t_load = now;
        }
        m.line_len = 0;
    } else if (m.line_len < sizeof(m.line) - 1) {
        m.line[m.line_len++] = c;
    }
}

static void model_tick(void) {
    if (m.reset_asked) {
        reset_now();
    }
    if (!m.running && m.held) {
        m.t_reset = now;
    } else if (!m.running && now - m.t_reset >= (m.ext_ms ? m.ext_ms : 30)) {
        m.running = true;  // ~RESET released
    }
    editor_tick();
    if (m.running && !m.ready && !m.started && !m.never_ready && now - m.t_reset >= m.boot_ms) {
        m.ready = true;
    }
    if (m.state == UL_STATE_RECEIVING && now - m.t_chunk > 1000) {
        m.state = UL_STATE_ERROR;
        m.error = UL_E_TIMEOUT;
    }
    if (m.state == UL_STATE_WAITING && m.mode == UL_MODE_RAW) {
        if (now - m.t_raw >= m.raw_ms) {
            copy_in();
            m.state = UL_STATE_COMMITTED;
        }
    } else if (m.state == UL_STATE_WAITING) {
        if (m.ready) {
            commit_now();
        } else if (now - m.t_commit > 5000) {
            m.state = UL_STATE_ERROR;
            m.error = UL_E_NO_READY;
        }
    }
}

static void c64_reset(void *ctx) {
    (void)ctx;
    m.resets++;
    if (m.reset_later) {
        m.reset_asked = true;
    } else {
        reset_now();
    }
}

// Shorter than a transfer. The KERNAL has cleared the keyboard buffer.
static void short_pulse(void) {
    reset_now();
    m.running = true;
    m.ram[0xC6] = 0;
    m.pulsed = true;
}

static bool c64_running(void *ctx) {
    (void)ctx;
    return m.running && !m.pulsed;
}

static void handle_cmd(const uint8_t *b, size_t n) {
    if (n >= 7 && b[0] == UL_CMD_BEGIN) {
        m.session = b[1];
        m.base = (uint16_t)(b[2] | b[3] << 8);
        m.len = b[4] | (uint32_t)b[5] << 8 | (uint32_t)b[6] << 16;
        m.next = 0;
        m.error = UL_E_NONE;
        m.t_chunk = now;
        m.state = (m.len == 0 || m.base + m.len > 0x10000u) ? UL_STATE_ERROR : UL_STATE_RECEIVING;
        if (m.state == UL_STATE_ERROR) {
            m.error = UL_E_RANGE;
        }
    } else if (n >= 9 && b[0] == UL_CMD_COMMIT) {
        const uint32_t crc = b[5] | (uint32_t)b[6] << 8 | (uint32_t)b[7] << 16 | (uint32_t)b[8] << 24;
        if (b[1] != m.session || m.state != UL_STATE_COMPLETE) {
            m.state = UL_STATE_ERROR;
            m.error = UL_E_COMMAND;
        } else if (crc != ul_crc32(0, m.stage, m.len)) {
            m.state = UL_STATE_ERROR;
            m.error = UL_E_FILE_CRC;
        } else {
            m.mode = b[2];
            m.sys = (uint16_t)(b[3] | b[4] << 8);
            if (m.mode == UL_MODE_RAW) {
                // The last of a page's writes must be RSP_SEQ alone.
                if (m.base == LAUNCH_MB_RSP && m.len == 1) {
                    m.raw_seq_last_ok = m.raw_commits > 0 && m.raw_base[(m.raw_commits - 1) % 8] > LAUNCH_MB_RSP;
                }
                m.raw_base[m.raw_commits % 8] = m.base;
                m.raw_len[m.raw_commits % 8] = m.len;
                m.raw_commits++;
                m.t_raw = now;
                m.state = UL_STATE_WAITING;
                model_tick();
            } else {
                m.state = UL_STATE_WAITING;
                m.t_commit = now;
                model_tick();
            }
        }
    } else if (n >= 2 && b[0] == UL_CMD_ABORT) {
        if (b[1] == m.session) {
            m.state = UL_STATE_IDLE;
        }
    }
}

static void handle_data(const uint8_t *b, size_t n) {
    if (m.state != UL_STATE_RECEIVING || n < 6) {
        return;
    }
    const uint16_t seq = (uint16_t)(b[0] | b[1] << 8);
    const unsigned len = b[2] ? b[2] : 256u;
    if (n != 5u + len) {
        m.error = UL_E_CHUNK_CRC;
        return;
    }
    if (ul_crc16(0xFFFFu, b, 3u + len) != (uint16_t)(b[3 + len] | b[4 + len] << 8)) {
        m.error = UL_E_CHUNK_CRC;
        return;
    }
    if (seq != m.next) {
        m.error = UL_E_SEQUENCE;
        return;
    }
    if ((uint32_t)seq * 256u + len > m.len) {
        m.state = UL_STATE_ERROR;
        m.error = UL_E_RANGE;
        return;
    }
    memcpy(&m.stage[(uint32_t)seq * 256u], &b[3], len);
    m.next++;
    m.chunks++;
    if (!m.running) {
        m.chunks_before_run++;
    }
    m.error = UL_E_NONE;
    m.t_chunk = now;
    if ((uint32_t)m.next * 256u >= m.len) {
        m.state = UL_STATE_COMPLETE;
    }
}

// ---- Model of U1501's EVENTS register (#12, #229) ---------------------------------

_Static_assert(LAUNCH_KEYS_ADDR == LINK_ADDR_U1501 && LAUNCH_KEYS_REG_EVENTS == LINK_REG_EVENTS &&
                   LAUNCH_KEYS_EVENT_HOTKEY == LINK_EVENT_HOTKEY && LAUNCH_KEYS_EVENT_SWAP == LINK_EVENT_SWAP,
               "launch.h and c64link.h agree");
//
// As c64link.c: bit 0 set by a press of Alt + F12, bit 1 by Alt + F11, each
// kept until written with a 1; reads do not clear it. Transfers to it do not count in m.transfers,
// so the fault positions of the other tests stay where they are.

static struct {
    bool present;       // U1501 answers at 0x41
    bool old_firmware;  // without EVENTS: reads 0xFF, writes dropped
    uint8_t events;
    unsigned fail_reads, fail_writes;  // the next n reads or writes fail
    unsigned reads, writes;
    uint32_t t_last_read;
    uint32_t min_gap;   // shortest time between two reads
} k;

static void keys_reset(void) {
    memset(&k, 0, sizeof(k));
    k.min_gap = UINT32_MAX;
}

static int keys_write(const uint8_t *buf, size_t len) {
    if (!k.present) {
        return -1;
    }
    k.writes++;
    if (k.fail_writes) {
        k.fail_writes--;
        return -1;
    }
    if (len == 2 && buf[0] == LAUNCH_KEYS_REG_EVENTS && !k.old_firmware) {
        k.events &= (uint8_t)~buf[1];
    }
    return 0;
}

static int keys_write_read(const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    if (!k.present || wlen != 1 || rlen != 1) {
        return -1;
    }
    if (k.reads && now - k.t_last_read < k.min_gap) {
        k.min_gap = now - k.t_last_read;
    }
    k.reads++;
    k.t_last_read = now;
    if (k.fail_reads) {
        k.fail_reads--;
        return -1;
    }
    r[0] = w[0] == LAUNCH_KEYS_REG_EVENTS && !k.old_firmware ? k.events : 0xFF;
    return 0;
}

static int link_write(void *ctx, uint8_t addr, const uint8_t *buf, size_t len) {
    (void)ctx;
    if (addr == LAUNCH_KEYS_ADDR) {
        return keys_write(buf, len);
    }
    m.transfers++;
    if (m.transfers == m.pulse_at) {
        m.pulse_at = 0;
        short_pulse();
    }
    if (m.transfers == m.reset_at) {
        m.reset_at = 0;
        reset_now();
        m.ext_ms = 50;
    }
    if (addr != UL_ADDR || (m.fail_at && m.transfers == m.fail_at) || len < 1) {
        return -1;
    }
    switch (buf[0]) {
    case UL_REG_CMD:
        handle_cmd(buf + 1, len - 1);
        break;
    case UL_REG_DATA: {
        const uint16_t seq = (uint16_t)(buf[1] | buf[2] << 8);
        if (m.drop_seq >= 0 && seq == m.drop_seq) {
            m.drop_seq = -1;
            break;  // lost
        }
        uint8_t copy[UL_CHUNK + 8];
        memcpy(copy, buf + 1, len - 1);
        if (m.corrupt_seq >= 0 && seq == m.corrupt_seq) {
            m.corrupt_seq = -1;
            copy[10] ^= 0x04;  // a bit flipped on the wire
        }
        handle_data(copy, len - 1);
        break;
    }
    case UL_REG_PEEK:
        if (len >= 4) {
            m.peek_addr = (uint16_t)(buf[1] | buf[2] << 8);
            m.peek_n = buf[3];
        }
        break;
    default:
        break;
    }
    return 0;
}

static int link_write_read(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen) {
    (void)ctx;
    if (addr == LAUNCH_KEYS_ADDR) {
        return keys_write_read(w, wlen, r, rlen);
    }
    m.transfers++;
    if (m.transfers == m.pulse_at) {
        m.pulse_at = 0;
        short_pulse();
    }
    if (m.transfers == m.reset_at) {
        m.reset_at = 0;
        reset_now();
        m.ext_ms = 50;
    }
    if (addr != UL_ADDR || (m.fail_at && m.transfers == m.fail_at) || wlen != 1) {
        return -1;
    }
    if (w[0] == UL_REG_STATUS && rlen == UL_STATUS_LEN) {
        uint8_t flags = 0;
        if (m.ready) {
            flags |= UL_FLAG_READY;
        }
        if (m.ram[0xCF00] != m.seen_req) {
            flags |= UL_FLAG_REQUEST;
            m.seen_req = m.ram[0xCF00];
        }
        if (!memcmp(&m.ram[0xCF04], "LNCH", 4)) {
            flags |= UL_FLAG_LAUNCHER;
        }
        if (m.started) {
            flags |= UL_FLAG_STARTED;
        }
        const uint8_t s[UL_STATUS_LEN] = {m.state, m.session, (uint8_t)m.next, (uint8_t)(m.next >> 8),
                                          m.error, flags,     m.ram[0xCF00],   0};
        memcpy(r, s, sizeof(s));
        return 0;
    }
    if (w[0] == UL_REG_PEEK && rlen == m.peek_n) {
        for (size_t i = 0; i < rlen; i++) {
            r[i] = m.ram[(uint16_t)(m.peek_addr + i)];
        }
        return 0;
    }
    return -1;
}

static void link_wait_ms(void *ctx, uint32_t ms) {
    (void)ctx;
    for (; ms; ms--) {
        now++;
        model_tick();
    }
}

static const ul_link_t link = {link_write, link_write_read, NULL, UL_ADDR, link_wait_ms};

// ---- The card -----------------------------------------------------------------------

typedef struct {
    uint8_t *mem;
    uint32_t blocks;
} ramdisk_t;

// The state machine while the card starts, or is read (sd_service()).
static void (*during_mount)(void), (*during_read)(void);

static bool rd_read(void *ctx, uint32_t lba, uint8_t *buf, uint32_t count) {
    if (during_read) {
        during_read();
        during_read = NULL;
    }
    ramdisk_t *d = ctx;
    if (lba + count > d->blocks) {
        return false;
    }
    memcpy(buf, d->mem + 512u * lba, 512u * count);
    return true;
}

static bool rd_write(void *ctx, uint32_t lba, const uint8_t *buf, uint32_t count) {
    ramdisk_t *d = ctx;
    if (lba + count > d->blocks) {
        return false;
    }
    memcpy(d->mem + 512u * lba, buf, 512u * count);
    return true;
}

static uint32_t rd_blocks(void *ctx) {
    return ((ramdisk_t *)ctx)->blocks;
}

static FATFS fs;
static ramdisk_t rd;
static c64sd_blockdev_t dev;
static unsigned mounts;

static FRESULT mount(void *ctx) {
    (void)ctx;
    mounts++;
    if (during_mount) {
        during_mount();
    }
    if (m.no_card) {
        return FR_NOT_READY;
    }
    return FR_OK;
}

static void put(const char *path, const void *data, uint32_t len) {
    FIL f;
    UINT n;
    FRESULT r = f_open(&f, path, FA_WRITE | FA_CREATE_ALWAYS);
    if (r == FR_OK) {
        r = f_write(&f, data, len, &n);
        (void)f_close(&f);
    }
    if (r != FR_OK) {
        printf("cannot write %s: %d\n", path, r);
        exit(EXIT_FAILURE);
    }
}

static uint8_t *basic_prg, *high_prg, *auto_prg;
static uint32_t basic_len, high_len, auto_len;
static uint8_t d64_files[3][3000];

static void make_card(void) {
    static BYTE work[FF_MAX_SS * 8];
    rd.blocks = 16384;  // 8 MB
    rd.mem = calloc(rd.blocks, 512);
    dev = (c64sd_blockdev_t){&rd, NULL, rd_read, rd_write, rd_blocks, false};
    c64sd_disk_attach(&dev);
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    if (f_mkfs("", &opt, work, sizeof(work)) != FR_OK || f_mount(&fs, "", 1) != FR_OK) {
        printf("cannot make the RAM disk\n");
        exit(EXIT_FAILURE);
    }
    basic_prg = make_prg(0x0801, 5000, 1, &basic_len);
    high_prg = make_prg(0xC000, 700, 2, &high_len);
    auto_prg = make_prg(0x02A7, 2000, 3, &auto_len);
    f_mkdir("/Games");
    f_mkdir("/Games/More games");
    f_mkdir("/Tools");
    f_mkdir("/Big");
    put("/zork.prg", basic_prg, basic_len);
    put("/Games/Basic game.prg", basic_prg, basic_len);
    put("/Games/high.PRG", high_prg, high_len);
    put("/Games/autostart.prg", auto_prg, auto_len);
    put("/Games/notes.txt", "hello", 5);
    const uint8_t pulses[8] = {0x30, 0x30, 0x42, 0x42, 0x30, 0x56, 0x56, 0x30};
    uint32_t tap_size;
    uint8_t *tap = make_tap(1, pulses, sizeof(pulses), sizeof(pulses), &tap_size);
    put("/Games/A_tape.tap", tap, tap_size);
    free(tap);
    // A .d64 with a BASIC program, a SEQ file and a program at $C000.
    d64b_t b;
    d64b_init(&b, 35, 0);
    for (unsigned i = 0; i < 3; i++) {
        fill(d64_files[i], sizeof(d64_files[i]), 50 + i);
    }
    d64_files[0][0] = 0x01;
    d64_files[0][1] = 0x08;
    d64_files[2][0] = 0x00;
    d64_files[2][1] = 0xC0;
    d64b_add(&b, "DISK GAME", 0x82, d64_files[0], 3000);
    d64b_add(&b, "README", 0x81, d64_files[1], 600);
    d64b_add(&b, "TOOL", 0x82, d64_files[2], 1200);
    put("/Games/disk.d64", b.data, b.size);
    free(b.data);
    // A .t64 with two programs.
    const t64_entry_t te[2] = {{"TAPE ONE", 0x0801, 900, 0, 1}, {"TAPE TWO", 0x1000, 400, 0, 1}};
    uint32_t tsize;
    uint8_t *t64 = make_t64(te, 2, 4, &tsize);
    put("/Games/tape.t64", t64, tsize);
    free(t64);
    // A folder with more entries than a page, and more than are kept.
    char name[64];
    for (unsigned i = 0; i < 45; i++) {
        snprintf(name, sizeof(name), "/Tools/tool %02u.prg", i);
        put(name, high_prg, high_len);
    }
    for (unsigned i = 0; i < LAUNCH_MAX_ENTRIES + 20; i++) {
        snprintf(name, sizeof(name), "/Big/f%04u.prg", i);
        put(name, high_prg, 40);
    }
    // A name too long to keep.
    char longname[160];
    memset(longname, 'x', sizeof(longname));
    memcpy(longname, "/Games/", 7);
    strcpy(longname + 110, ".prg");
    put(longname, high_prg, high_len);
}

// ---- The virtual Datasette (tape.c) on a port without timing ---------------------------

static c64tape_deck_t deck;
static c64tape_port_t port;
static uint32_t tring[64];
static c64tape_mark_t tmarks[32];
static uint32_t twritten;
static sv_tape_t tape;

// The state machine while PLAY fills the ring from the card. (The start of
// this small image is still in FatFs's buffer, so rd_read() is not called;
// tape_test has a reset in a real read.)
static void (*during_play)(void);

static void p_start(void *ctx) {
    (void)ctx;
    if (during_play) {
        during_play();
        during_play = NULL;
    }
    twritten = 0;
}
static void p_stop(void *ctx) {
    (void)ctx;
}
static void p_written(void *ctx, uint32_t words) {
    (void)ctx;
    twritten = words;
}
static uint32_t p_played(void *ctx) {
    (void)ctx;
    return twritten;
}
static bool p_idle(void *ctx) {
    (void)ctx;
    return false;
}
static bool p_sense_low(void *ctx) {
    (void)ctx;
    return m.sense;
}
static void p_sense_drive(void *ctx, bool low) {
    (void)ctx;
    if (low && !m.loading) {
        m.plays_early++;  // the KERNAL's interrupt would run the motor at READY
    }
    m.sense = low;
}
static bool p_motor_on(void *ctx) {
    (void)ctx;
    return m.loading;
}

static const char *hook_insert(void *ctx, const char *path) {
    (void)ctx;
    m.tape_inserts++;
    snprintf(m.tape_path, sizeof(m.tape_path), "%s", path);
    return sv_tape_insert(&tape, path);
}

static const char *hook_play(void *ctx) {
    (void)ctx;
    m.t_play = now;
    m.play_loading = m.loading;
    m.play_ndx = m.ram[0xC6];
    m.plays++;
    return m.play_error ? m.play_error : sv_tape_play(&tape);
}

// ---- The service ---------------------------------------------------------------------

static launch_t l;
static uint8_t fake_launcher[600];

static void log_line(void *ctx, const char *line) {
    (void)ctx;
    if (verbose) {
        printf("    t=%u %s\n", now, line);
    }
}

static void service_reset(void) {
    launch_config_t cfg;
    launch_default_config(&cfg);
    cfg.link = &link;
    cfg.reset_c64 = c64_reset;
    cfg.c64_running = c64_running;
    cfg.mount = mount;
    cfg.log = log_line;
    cfg.launcher = fake_launcher;
    cfg.launcher_len = sizeof(fake_launcher);
    cfg.launcher_load = 0xC000;
    launch_init(&l, &cfg);
}

static void run_ms(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        model_tick();
        if (m.pulsed) {  // c64_step() in supervisor.ino
            m.pulsed = false;
            launch_external_reset(&l);
            sv_tape_c64_stopped(&tape);
        }
        launch_step(&l, now);
        now++;
    }
}

static bool run_until_state(launch_state_t s, uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        if (l.state == s) {
            return true;
        }
        run_ms(1);
    }
    return l.state == s;
}

// ---- Tests of the load client -------------------------------------------------------

static void test_crc(void) {
    const uint8_t s[] = "123456789";
    CHECK(ul_crc16(0xFFFFu, s, 9) == 0x29B1u, "CRC-16/CCITT-FALSE check value: %04x", ul_crc16(0xFFFFu, s, 9));
    CHECK(ul_crc32(0, s, 9) == 0xCBF43926u, "CRC-32 check value: %08x", ul_crc32(0, s, 9));
    CHECK(ul_crc32(ul_crc32(0, s, 4), s + 4, 5) == 0xCBF43926u, "CRC-32 in parts");
}

static void test_client(void) {
    model_reset();
    static uint8_t data[1000];
    fill(data, sizeof(data), 9);
    ul_status_t st;
    CHECK(ul_write_raw(&link, 7, 0x4000, data, sizeof(data), &st) == UL_OK, "a raw write");
    CHECK(!memcmp(&m.ram[0x4000], data, sizeof(data)) && st.state == UL_STATE_COMMITTED, "lands in RAM");
    CHECK(m.chunks == 4, "in 4 chunks: %u", m.chunks);
    // U1401's main loop is busy for a while before it copies.
    m.raw_ms = 40;
    data[0] ^= 0xFF;
    CHECK(ul_write_raw(&link, 8, 0x4000, data, sizeof(data), &st) == UL_OK && m.ram[0x4000] == data[0],
          "a raw write that U1401 finishes after 40 ms");
    m.raw_ms = 1000;
    const uint32_t t0 = now;
    CHECK(ul_write_raw(&link, 9, 0x4000, data, sizeof(data), &st) == UL_ERR_REFUSED && now - t0 <= UL_RAW_WAIT_MS,
          "one that it never finishes: given up after %u ms", now - t0);
    // A wrong argument never reaches the bus.
    CHECK(ul_begin(&link, 1, 0xFF00, 0x200) == UL_ERR_ARGS, "past $FFFF");
    CHECK(ul_peek(&link, 0, data, 65) == UL_ERR_ARGS, "peek too long");
    memcpy(&m.ram[0xFFF0], "0123456789abcdef", 16);
    uint8_t p[16];
    CHECK(ul_peek(&link, 0xFFF0, p, 16) == UL_OK && !memcmp(p, "0123456789abcdef", 16), "peek");
    // A corrupted and a lost chunk are sent again.
    model_reset();
    static uint8_t big[20000];
    fill(big, sizeof(big), 4);
    m.corrupt_seq = 3;
    m.drop_seq = 40;
    CHECK(ul_write_raw(&link, 9, 0x2000, big, sizeof(big), &st) == UL_OK, "with a bad and a lost chunk");
    CHECK(!memcmp(&m.ram[0x2000], big, sizeof(big)), "all of it right");
    // A chunk that is always bad gives up after UL_RETRIES.
    model_reset();
    ul_send_t s;
    CHECK(ul_send_start(&s, &link, 3, 0x1000, big, 5000) == UL_OK, "begin");
    ul_result_t r = UL_PENDING;
    for (unsigned i = 0; i < 200 && r == UL_PENDING; i++) {
        m.corrupt_seq = 2;
        r = ul_send_step(&s);
    }
    CHECK(r == UL_ERR_RETRIES, "a chunk that never arrives: %s", ul_result_name(r));
    // Another session took over: refused.
    model_reset();
    CHECK(ul_send_start(&s, &link, 3, 0x1000, big, 5000) == UL_OK, "begin");
    (void)ul_send_step(&s);
    m.session = 99;
    for (unsigned i = 0; i < 40 && r != UL_ERR_REFUSED; i++) {
        r = ul_send_step(&s);
    }
    CHECK(r == UL_ERR_REFUSED, "another session: %s", ul_result_name(r));
}

// ---- Tests of the run flow -------------------------------------------------------------

static void check_untouched(const uint8_t *before, const char *what) {
    CHECK(!memcmp(before, m.ram, sizeof(m.ram)), "%s: the C64's RAM is untouched", what);
}

static void test_run(void) {
    model_reset();
    service_reset();
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now), "run a BASIC program");
    CHECK(m.resets == 1, "the C64 is reset");
    CHECK(run_until_state(LAUNCH_IDLE, 10000), "done: %s", launch_state_name(l.state));
    CHECK(!memcmp(&m.ram[0x0801], basic_prg + 2, basic_len - 2), "the program is in RAM");
    CHECK(!strcmp(m.typed, "RUN\r") && m.ram[0xC6] == 4, "RUN typed");
    const uint16_t end = (uint16_t)(0x0801 + basic_len - 2);
    CHECK(m.ram[0x2D] == (end & 0xFF) && m.ram[0x2E] == end >> 8, "VARTAB = end");
    CHECK(m.chunks_before_run > 0, "sent while the C64 resets: %u of %u chunks", m.chunks_before_run, m.chunks);
    CHECK(l.runs == 1 && l.failures == 0 && !l.error_text[0], "no error: %s", l.error_text);

    // Start modes.
    CHECK(launch_mode_for(0x0801, 0x2000, false) == UL_MODE_BASIC, "BASIC");
    CHECK(launch_mode_for(0x02A7, 0x0400, false) == UL_MODE_AUTOSTART, "autostart over the vectors");
    CHECK(launch_mode_for(0x0326, 0x0328, false) == UL_MODE_AUTOSTART, "autostart, CHROUT only");
    CHECK(launch_mode_for(0x0334, 0x0400, false) == UL_MODE_NONE, "after the vectors");
    CHECK(launch_mode_for(0xC000, 0xC100, false) == UL_MODE_NONE, "elsewhere: none");
    CHECK(launch_mode_for(0x0801, 0x2000, true) == UL_MODE_NONE, "load only");

    model_reset();
    CHECK(launch_run_path(&l, "/Games/autostart.prg", NULL, false, now) && run_until_state(LAUNCH_IDLE, 10000),
          "an autostart file");
    CHECK(!strcmp(m.typed, "\r") && !memcmp(&m.ram[0x02A7], auto_prg + 2, auto_len - 2), "Return only");

    model_reset();
    CHECK(launch_run_path(&l, "/Games/disk.d64", "tool", false, now) && run_until_state(LAUNCH_IDLE, 10000),
          "a file in a .d64, by name in any case");
    CHECK(!memcmp(&m.ram[0xC000], d64_files[2] + 2, 1198) && m.typed[0] == '\0', "loaded, nothing typed");

    model_reset();
    CHECK(launch_run_path(&l, "/Games/tape.t64", "TAPE ONE", false, now) && run_until_state(LAUNCH_IDLE, 10000),
          "a file in a .t64");
    CHECK(!strcmp(m.typed, "RUN\r"), "RUN typed");

    model_reset();
    CHECK(!launch_run_path(&l, "/Games/disk.d64", "NOPE", false, now) && !strcmp(l.error_text, "NOT FOUND"),
          "no such file in the image: %s", l.error_text);
    CHECK(!launch_run_path(&l, "/missing.prg", NULL, false, now) && !strcmp(l.error_text, "NOT FOUND"),
          "no such file: %s", l.error_text);
    CHECK(!launch_run_path(&l, "/Games/disk.d64", NULL, false, now) &&
              !strcmp(l.error_text, "NAME A FILE IN THE IMAGE"),
          "an image without a file name: %s", l.error_text);
    CHECK(!launch_run_path(&l, "/Games/tape.t64", "", false, now) &&
              !strcmp(l.error_text, "NAME A FILE IN THE IMAGE"),
          "an image with an empty file name: %s", l.error_text);
    CHECK(m.resets == 0, "and no reset for those");

    // The arguments of `run`: the image ends at the first .d64 or .t64
    // before a space, whatever dots the file's name has.
    const struct {
        const char *line, *image, *file;
    } splits[] = {
        {"disk.d64 v1.2 demo", "disk.d64", "v1.2 demo"}, {"/a.b/TAPE.T64 one", "/a.b/TAPE.T64", "one"},
        {"disk.d64", "disk.d64", NULL},                  {"/my game.prg", "/my game.prg", NULL},
        {"disk.d64 ", "disk.d64", ""},                   {"x.d6", "x.d6", NULL},
    };
    for (unsigned i = 0; i < sizeof(splits) / sizeof(splits[0]); i++) {
        char line[40];
        strcpy(line, splits[i].line);
        const char *file = launch_split_image(line);
        CHECK(!strcmp(line, splits[i].image) &&
                  (splits[i].file ? file && !strcmp(file, splits[i].file) : file == NULL),
              "split \"%s\": \"%s\", \"%s\"", splits[i].line, line, file ? file : "(none)");
    }

    // Session numbers go round without 0.
    model_reset();
    l.session = 255;
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now) && l.session == 1, "the session after 255: %u",
          l.session);
    CHECK(run_until_state(LAUNCH_IDLE, 10000), "done");

    // Faults: nothing reaches the C64's RAM.
    static uint8_t before[65536];
    model_reset();
    m.fail_at = 10;  // a chunk
    memcpy(before, m.ram, sizeof(before));
    const uint32_t failed = l.failures;
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now) && run_until_state(LAUNCH_IDLE, 10000),
          "a link error");
    CHECK(l.failures == failed + 1 && !strcmp(l.error_text, "LINK ERROR"), "reported: %s", l.error_text);
    check_untouched(before, "link error");

    model_reset();
    m.never_ready = true;
    memcpy(before, m.ram, sizeof(before));
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now) && run_until_state(LAUNCH_IDLE, 20000),
          "BASIC never at READY");
    CHECK(!strcmp(l.error_text, "LOAD: NO-READY"), "reported: %s", l.error_text);
    check_untouched(before, "no READY");

    model_reset();
    m.corrupt_seq = 5;
    m.drop_seq = 12;
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now) && run_until_state(LAUNCH_IDLE, 10000) &&
              !l.error_text[0],
          "a bad and a lost chunk are sent again: %s", l.error_text);
    CHECK(!memcmp(&m.ram[0x0801], basic_prg + 2, basic_len - 2) && l.send.resends_total >= 1,
          "and the program is right (%u resends)", l.send.resends_total);

    model_reset();
    m.no_card = true;
    CHECK(!launch_run_path(&l, "/zork.prg", NULL, false, now) && !strcmp(l.error_text, "NO CARD"), "no card: %s",
          l.error_text);

    // A file past $FFFF.
    static uint8_t past[0x300];
    past[0] = 0x00;
    past[1] = 0xFE;
    CHECK(!launch_run_mem(&l, past, sizeof(past), false, now) && !strcmp(l.error_text, "FILE PAST $FFFF"),
          "past $FFFF: %s", l.error_text);
}

// ---- Tests of the launcher service -------------------------------------------------------

static uint8_t lseq;

static void launcher_magic(bool on) {
    memcpy(&m.ram[LAUNCH_MB_REQ + 4], on ? "LNCH" : "\0\0\0\0", 4);
    m.ram[LAUNCH_MB_REQ + 8] = 1;
}

// The launcher: a request, then wait for its answer (RSP_SEQ).
static bool ask(uint8_t cmd, uint16_t arg) {
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = cmd;
    m.ram[LAUNCH_MB_REQ + 2] = (uint8_t)arg;
    m.ram[LAUNCH_MB_REQ + 3] = (uint8_t)(arg >> 8);
    m.ram[LAUNCH_MB_REQ] = lseq;
    for (unsigned i = 0; i < 500; i++) {
        if (m.ram[LAUNCH_MB_RSP] == lseq) {
            return true;
        }
        run_ms(1);
    }
    return false;
}

static unsigned r8(unsigned off) {
    return m.ram[LAUNCH_MB_RSP + off];
}
static unsigned r16(unsigned off) {
    return m.ram[LAUNCH_MB_RSP + off] | m.ram[LAUNCH_MB_RSP + off + 1] << 8;
}

static void text_at(unsigned addr, unsigned n, char *out) {
    unsigned i = 0;
    for (; i < n; i++) {
        out[i] = (char)m.ram[addr + i];
    }
    while (i && out[i - 1] == ' ') {
        i--;
    }
    out[i] = '\0';
}

static void title(char *out) {
    text_at(LAUNCH_MB_RSP + 16, 32, out);
}

static void entry(unsigned i, char *name, unsigned *kind, unsigned *size) {
    const unsigned a = LAUNCH_MB_RSP + 48 + 32 * i;
    *kind = m.ram[a];
    *size = m.ram[a + 2] | m.ram[a + 3] << 8;
    text_at(a + 4, 28, name);
}

static int find(const char *want) {
    char name[40];
    unsigned kind, size;
    for (unsigned i = 0; i < r8(6); i++) {
        entry(i, name, &kind, &size);
        if (!strcmp(name, want)) {
            return (int)(r16(4) + i);
        }
    }
    return -1;
}

static void start_launcher(void) {
    // Junk from an earlier run in the mailbox areas.
    memset(&m.ram[LAUNCH_MB_RSP], 0x55, 0x310);
    launcher_magic(true);
    m.ram[LAUNCH_MB_REQ] = 0x77;
    CHECK(launch_start_launcher(&l, now), "start the launcher");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "it runs: %s %s", launch_state_name(l.state), l.error_text);
    CHECK(!memcmp(&m.ram[0xC000], fake_launcher, sizeof(fake_launcher)), "the program is at $C000");
    CHECK(!strcmp(m.typed, "SYS49152\r"), "SYS 49152 typed: %s", m.typed);
    bool zero = true;
    for (unsigned a = 0xC000 + sizeof(fake_launcher); a < LAUNCH_MB_REQ + 16; a++) {
        zero = zero && m.ram[a] == 0;
    }
    CHECK(zero, "the answer and request areas are cleared");
    // The launcher starts: its first sequence number follows RSP_SEQ.
    lseq = m.ram[LAUNCH_MB_RSP];
    launcher_magic(true);
}

// A whole reset within one wait for the card: by the end the C64 runs
// again, and its RAM still holds the launcher's magic. The KERNAL has
// cleared the keyboard buffer.
static void short_reset(void) {
    c64_reset(NULL);
    launch_c64_stopped(&l);
    sv_tape_c64_stopped(&tape);
    m.ram[0xC6] = 0;
    memset(&m.ram[0x0277], 0, 10);
    m.running = true;
    m.ready = true;
}

// What the launcher asks for while the reset button is pressed gets no
// answer, and the service ends.
static void reset_during(uint8_t cmd, uint16_t arg, bool in_read) {
    static uint8_t before[LAUNCH_RSP_SIZE];
    start_launcher();
    CHECK(ask(1, 0xFFFF), "running");
    const unsigned resets = m.resets, runs = l.runs;
    memcpy(before, &m.ram[LAUNCH_MB_RSP], sizeof(before));
    if (in_read) {
        during_read = short_reset;
    } else {
        during_mount = short_reset;
        l.listed = false;  // as after a card change: the card is mounted again
    }
    CHECK(!ask(cmd, arg), "cmd %u: no answer after the reset", cmd);
    CHECK(!during_read, "cmd %u: the card was read", cmd);
    during_mount = during_read = NULL;
    CHECK(l.state == LAUNCH_IDLE, "cmd %u: the service has ended: %s", cmd, launch_state_name(l.state));
    CHECK(!memcmp(before, &m.ram[LAUNCH_MB_RSP], sizeof(before)), "cmd %u: RAM is untouched", cmd);
    CHECK(m.resets == resets + 1 && l.runs == runs, "cmd %u: no run, no second reset", cmd);
}

static void test_reset_in_card_wait(void) {
    model_reset();
    service_reset();
    fill(fake_launcher, sizeof(fake_launcher), 77);
    reset_during(1, 0xFFFF, false);  // LIST
    reset_during(4, 3, false);       // RUN of an old page
    reset_during(4, 3, true);        // RUN, reading the file
    model_reset();
    service_reset();
    start_launcher();
    CHECK(ask(1, 0xFFFF), "it starts again afterwards");
    // The run's own reset, hidden in a wait for the card by the drive.
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now), "a run");
    m.running = m.ready = true;
    launch_c64_stopped(&l);
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !l.error_text[0], "a run whose reset was hidden: %s \"%s\"",
          launch_state_name(l.state), l.error_text);
}

static void test_launcher(void) {
    model_reset();
    service_reset();
    fill(fake_launcher, sizeof(fake_launcher), 77);
    start_launcher();
    // The launcher's magic is there before its first request (it draws the
    // screen in between): nothing to answer yet.
    run_ms(100);
    CHECK(l.state == LAUNCH_SERVE && l.requests == 0 && !l.error_text[0], "no request yet: %u \"%s\"", l.requests,
          l.error_text);

    char t[40], name[40];
    unsigned kind, size;
    CHECK(ask(1, 0xFFFF), "LIST $FFFF answered");
    CHECK(m.raw_seq_last_ok, "RSP_SEQ written last, alone");
    title(t);
    CHECK(r8(1) == 0 && !strcmp(t, "/") && r16(2) == 4 && r8(6) == 4 && r16(4) == 0 && r16(8) == 0,
          "the root: status %u, \"%s\", total %u count %u", r8(1), t, r16(2), r8(6));
    entry(0, name, &kind, &size);
    CHECK(kind == 1 && !strcmp(name, "BIG") && size == 0xFFFF, "folders first, sorted: %s %u", name, kind);
    entry(2, name, &kind, &size);
    CHECK(kind == 1 && !strcmp(name, "TOOLS"), "TOOLS: %s", name);
    entry(3, name, &kind, &size);
    CHECK(kind == 5 && !strcmp(name, "ZORK.PRG") && size == (basic_len + 253) / 254, "then the files: %s %u %u", name,
          kind, size);

    // Into a folder.
    const int games = find("GAMES");
    CHECK(games == 1 && ask(2, (uint16_t)games), "OPEN GAMES");
    title(t);
    CHECK(r8(1) == 0 && !strcmp(t, "/GAMES"), "title %s", t);
    CHECK(r16(2) == 7, "7 entries, without notes.txt and the long name: %u", r16(2));
    entry(0, name, &kind, &size);
    CHECK(kind == 1 && !strcmp(name, "MORE GAMES"), "subfolder first: %s", name);
    CHECK(find("A" "\xA4" "TAPE.TAP") >= 0, "underscore as PETSCII $A4");
    const int disk = find("DISK.D64"), tap = find("A\xA4TAPE.TAP"), high = find("HIGH.PRG");
    CHECK(disk >= 0 && tap >= 0 && high >= 0, "the files are there");

    // Errors keep the page.
    const unsigned total = r16(2);
    CHECK(ask(2, (uint16_t)high) && r8(1) == 1, "OPEN on a program is an error");
    text_at(LAUNCH_MB_RSP + 16, 32, t);
    CHECK(!strcmp(t, "NOT A FOLDER OR IMAGE") && r16(2) == total, "text \"%s\", page kept", t);
    CHECK(ask(2, (uint16_t)tap) && r8(1) == 1, "OPEN on a .tap");
    text_at(LAUNCH_MB_RSP + 16, 32, t);
    CHECK(!strcmp(t, "TAP: USE THE DATASETTE"), "text \"%s\"", t);
    CHECK(ask(4, (uint16_t)tap) && r8(1) == 1, "RUN on a .tap is an error too");
    CHECK(ask(2, 999) && r8(1) == 1, "OPEN past the end");

    // Into an image, and back.
    CHECK(ask(2, (uint16_t)disk) && r8(1) == 0, "OPEN DISK.D64");
    title(t);
    CHECK(!strcmp(t, "/GAMES/DISK.D64") && r16(2) == 3, "\"%s\", %u files", t, r16(2));
    entry(0, name, &kind, &size);
    CHECK(kind == 5 && !strcmp(name, "DISK GAME") && size == 12, "in directory order: %s %u %u", name, kind, size);
    entry(1, name, &kind, &size);
    CHECK(kind == 6 && !strcmp(name, "README"), "a SEQ file: %s %u", name, kind);
    CHECK(ask(2, 0) && r8(1) == 1, "no image in an image");
    CHECK(ask(4, 1) && r8(1) == 1, "RUN a SEQ file is an error");
    CHECK(ask(3, 0) && r8(1) == 0, "BACK");
    title(t);
    CHECK(!strcmp(t, "/GAMES") && r16(8) == (unsigned)disk, "back in /GAMES with the image selected: %u", r16(8));
    const int tape = find("TAPE.T64");
    CHECK(ask(2, (uint16_t)tape) && r16(2) == 2, "OPEN TAPE.T64: %u", r16(2));
    entry(1, name, &kind, &size);
    CHECK(!strcmp(name, "TAPE TWO"), "%s", name);
    CHECK(ask(3, 0) && ask(3, 0), "BACK twice");
    title(t);
    CHECK(!strcmp(t, "/") && r16(8) == (unsigned)games, "the root, GAMES selected: %u", r16(8));
    CHECK(ask(3, 0) && r8(1) == 0, "BACK at the root stays there");

    // Paging.
    CHECK(ask(2, 2) && r16(2) == 45 && r8(6) == 20, "TOOLS: 45 entries, a page of 20");
    CHECK(ask(1, 20) && r16(4) == 20 && r8(6) == 20, "second page");
    entry(0, name, &kind, &size);
    CHECK(!strcmp(name, "TOOL 20.PRG"), "%s", name);
    CHECK(ask(1, 40) && r16(4) == 40 && r8(6) == 5, "last page");
    CHECK(ask(1, 300) && r16(4) == 40 && r8(6) == 5, "past the end: the last page");
    CHECK(ask(3, 0) && ask(2, 0) && r16(2) == LAUNCH_MAX_ENTRIES, "BIG: kept %u", r16(2));
    title(t);
    CHECK(strstr(t, "(FIRST 512)") != NULL, "the title says so: %s", t);
    CHECK(ask(3, 0), "back");

    // No card, then the card again.
    m.no_card = true;
    l.listed = false;
    CHECK(ask(1, 0) && r8(1) == 1, "no card");
    text_at(LAUNCH_MB_RSP + 16, 32, t);
    CHECK(!strcmp(t, "NO CARD"), "%s", t);
    m.no_card = false;
    CHECK(ask(1, 0) && r8(1) == 0, "the card again");

    // A request that is written twice with the same sequence number is
    // answered once.
    const unsigned reqs = l.requests;
    run_ms(200);
    CHECK(l.requests == reqs, "no request without a new sequence number");

    // Run a file of an image: reset, load, no answer.
    CHECK(ask(2, (uint16_t)games), "into GAMES");
    CHECK(ask(2, (uint16_t)disk), "into DISK.D64");
    const unsigned resets = m.resets;
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = 4;
    m.ram[LAUNCH_MB_REQ + 2] = 0;
    m.ram[LAUNCH_MB_REQ + 3] = 0;
    m.ram[LAUNCH_MB_REQ] = lseq;
    run_ms(100);
    CHECK(m.resets == resets + 1, "RUN resets the C64");
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !l.error_text[0], "and loads: %s", l.error_text);
    CHECK(!memcmp(&m.ram[0x0801], d64_files[0] + 2, 2998) && !strcmp(m.typed, "RUN\r"), "DISK GAME runs");
    CHECK(m.ram[LAUNCH_MB_RSP] != lseq, "no answer to RUN");

    // The next start opens where the user was.
    start_launcher();
    CHECK(ask(1, 0xFFFF), "LIST $FFFF");
    title(t);
    CHECK(!strcmp(t, "/GAMES/DISK.D64") && r16(8) == 0, "back in the image: %s", t);

    // LOAD of the third file: start mode none.
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = 5;
    m.ram[LAUNCH_MB_REQ + 2] = 2;
    m.ram[LAUNCH_MB_REQ + 3] = 0;
    m.ram[LAUNCH_MB_REQ] = lseq;
    CHECK(run_until_state(LAUNCH_RESET, 200) && run_until_state(LAUNCH_IDLE, 10000), "LOAD TOOL");
    CHECK(m.typed[0] == '\0' && !memcmp(&m.ram[0xC000], d64_files[2] + 2, 1198), "loaded, nothing typed");

    // QUIT ends the service.
    start_launcher();
    CHECK(ask(1, 0xFFFF), "running");
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = 6;
    m.ram[LAUNCH_MB_REQ] = lseq;
    launcher_magic(false);
    CHECK(run_until_state(LAUNCH_IDLE, 200), "QUIT: %s", launch_state_name(l.state));

    // Magic gone without QUIT (the program was overwritten).
    start_launcher();
    CHECK(ask(1, 0xFFFF), "running");
    launcher_magic(false);
    CHECK(run_until_state(LAUNCH_IDLE, 200), "no magic: the launcher ended");

    // A reset while it runs.
    start_launcher();
    c64_reset(NULL);
    CHECK(run_until_state(LAUNCH_IDLE, 200), "a reset ends it");

    // A launcher that never starts.
    CHECK(launch_start_launcher(&l, now), "start");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "committed");
    launcher_magic(false);
    CHECK(run_until_state(LAUNCH_IDLE, 5000) && !strcmp(l.error_text, "LAUNCHER DID NOT START"), "%s",
          l.error_text);

    // A run is refused while another one is on its way.
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now), "a run");
    CHECK(!launch_start_launcher(&l, now) && !launch_run_path(&l, "/zork.prg", NULL, false, now), "a second is refused");
    CHECK(run_until_state(LAUNCH_IDLE, 10000), "done");
}

// Holds the button for ms, with `cancel` (a cold reset) from cancel_ms on.
static void press(unsigned ms, unsigned cancel_ms) {
    for (unsigned i = 0; i <= ms; i++) {
        launch_button(&l, true, i >= cancel_ms, now);
        if (i < ms) {
            run_ms(1);
        }
    }
}

static void test_hotkey(void) {
    model_reset();
    service_reset();
    press(LAUNCH_HOTKEY_MS - 1, 0xFFFFFFFFu);
    launch_button(&l, false, false, now);
    CHECK(l.state == LAUNCH_IDLE && m.resets == 0, "released after 1999 ms: nothing");
    // Held on: nothing until the release, and then once the C64 runs again.
    press(4999, 0xFFFFFFFFu);
    CHECK(l.state == LAUNCH_IDLE && m.resets == 0, "held for 4999 ms: nothing yet");
    m.running = false;  // the release check
    launch_button(&l, false, false, now);
    CHECK(l.state == LAUNCH_IDLE && m.resets == 0, "released: waits for `running`");
    m.running = true;
    launch_button(&l, false, false, now);
    CHECK(l.state == LAUNCH_RESET && m.resets == 1, "the launcher starts");
    for (unsigned i = 0; i < 100; i++) {
        launch_button(&l, false, false, now);
        run_ms(1);
    }
    CHECK(m.resets == 1, "once per press");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");
    // 2 s are enough.
    press(LAUNCH_HOTKEY_MS, 0xFFFFFFFFu);
    launch_button(&l, false, false, now);
    CHECK(l.state == LAUNCH_RESET && m.resets == 2, "released after 2000 ms: the launcher starts again");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");
    // Held for 5 s: a cold reset, not the launcher.
    press(5500, 5000);
    launch_button(&l, false, false, now);
    CHECK(m.resets == 2, "5 s: no launcher");
    // The C64 goes off between the release and `running`.
    press(3000, 0xFFFFFFFFu);
    m.running = false;
    launch_button(&l, false, false, now);
    launch_button(&l, false, true, now);
    m.running = true;
    launch_button(&l, false, false, now);
    CHECK(m.resets == 2, "switched off: no launcher");
}

// Alt + F12 on the USB keyboard, through U1501's EVENTS (#12).
static void test_usb_hotkey(void) {
    model_reset();
    keys_reset();
    service_reset();
    run_ms(500);
    CHECK(l.keys_errors == 3 && l.state == LAUNCH_IDLE && m.resets == 0,
          "no U1501 at 0x41: only errors counted (%u)", (unsigned)l.keys_errors);
    // After three in a row it is asked once a second.
    run_ms(10000);
    CHECK(l.keys_errors >= 12 && l.keys_errors <= 14, "10 s later: %u errors", (unsigned)l.keys_errors);

    // One good poll, and it is every 50 ms again.
    k.present = true;
    for (unsigned i = 0; i < 1100 && !k.reads; i++) {
        run_ms(1);
    }
    CHECK(k.reads == 1, "asked again within a second");
    k.reads = 0;
    run_ms(500);
    CHECK(k.reads >= 9 && k.reads <= 11, "polled every 50 ms: %u reads in 500 ms", k.reads);
    CHECK(k.min_gap >= 50, "never more often than every 50 ms: %u", (unsigned)k.min_gap);
    CHECK(k.writes == 0 && m.resets == 0, "nothing pressed: no clear, no start");

    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 1 && l.state != LAUNCH_IDLE && m.resets == 1, "Alt + F12: the launcher starts: %s %u",
          launch_state_name(l.state), m.resets);
    CHECK(k.events == 0 && k.writes == 1, "and the bit is cleared");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served: %s %s", launch_state_name(l.state), l.error_text);
    CHECK(m.resets == 1 && l.usb_hotkeys == 1, "once for one press");

    // While the launcher runs: the hotkey starts it again, as the button does.
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 2 && m.resets == 2, "again while the launcher runs: a new start");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served again");

    // A press during a run is taken and ignored, not kept for later.
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now), "a run");
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 3 && k.events == 0, "a press during the run is taken and cleared");
    CHECK(run_until_state(LAUNCH_IDLE, 10000), "the run ends: %s %s", launch_state_name(l.state), l.error_text);
    const unsigned resets = m.resets;
    run_ms(500);
    CHECK(m.resets == resets && l.state == LAUNCH_IDLE, "and nothing starts afterwards");

    // A failed read loses nothing: the bit is still there next time.
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    k.fail_reads = 2;
    run_ms(120);
    CHECK(l.usb_hotkeys == 3 && k.events, "two failed reads: not taken yet");
    run_ms(60);
    CHECK(l.usb_hotkeys == 4 && m.resets == resets + 1 && k.events == 0, "then taken once");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");

    // A failed clear: the same press is seen again, cleared, and not taken twice.
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    k.fail_writes = 2;
    run_ms(60);
    CHECK(l.usb_hotkeys == 5 && k.events, "taken, the clear failed");
    run_ms(200);
    CHECK(l.usb_hotkeys == 5 && k.events == 0, "cleared later, still one press: %u", (unsigned)l.usb_hotkeys);
    CHECK(m.resets == resets + 2, "one start for it");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");

    // A new press right after a good clear is a new press.
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 6, "a press");
    run_ms(10);
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 7 && k.events == 0, "the next press, 10 ms after the clear, counts too");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");

    // Every clear fails, then U1501 starts again (EVENTS 0): the next press
    // is a new one.
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    k.fail_writes = 100000;
    run_ms(60);
    CHECK(l.usb_hotkeys == 8 && k.events, "taken, the clear failed");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");
    CHECK(l.usb_hotkeys == 8 && k.events, "the clears keep failing, still one press");
    k.events = 0;  // U1501 restarted
    k.fail_writes = 0;
    run_ms(1010);  // the failed clears slowed the polls down
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(l.usb_hotkeys == 9 && k.events == 0, "after EVENTS read 0, a new press counts: %u", (unsigned)l.usb_hotkeys);
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");

    // Not polled while the C64 is off or in reset.
    m.running = false;
    const unsigned reads = k.reads;
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    for (unsigned i = 0; i < 300; i++) {
        m.running = false;  // held there, against the model's own release
        launch_step(&l, now);
        now++;
    }
    CHECK(k.reads == reads, "no polls while not running");
    m.running = true;
    m.ready = true;
    k.events = 0;

    // An older U1501 firmware: 0xFF, never a start.
    k.old_firmware = true;
    const unsigned taken = l.usb_hotkeys, writes = k.writes, resets_before = m.resets;
    run_ms(1000);
    CHECK(l.usb_hotkeys == taken && k.writes == writes && m.resets == resets_before, "0xFF is no press");
    k.old_firmware = false;

    // Off in the configuration.
    model_reset();
    keys_reset();
    k.present = true;
    service_reset();
    l.cfg.keys_poll_ms = 0;
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(500);
    CHECK(k.reads == 0 && l.usb_hotkeys == 0, "keys_poll_ms 0: no polls");
    keys_reset();  // no press left for the next test
}

// Alt + F11: the next disk of the virtual drive (#99), without a reset.
static unsigned swaps;
static bool swap_ok;
static bool swap_disk(void *ctx) {
    (void)ctx;
    swaps++;
    return swap_ok;
}

static void test_swap_key(void) {
    model_reset();
    keys_reset();
    service_reset();
    k.present = true;
    swaps = 0;
    swap_ok = true;
    l.cfg.swap_disk = swap_disk;
    k.events = LAUNCH_KEYS_EVENT_SWAP;
    run_ms(60);
    CHECK(swaps == 1 && k.events == 0 && k.writes == 1, "one press: %u swaps", swaps);
    run_ms(300);
    CHECK(swaps == 1 && m.resets == 0 && l.usb_hotkeys == 0 && l.state == LAUNCH_IDLE, "nothing else happens");
    // The clear fails: one press all the same. The other key still counts then.
    k.events = LAUNCH_KEYS_EVENT_SWAP;
    k.fail_writes = 2;
    run_ms(60);
    CHECK(swaps == 2 && k.events, "taken, the clear failed");
    k.events |= LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(50);
    CHECK(swaps == 2 && l.usb_hotkeys == 1 && m.resets == 1, "Alt + F12 before the clear: %u swaps, %u starts", swaps,
          (unsigned)l.usb_hotkeys);
    run_ms(200);
    CHECK(swaps == 2 && l.usb_hotkeys == 1 && k.events == 0, "both cleared, both taken once");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");
    // While the launcher or a program starts, and when the last one waits.
    swap_ok = false;
    k.events = LAUNCH_KEYS_EVENT_SWAP;
    run_ms(60);
    CHECK(swaps == 3 && k.events == 0 && l.state == LAUNCH_SERVE, "a refused press is not kept");
    // Both at once.
    k.events = LAUNCH_KEYS_EVENT_SWAP | LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(60);
    CHECK(swaps == 4 && l.usb_hotkeys == 2 && k.events == 0, "both keys at once");
    CHECK(run_until_state(LAUNCH_SERVE, 10000), "served");
    // A build without the virtual drive: only cleared.
    l.cfg.swap_disk = NULL;
    k.events = LAUNCH_KEYS_EVENT_SWAP;
    run_ms(60);
    CHECK(swaps == 4 && k.events == 0 && l.state == LAUNCH_SERVE, "no virtual drive");
    // Other bits are not defined.
    k.events = 0x04 | LAUNCH_KEYS_EVENT_SWAP;
    run_ms(60);
    CHECK(swaps == 4 && k.events, "an unknown bit: left alone");
    keys_reset();
}

// The .d64 that a program comes from, into the virtual drive (#99).
static unsigned disks, disks_early;
static char disk_path[LAUNCH_PATH_MAX];
static void insert_disk(void *ctx, const char *path) {
    (void)ctx;
    disks++;
    // ~RESET is high again, and U1401 has not been told to start anything.
    disks_early += !m.resets || !m.running || m.reset_asked || m.state != UL_STATE_COMPLETE;
    snprintf(disk_path, sizeof(disk_path), "%s", path);
}

static void tape_service(void);
static void disk_service(void) {
    model_reset();
    tape_service();
    l.cfg.insert_disk = insert_disk;
    disks = disks_early = 0;
    disk_path[0] = '\0';
}

static void disk_was(const char *what, const char *path) {
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !l.error_text[0], "%s: %s \"%s\"", what, launch_state_name(l.state),
          l.error_text);
    CHECK(disks == (path[0] ? 1u : 0u) && !strcmp(disk_path, path), "%s: %u disks, \"%s\"", what, disks, disk_path);
    CHECK(!disks_early, "%s: between the reset and the start", what);
}

static void test_disk(void) {
    disk_service();
    CHECK(launch_run_path(&l, "/Games/disk.d64", "DISK GAME", false, now) && !disks, "run from a .d64");
    disk_was("run", "/Games/disk.d64");
    CHECK(!strcmp(m.typed, "RUN\r") && m.ram[0xBA] == 8, "it runs, and the last device is 8");
    disk_service();
    CHECK(launch_run_path(&l, "/Games/disk.d64", "TOOL", true, now), "load from a .d64");
    disk_was("load", "/Games/disk.d64");

    // The launcher: RUN and LOAD in the image that is open.
    for (unsigned cmd = 4; cmd <= 5; cmd++) {
        disk_service();
        fill(fake_launcher, sizeof(fake_launcher), 77);
        strcpy(l.path, "/Games");
        strcpy(l.image, "disk.d64");
        start_launcher();
        CHECK(ask(1, 0xFFFF) && r16(2) == 3 && !disks, "the image is open, no disk for the launcher itself");
        CHECK(ask(4, 1) && r8(1) == 1 && !disks, "a SEQ file does not start");
        lseq++;
        m.ram[LAUNCH_MB_REQ + 1] = (uint8_t)cmd;
        m.ram[LAUNCH_MB_REQ + 2] = 2;
        m.ram[LAUNCH_MB_REQ] = lseq;
        CHECK(run_until_state(LAUNCH_RESET, 200), "cmd %u", cmd);
        disk_was(cmd == 4 ? "RUN" : "LOAD", "/Games/disk.d64");
    }

    // Programs that do not come from a .d64 leave the drive as it is, also
    // after one that does.
    l.error_text[0] = '\0';
    disks = 0;
    disk_path[0] = '\0';
    CHECK(launch_run_path(&l, "/zork.prg", NULL, false, now), "run a .prg");
    disk_was(".prg", "");
    disk_service();
    CHECK(launch_run_path(&l, "/Games/tape.t64", "TAPE ONE", false, now), "run from a .t64");
    disk_was(".t64", "");
    disk_service();
    CHECK(launch_run_path(&l, "/Games/A_tape.tap", NULL, false, now), "run a .tap");
    disk_was(".tap", "");

    // A start that fails before the C64 is back changes nothing in the drive.
    disk_service();
    m.held = true;
    CHECK(launch_run_path(&l, "/Games/disk.d64", "DISK GAME", false, now) && run_until_state(LAUNCH_IDLE, 10000) &&
              !strcmp(l.error_text, "RESET HELD LOW"),
          "~RESET held: \"%s\"", l.error_text);
    m.held = false;
    run_ms(1000);
    CHECK(!disks, "no disk: %u", disks);
    disk_service();
    CHECK(!launch_run_path(&l, "/Games/disk.d64", "NOPE", false, now), "no such file");
    run_ms(1000);
    CHECK(!disks && !m.resets, "no disk and no reset");

    // A build without the virtual drive.
    disk_service();
    l.cfg.insert_disk = NULL;
    CHECK(launch_run_path(&l, "/Games/disk.d64", "DISK GAME", false, now), "without a drive");
    disk_was("without a drive", "");
    (void)sv_tape_eject(&tape);
}

// The main loop as in supervisor.ino, with the reset button held for ms (and
// ~RESET low all the while, a cold reset from 5 s on), then let go. Alt + F12
// is pressed at key_ms.
static void hold_button(unsigned ms, unsigned key_ms) {
    reset_now();
    for (unsigned i = 0; i < ms; i++) {
        if (i == key_ms) {
            k.events |= LAUNCH_KEYS_EVENT_HOTKEY;
        }
        m.t_reset = now;
        model_tick();
        launch_button(&l, true, i >= 5000, now);
        launch_step(&l, now);
        now++;
    }
}

static void main_ms(unsigned ms) {
    for (unsigned i = 0; i < ms; i++) {
        model_tick();
        launch_button(&l, false, false, now);
        launch_step(&l, now);
        now++;
    }
}

// Until the launcher is served, or 10 s, and 500 ms more: enough for another
// start, and less than the 3 s after which the service ends without a
// launcher in RAM.
static void settle(void) {
    for (unsigned i = 0; i < 10000 && l.state != LAUNCH_SERVE; i++) {
        main_ms(1);
    }
    main_ms(500);
}

// Alt + F12 together with the reset button, a cold reset and the start-up.
static void test_both_hotkeys(void) {
    enum { NO_KEY = 0xFFFFFFFF };
    static const struct {
        const char *what;
        unsigned hold_ms, key_ms;
        unsigned starts, keys;
    } cases[] = {
        {"button 1 s, no key", 1000, NO_KEY, 0, 0},
        {"button 3 s, no key", 3000, NO_KEY, 1, 0},
        {"button 6 s, no key", 6000, NO_KEY, 0, 0},
        {"key during a press of 1 s", 1000, 500, 1, 1},
        {"key during a press of 3 s: one start for both", 3000, 1000, 1, 1},
        {"key before the cold reset of a press of 6 s", 6000, 1000, 1, 1},
        {"key during the clear of a cold reset", 6000, 5500, 1, 1},
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        model_reset();
        keys_reset();
        service_reset();
        m.reset_later = true;
        k.present = true;
        main_ms(100);
        const unsigned reads = k.reads;
        hold_button(cases[i].hold_ms, cases[i].key_ms);
        CHECK(k.reads == reads && m.resets == 0 && l.state == LAUNCH_IDLE, "%s: nothing while ~RESET is low",
              cases[i].what);
        settle();
        CHECK(m.resets == cases[i].starts && l.usb_hotkeys == cases[i].keys, "%s: %u starts, %u keys", cases[i].what,
              m.resets, (unsigned)l.usb_hotkeys);
        CHECK(l.state == (cases[i].starts ? LAUNCH_SERVE : LAUNCH_IDLE) && l.failures == 0, "%s: ends in %s \"%s\"",
              cases[i].what, launch_state_name(l.state), l.error_text);
        CHECK(k.events == 0 && k.writes == cases[i].keys, "%s: the event is cleared, once", cases[i].what);
    }

    // One start for both, also when the first read after the reset fails.
    model_reset();
    keys_reset();
    service_reset();
    m.reset_later = true;
    k.present = true;
    main_ms(100);
    k.fail_reads = 1;
    hold_button(3000, 1000);
    settle();
    CHECK(m.resets == 1 && l.usb_hotkeys == 1 && k.events == 0 && l.state == LAUNCH_SERVE,
          "a failed read, then the key is dropped during the button's start: %u starts", m.resets);

    // The key first, then the button during the launcher's own reset.
    static const unsigned then_ms[] = {1000, 2050, 3000, 6000};
    for (size_t i = 0; i < sizeof(then_ms) / sizeof(then_ms[0]); i++) {
        model_reset();
        keys_reset();
        service_reset();
        m.reset_later = true;
        k.present = true;
        k.events = LAUNCH_KEYS_EVENT_HOTKEY;
        main_ms(60);
        CHECK(m.resets == 1 && k.events == 0, "the key starts the launcher");
        hold_button(then_ms[i], NO_KEY);
        settle();
        // 6 s: a cold reset ends the start under way, and BASIC stays.
        CHECK(l.state == (then_ms[i] < 5000 ? LAUNCH_SERVE : LAUNCH_IDLE), "then the button for %u ms: %s \"%s\"",
              then_ms[i], launch_state_name(l.state), l.error_text);
        CHECK(l.usb_hotkeys == 1 && m.resets <= 2, "no more starts than that: %u", m.resets);
    }

    // The key while the launcher runs, during a press of the button.
    model_reset();
    keys_reset();
    service_reset();
    m.reset_later = true;
    k.present = true;
    CHECK(launch_start_launcher(&l, now), "the launcher");
    settle();
    CHECK(l.state == LAUNCH_SERVE && m.resets == 1, "served");
    hold_button(3000, 1000);
    settle();
    CHECK(l.state == LAUNCH_SERVE && m.resets == 2 && l.usb_hotkeys == 1 && k.events == 0,
          "both while the launcher runs: one new start: %u", m.resets);

    // During the start-up: kept until the C64 runs.
    model_reset();
    keys_reset();
    service_reset();
    m.reset_later = true;
    k.present = true;
    reset_now();
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    for (unsigned i = 0; i < 1000; i++) {
        m.t_reset = now;
        launch_button(&l, false, true, now);
        launch_step(&l, now);
        now++;
    }
    CHECK(k.reads == 0 && m.resets == 0 && k.events, "start-up: not read yet");
    settle();
    CHECK(l.state == LAUNCH_SERVE && m.resets == 1 && l.usb_hotkeys == 1 && k.events == 0,
          "then the launcher starts once: %s", launch_state_name(l.state));
    keys_reset();  // no press left for the next test
}

// The service with the Datasette's hooks, a tape deck and the editor model.
static void tape_service(void) {
    service_reset();
    if (tape.open) {
        (void)sv_tape_eject(&tape);
    }
    port = (c64tape_port_t){NULL,   p_start,     p_stop,        p_written,  p_played,
                            p_idle, p_sense_low, p_sense_drive, p_motor_on, NULL};
    c64tape_config_t tc;
    c64tape_default_config(&tc, 150000000u, C64TAPE_PAL_PHI2_HZ);
    c64tape_deck_init(&deck, &port, &tc, tring, tmarks, 64);
    sv_tape_config_t cfg;
    sv_tape_default_config(&cfg);
    cfg.deck = &deck;
    cfg.mount = mount;
    cfg.log = log_line;
    sv_tape_init(&tape, &cfg);
    l.cfg.tape_insert = hook_insert;
    l.cfg.tape_play = hook_play;
    m.editor = true;
}

// After a tape run: reset, LOAD typed, PLAY once BASIC was in LOAD.
static void check_tape_run(const char *what, unsigned resets, bool load_only) {
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !l.error_text[0], "%s: %s", what, l.error_text);
    CHECK(m.resets == resets + 1, "%s: the C64 is reset", what);
    CHECK(!strcmp(m.tape_path, "/Games/A_tape.tap") && !strcmp(tape.path, "/Games/A_tape.tap"), "%s: %s in the deck",
          what, m.tape_path);
    CHECK(deck.state == C64TAPE_PLAYING && m.sense, "%s: PLAY pressed: %s", what, sv_tape_state_name(deck.state));
    CHECK(m.plays == 1 && m.play_loading && m.plays_early == 0, "%s: PLAY only once BASIC was in LOAD", what);
    CHECK(m.t_play - m.t_load <= 2 * l.cfg.poll_ms, "%s: PLAY %u ms after LOAD", what, m.t_play - m.t_load);
    if (load_only) {
        CHECK(m.play_ndx == 0 && m.ram[0xC6] == 0, "%s: only LOAD typed", what);
    } else {
        CHECK(m.play_ndx == 4 && !memcmp(&m.ram[0x0277], "RUN\r", 4), "%s: RUN waits in the buffer for the end of LOAD",
              what);
    }
    const unsigned last = (m.raw_commits - 1) % 8;
    CHECK(m.raw_base[last] == 0xC6 && m.raw_len[last] == 1, "%s: NDX written last, alone", what);
}

static void tape_request(uint8_t cmd, uint16_t arg) {
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = cmd;
    m.ram[LAUNCH_MB_REQ + 2] = (uint8_t)arg;
    m.ram[LAUNCH_MB_REQ + 3] = (uint8_t)(arg >> 8);
    m.ram[LAUNCH_MB_REQ] = lseq;
}

static void test_tape(void) {
    char t[40];
    // Without the Datasette's hooks a .tap is refused.
    model_reset();
    service_reset();
    CHECK(!launch_run_path(&l, "/Games/A_tape.tap", NULL, false, now) && !strcmp(l.error_text, "NO DATASETTE"),
          "no hooks: %s", l.error_text);

    // `run x.tap` over USB: LOAD and RUN typed.
    model_reset();
    tape_service();
    CHECK(launch_run_path(&l, "/Games/A_tape.tap", NULL, false, now), "run a .tap");
    CHECK(l.state == LAUNCH_RESET && deck.state == C64TAPE_STOPPED && !m.sense, "in the deck, not playing yet");
    check_tape_run("run", 0, false);
    CHECK(!strcmp(m.typed, ""), "the keys came in mode none: %s", m.typed);

    // `load x.tap`: only LOAD.
    model_reset();
    tape_service();
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", true, now), "load a .tap");
    check_tape_run("load", 0, true);

    // From the launcher: RUN (Return) on the .tap entry.
    model_reset();
    tape_service();
    m.editor = false;  // the launcher's SYS stays in the buffer: the model takes keys only for the tape
    start_launcher();
    CHECK(ask(1, 0) && ask(2, (uint16_t)find("GAMES")), "into GAMES");
    const int tap = find("A\xA4TAPE.TAP");
    CHECK(tap >= 0, "the .tap is listed");
    unsigned resets = m.resets;
    m.ram[0xC6] = 0;
    m.editor = true;
    tape_request(4, (uint16_t)tap);
    run_ms(100);
    CHECK(m.ram[LAUNCH_MB_RSP] != lseq, "no answer to RUN");
    check_tape_run("launcher RUN", resets, false);
    CHECK(l.select == (uint16_t)tap, "the selection stays on the tape");

    // LOAD (L) on it.
    m.editor = false;
    m.plays = 0;
    sv_tape_stop(&tape);
    m.loading = false;
    start_launcher();
    CHECK(ask(1, 0xFFFF) && find("A\xA4TAPE.TAP") == tap, "back in GAMES");
    resets = m.resets;
    m.ram[0xC6] = 0;
    m.editor = true;
    tape_request(5, (uint16_t)tap);
    check_tape_run("launcher LOAD", resets, true);

    // A damaged .tap: the launcher shows the error and goes on.
    static const uint8_t junk[30] = "C64-TAPE-RAX";
    put("/Games/broken.tap", junk, sizeof(junk));
    m.editor = false;
    sv_tape_stop(&tape);
    m.loading = false;
    l.listed = false;
    start_launcher();
    CHECK(ask(1, 0xFFFF), "the folder again");
    const int broken = find("BROKEN.TAP");
    resets = m.resets;
    CHECK(broken >= 0 && ask(4, (uint16_t)broken) && r8(1) == 1, "RUN on a damaged .tap is answered");
    text_at(LAUNCH_MB_RSP + 16, 32, t);
    CHECK(!strcmp(t, "DAMAGED TAP FILE") && m.resets == resets && l.state == LAUNCH_SERVE, "%s, no reset, served", t);
    CHECK(deck.state == C64TAPE_EMPTY, "nothing in the deck");
    f_unlink("/Games/broken.tap");
    l.listed = false;

    // BASIC never takes the keys (a program that ignores the keyboard):
    // no PLAY, the tape stays stopped.
    model_reset();
    tape_service();
    m.editor = false;
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "run");
    CHECK(run_until_state(LAUNCH_TAPE, 10000), "keys typed: %s", launch_state_name(l.state));
    CHECK(run_until_state(LAUNCH_IDLE, 4000) && !strcmp(l.error_text, "LOAD NOT TYPED"), "%s", l.error_text);
    CHECK(m.plays == 0 && deck.state == C64TAPE_STOPPED && !m.sense, "no PLAY");

    // A reset before the C64 took the keys.
    model_reset();
    tape_service();
    m.editor = false;
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now) && run_until_state(LAUNCH_TAPE, 10000), "run");
    c64_reset(NULL);
    CHECK(run_until_state(LAUNCH_IDLE, 100) && !strcmp(l.error_text, "RESET BEFORE LOAD"), "%s", l.error_text);
    CHECK(m.plays == 0, "no PLAY");

    // PLAY refused (a real Datasette holds it down).
    model_reset();
    tape_service();
    m.play_error = "PLAY IS ALREADY PRESSED";
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "run");
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !strcmp(l.error_text, "PLAY IS ALREADY PRESSED"), "%s",
          l.error_text);

    // Not a .tap, not there.
    model_reset();
    tape_service();
    CHECK(!launch_run_tape(&l, "/zork.prg", false, now) && !strcmp(l.error_text, "NOT A TAP FILE"), "%s",
          l.error_text);
    CHECK(!launch_run_tape(&l, "/Games/none.tap", false, now) && !strcmp(l.error_text, "NOT FOUND"), "%s",
          l.error_text);
    CHECK(m.resets == 0, "no reset for those");
    (void)sv_tape_eject(&tape);
}

// A .tap run up to `state`, then a whole reset that launch_step() never
// sees. The C64 that has started again gets no keys and no PLAY.
static void tape_reset_in(launch_state_t state, bool copied) {
    char what[40];
    snprintf(what, sizeof(what), "%s%s", launch_state_name(state), copied ? ", keys copied" : "");
    model_reset();
    tape_service();
    m.editor = false;
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "%s: run", what);
    CHECK(run_until_state(state, 10000), "%s: reached", what);
    for (unsigned i = 0; copied && m.state != UL_STATE_COMMITTED && i < 1000; i++) {
        run_ms(1);
    }
    CHECK(l.state == state && (!copied || m.state == UL_STATE_COMMITTED), "%s: still there", what);
    const unsigned raws = m.raw_commits;
    short_reset();
    m.editor = true;
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !strcmp(l.error_text, "RESET BEFORE LOAD"), "%s: %s", what,
          l.error_text);
    run_ms(1000);
    CHECK(m.raw_commits == raws && m.ram[0xC6] == 0 && m.line_len == 0, "%s: nothing typed", what);
    CHECK(m.plays == 0 && !m.sense && deck.state == C64TAPE_STOPPED, "%s: no PLAY, the tape stays in", what);
}

static void test_tape_reset_in_card_wait(void) {
    tape_reset_in(LAUNCH_COMMIT, false);
    tape_reset_in(LAUNCH_COMMIT, true);
    tape_reset_in(LAUNCH_TAPE, false);

    // While PLAY reads the card.
    model_reset();
    tape_service();
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "run");
    CHECK(run_until_state(LAUNCH_TAPE, 10000), "keys typed");
    during_play = short_reset;
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !strcmp(l.error_text, "RESET BEFORE PLAY"), "%s", l.error_text);
    CHECK(!during_play && m.plays == 1, "the reset was in PLAY's read");
    CHECK(m.plays_early == 0 && !m.sense && deck.state == C64TAPE_STOPPED, "PLAY never went down");

    // While the launcher's RUN puts the tape in: no run, as for a program.
    model_reset();
    tape_service();
    m.editor = false;
    start_launcher();
    CHECK(ask(1, 0) && ask(2, (uint16_t)find("GAMES")), "into GAMES");
    const int tap = find("A\xA4TAPE.TAP");
    CHECK(tap >= 0, "the .tap is listed");
    const unsigned resets = m.resets, runs = l.runs;
    during_mount = short_reset;
    CHECK(!ask(4, (uint16_t)tap), "no answer");
    during_mount = NULL;
    CHECK(l.state == LAUNCH_IDLE && m.resets == resets + 1 && l.runs == runs, "no run, no second reset");
    CHECK(m.plays == 0 && !m.sense, "no PLAY");

    // And the next run works.
    model_reset();
    tape_service();
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "run");
    check_tape_run("after the resets", 0, false);
    (void)sv_tape_eject(&tape);
}

// ---- A reset from outside the supervisor (#336) -----------------------------------------

// The user port, the serial bus or a cartridge pulls ~RESET for `ms`, and
// the main loop tells the service. 0: it begins and ends within a wait for
// the card, so that launch_step() does not see it. The KERNAL clears the
// keyboard buffer when the C64 starts again.
static void external_reset(uint32_t ms) {
    reset_now();
    m.ext_ms = ms;
    m.running = ms == 0;
    m.ram[0xC6] = 0;
    launch_external_reset(&l);
    sv_tape_c64_stopped(&tape);
}

// What a run is doing when the reset comes.
typedef enum { AT_SENDING, AT_SENT, AT_COMMIT, AT_COPIED, AT_TAPE, AT_OWN_RESET } run_point_t;

static void external_reset_at(bool is_tape, run_point_t at, uint32_t ms) {
    static const char *const names[] = {"sending", "sent", "commit", "copied", "tape"};
    static uint8_t before[65536], big[40000];
    char what[60];
    snprintf(what, sizeof(what), "%s, %s, %u ms", is_tape ? "tape" : "program", names[at], ms);
    model_reset();
    tape_service();
    m.editor = false;
    if (is_tape) {
        CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "%s: run", what);
    } else {
        // Long enough that it is still being sent when the C64 is back.
        memset(big, 0xA9, sizeof(big));
        big[0] = 0x01;
        big[1] = 0x08;
        CHECK(launch_run_mem(&l, big, sizeof(big), false, now), "%s: run", what);
    }
    if (at == AT_SENDING) {
        run_ms(40);  // its own reset is over
        CHECK(l.state == LAUNCH_RESET && m.running, "%s: still sending: %s", what, launch_state_name(l.state));
    } else if (at == AT_SENT) {
        CHECK(run_until_state(LAUNCH_SENT, 1000), "%s: %s", what, launch_state_name(l.state));
    } else {
        CHECK(run_until_state(at == AT_TAPE ? LAUNCH_TAPE : LAUNCH_COMMIT, 10000), "%s: reached", what);
        for (unsigned i = 0; at == AT_COPIED && m.state != UL_STATE_COMMITTED && i < 1000; i++) {
            run_ms(1);
        }
    }
    external_reset(ms);
    const unsigned raws = m.raw_commits, commits = m.commits, resets = m.resets;
    memcpy(before, m.ram, sizeof(before));
    CHECK(run_until_state(LAUNCH_IDLE, 30) && !strcmp(l.error_text, "RESET BEFORE LOAD"), "%s: %s \"%s\"", what,
          launch_state_name(l.state), l.error_text);
    CHECK(m.state == (at == AT_TAPE ? UL_STATE_COMMITTED : UL_STATE_IDLE), "%s: U1401 has nothing left to write: %u",
          what, m.state);
    m.editor = true;
    run_ms(ms + 6000);
    CHECK(m.ready && m.commits == commits && m.raw_commits == raws && m.resets == resets,
          "%s: at READY, nothing written, no other reset", what);
    CHECK(!memcmp(before, m.ram, sizeof(before)), "%s: RAM is untouched", what);
    CHECK(m.plays == 0 && !m.sense, "%s: no PLAY", what);
}

static void test_external_reset(void) {
    const uint32_t lengths[] = {0, 5, 50, 1000};
    for (unsigned i = 0; i < sizeof(lengths) / sizeof(lengths[0]); i++) {
        for (run_point_t at = AT_SENDING; at <= AT_COMMIT; at++) {
            external_reset_at(false, at, lengths[i]);
        }
        // The keys of a tape are sent within the run's own reset.
        for (run_point_t at = AT_COMMIT; at <= AT_TAPE; at++) {
            external_reset_at(true, at, lengths[i]);
        }
    }

    // The launcher: an answer whose page is on the way when the reset
    // begins is not completed, and the service ends.
    model_reset();
    service_reset();
    start_launcher();
    CHECK(ask(1, 0xFFFF), "running");
    const uint8_t seq = m.ram[LAUNCH_MB_RSP];
    const unsigned raws = m.raw_commits;
    m.reset_at = m.transfers + 5;  // the status, PEEK (2) and BEGIN come first
    CHECK(!ask(1, 0xFFFF), "no answer");
    CHECK(!m.reset_at && m.ram[LAUNCH_MB_RSP] == seq && m.raw_commits <= raws + 1, "RSP_SEQ is not written");
    CHECK(l.state == LAUNCH_IDLE, "the service has ended: %s", launch_state_name(l.state));

    // A press of the USB keyboard's hotkey while the line is low waits.
    model_reset();
    service_reset();
    keys_reset();
    k.present = true;
    external_reset(500);
    k.events = LAUNCH_KEYS_EVENT_HOTKEY;
    run_ms(400);
    CHECK(l.state == LAUNCH_IDLE && m.resets == 0 && k.events, "the hotkey waits for the C64");
    CHECK(run_until_state(LAUNCH_SERVE, 10000) && m.resets == 1, "then the launcher starts: %s \"%s\"",
          launch_state_name(l.state), l.error_text);
    keys_reset();
    (void)sv_tape_eject(&tape);
}

// The reset button, pressed for `ms` (100: a short press; 2500: the launcher
// follows), or `reset` over USB (0), while a run is under way (#405). `hidden`:
// pressed and released within a wait for the card.
static void user_reset_at(bool is_tape, run_point_t at, uint32_t ms, bool hidden) {
    static const char *const names[] = {"sending", "sent", "commit", "copied", "tape", "in its own reset"};
    static uint8_t before[65536], big[40000];
    char what[80];
    snprintf(what, sizeof(what), "%s, %s, pressed for %u ms%s", is_tape ? "tape" : "program", names[at], ms,
             hidden ? ", hidden" : "");
    model_reset();
    service_reset();
    tape_service();
    m.editor = false;
    if (is_tape) {
        CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now), "%s: run", what);
    } else {
        memset(big, 0xA9, sizeof(big));
        big[0] = 0x01;
        big[1] = 0x08;
        CHECK(launch_run_mem(&l, big, sizeof(big), false, now), "%s: run", what);
    }
    if (at == AT_OWN_RESET) {
        main_ms(3);
        CHECK((l.state == LAUNCH_RESET || l.state == LAUNCH_SENT) && !m.running, "%s: in its own reset", what);
    } else if (at == AT_SENDING) {
        main_ms(40);
        CHECK(l.state == LAUNCH_RESET && m.running, "%s: still sending", what);
    } else {
        CHECK(run_until_state(at == AT_SENT ? LAUNCH_SENT : at == AT_TAPE ? LAUNCH_TAPE : LAUNCH_COMMIT, 10000), "%s: reached", what);
        for (unsigned i = 0; at == AT_COPIED && m.state != UL_STATE_COMMITTED && i < 1000; i++) {
            main_ms(1);
        }
    }
    // What c64_step() does at the press.
    launch_user_reset(&l);
    launch_c64_stopped(&l);
    sv_tape_c64_stopped(&tape);
    reset_now();
    m.ram[0xC6] = 0;
    const unsigned raws = m.raw_commits, commits = m.commits, resets = m.resets;
    memcpy(before, m.ram, sizeof(before));
    if (!hidden) {
        hold_button(ms, UINT32_MAX);
    }
    main_ms(30);
    CHECK(!strcmp(l.error_text, "RESET BEFORE LOAD") || ms >= 2000, "%s: \"%s\"", what, l.error_text);
    m.editor = true;
    if (ms >= 2000) {
        settle();
        CHECK(l.state == LAUNCH_SERVE && m.resets == resets + 1, "%s: the launcher runs: %s \"%s\"", what,
              launch_state_name(l.state), l.error_text);
    } else {
        CHECK(l.state == LAUNCH_IDLE, "%s: %s", what, launch_state_name(l.state));
        CHECK(m.state == (at == AT_TAPE ? UL_STATE_COMMITTED : UL_STATE_IDLE), "%s: U1401 has nothing left: %u", what, m.state);
        main_ms(6000);
        CHECK(m.ready && m.commits == commits && m.raw_commits == raws && m.resets == resets,
              "%s: at READY, nothing written, no other reset", what);
        CHECK(!memcmp(before, m.ram, sizeof(before)), "%s: RAM is untouched", what);
    }
    CHECK(m.plays == 0 && !m.sense, "%s: no PLAY", what);
}

static void test_user_reset(void) {
    static const uint32_t lengths[] = {0, 100, 2500};
    for (unsigned i = 0; i < 4; i++) {
        const uint32_t ms = i < 3 ? lengths[i] : 0;
        for (run_point_t at = AT_SENDING; at <= AT_COMMIT; at++) {
            user_reset_at(false, at, ms, i == 3);
        }
        user_reset_at(false, AT_OWN_RESET, ms, i == 3);
        for (run_point_t at = AT_COMMIT; at <= AT_OWN_RESET; at++) {
            user_reset_at(true, at, ms, i == 3);
        }
    }
    // A press before a run, and the run's own reset, cancel nothing.
    model_reset();
    service_reset();
    launch_user_reset(&l);
    static const uint8_t prg[] = {0x01, 0x08, 0xA9};
    CHECK(launch_run_mem(&l, prg, sizeof(prg), false, now), "run");
    launch_c64_stopped(&l);
    CHECK(run_until_state(LAUNCH_COMMIT, 3000) && run_until_state(LAUNCH_IDLE, 10000) && !l.error_text[0] && m.commits == 1,
          "a run after a press: %s \"%s\"", launch_state_name(l.state), l.error_text);
    (void)sv_tape_eject(&tape);
}

// A pulse from outside that begins and ends within one transfer or one read
// of the card (#373): the service finds it through c64_running() alone.
static void test_short_external_reset(void) {
    // The launcher: during each transfer of an answer. RSP_SEQ is not written.
    // The first two are the poll that finds the request.
    unsigned hit = 0;
    for (unsigned n = 1; n < 20; n++) {
        model_reset();
        service_reset();
        start_launcher();
        CHECK(ask(1, 0xFFFF), "running");
        const uint8_t seq = m.ram[LAUNCH_MB_RSP];
        const unsigned raws = m.raw_commits, from = m.transfers;
        m.pulse_at = from + n;
        const bool answered = ask(1, 0xFFFF);
        run_ms(100);
        if (m.pulse_at) {
            break;  // no such transfer any more
        }
        // Once RSP_SEQ is on its way the answer is complete.
        CHECK(!answered || m.raw_commits > raws + 1, "transfer %u: an answer", n);
        CHECK(answered || m.ram[LAUNCH_MB_RSP] == seq, "transfer %u: RSP_SEQ", n);
        CHECK(l.state == LAUNCH_IDLE, "transfer %u: the service has ended: %s", n, launch_state_name(l.state));
        hit += !answered;
    }
    CHECK(hit >= 5, "%u transfers", hit);

    // A program: while U1401 waits for READY.
    static const uint8_t prg[] = {0x01, 0x08, 1, 2, 3};
    model_reset();
    service_reset();
    CHECK(launch_run_mem(&l, prg, sizeof(prg), false, now) && run_until_state(LAUNCH_COMMIT, 1000), "commit");
    m.pulse_at = m.transfers + 1;
    CHECK(run_until_state(LAUNCH_IDLE, 200) && !strcmp(l.error_text, "RESET BEFORE LOAD"), "%s", l.error_text);
    run_ms(6000);
    CHECK(m.commits == 0 && m.state == UL_STATE_IDLE, "nothing is written");

    // A tape: during the look at NDX, which then reads 0, as after LOAD.
    for (unsigned n = 1; n <= 2; n++) {
        model_reset();
        tape_service();
        m.editor = false;
        CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now) && run_until_state(LAUNCH_TAPE, 10000), "keys typed");
        m.pulse_at = m.transfers + n;
        CHECK(run_until_state(LAUNCH_IDLE, 200) && !strcmp(l.error_text, "RESET BEFORE LOAD"), "transfer %u: %s", n,
              l.error_text);
        CHECK(m.plays == 0 && !m.sense, "transfer %u: no PLAY", n);
    }

    // And while PLAY fills its ring.
    model_reset();
    tape_service();
    tape.cfg.c64_running = c64_running;
    CHECK(launch_run_tape(&l, "/Games/A_tape.tap", false, now) && run_until_state(LAUNCH_TAPE, 10000), "keys typed");
    during_play = short_pulse;
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !strcmp(l.error_text, "RESET BEFORE PLAY"), "%s", l.error_text);
    CHECK(!during_play && m.plays_early == 0 && !m.sense && deck.state == C64TAPE_STOPPED, "PLAY never went down");
    (void)sv_tape_eject(&tape);
}

// Something outside still holds ~RESET after a run's own reset (#368). For a
// short time the run waits; after that it ends, and nothing starts whenever
// the line goes high.
static void held_run(unsigned what, uint32_t ms) {
    static const char *const names[] = {"program", "tape", "launcher"};
    static uint8_t before[65536], big[40000];
    model_reset();
    tape_service();
    m.held = true;
    bool ok;
    if (what == 0) {
        memset(big, 0xA9, sizeof(big));
        big[0] = 0x01;
        big[1] = 0x08;
        ok = launch_run_mem(&l, big, sizeof(big), false, now);
    } else if (what == 1) {
        ok = launch_run_tape(&l, "/Games/A_tape.tap", false, now);
    } else {
        l.cfg.launcher = fake_launcher;
        l.cfg.launcher_len = sizeof(fake_launcher);
        l.cfg.launcher_load = 0xC000;
        ok = launch_start_launcher(&l, now);
    }
    CHECK(ok, "%s: run \"%s\"", names[what], l.error_text);
    CHECK(run_until_state(LAUNCH_SENT, 5000), "%s: sent while held: %s", names[what], launch_state_name(l.state));
    if (ms < 2000) {
        run_ms(ms);
        CHECK(l.state == LAUNCH_SENT && m.commits == 0, "%s: waits: %s", names[what], launch_state_name(l.state));
        m.held = false;
        for (unsigned i = 0; i < 10000 && !m.commits; i++) {
            run_ms(1);
        }
        CHECK(m.commits == 1 && !l.error_text[0], "%s: goes on after %u ms: \"%s\"", names[what], ms, l.error_text);
        return;
    }
    CHECK(run_until_state(LAUNCH_IDLE, 2010) && !strcmp(l.error_text, "RESET HELD LOW"), "%s: ends: %s \"%s\"",
          names[what], launch_state_name(l.state), l.error_text);
    CHECK(m.state == UL_STATE_IDLE, "%s: U1401 has nothing left to write: %u", names[what], m.state);
    run_ms(ms);
    memcpy(before, m.ram, sizeof(before));
    const unsigned resets = m.resets;
    m.held = false;
    run_ms(10000);
    CHECK(m.ready && m.commits == 0 && m.raw_commits == 0 && m.resets == resets && l.state == LAUNCH_IDLE,
          "%s: let go: at READY, nothing starts", names[what]);
    CHECK(!memcmp(before, m.ram, sizeof(before)) && m.plays == 0, "%s: RAM is untouched, no PLAY", names[what]);
}

static void test_reset_held(void) {
    for (unsigned what = 0; what < 3; what++) {
        held_run(what, 100);
        held_run(what, 1900);
        held_run(what, 60000);
    }

    // The button's reset while U1401 waits for READY, and the line stays
    // low after it: U1401 gives up after its 5 s.
    model_reset();
    service_reset();
    static const uint8_t prg[] = {0x01, 0x08, 1, 2, 3};
    CHECK(launch_run_mem(&l, prg, sizeof(prg), false, now) && run_until_state(LAUNCH_COMMIT, 1000), "commit");
    m.held = true;
    reset_now();
    launch_c64_stopped(&l);
    CHECK(run_until_state(LAUNCH_IDLE, 6000) && !strncmp(l.error_text, "LOAD: ", 6), "ends: %s \"%s\"",
          launch_state_name(l.state), l.error_text);
    m.held = false;
    run_ms(10000);
    CHECK(m.ready && m.commits == 0, "nothing is written afterwards");

    // The button's hotkey: 2 s for the line to go high.
    for (unsigned late = 0; late < 2; late++) {
        model_reset();
        service_reset();
        press(3000, 0xFFFFFFFFu);
        m.running = false;
        m.held = true;
        for (unsigned i = 0; i < (late ? 2100u : 1900u); i++) {
            launch_button(&l, false, false, now);
            run_ms(1);
        }
        m.held = false;
        for (unsigned i = 0; i < 100; i++) {
            launch_button(&l, false, false, now);
            run_ms(1);
        }
        CHECK(m.running && m.resets == !late, "the hotkey, %s: %u starts", late ? "too late" : "in time", m.resets);
    }
    (void)sv_tape_eject(&tape);
}

// ---- Tests of the card: slow cards, and another card in the slot ---------------------

static card_model_t slot;       // the card in the slot
static card_model_t cards[2];   // the two cards; only their memory counts while they are out
static bool in_slot;
static launch_card_t lcard;
static uint32_t fed_ms, worst_gap;  // watchdog, in the card model's time

static bool slot_card_in(void) {
    return in_slot;
}

static uint32_t slot_ms(void) {
    return (uint32_t)(slot.ns / 1000000u);
}

static void feed(void) {
    const uint32_t gap = slot_ms() - fed_ms;
    worst_gap = gap > worst_gap ? gap : worst_gap;
    fed_ms = slot_ms();
}

static void feed_hook(void *ctx) {
    (void)ctx;
    feed();
}

static FRESULT slot_mount(void *ctx) {
    (void)ctx;
    return launch_card_mount(&lcard);
}

static void slot_failed(void *ctx) {
    (void)ctx;
    launch_card_drop(&lcard);
}

static uint32_t slot_generation(void *ctx) {
    (void)ctx;
    return lcard.generation;
}

// The Datasette closes its image here (tape_hw_card_gone(), #100).
static unsigned unmountings;
static bool still_mounted;
static void unmounting(void) {
    unmountings++;
    still_mounted = lcard.mounted;
}

// Card i into the slot: it knows nothing of what the last card was told.
static void insert(unsigned i) {
    const uint64_t ns = slot.ns;
    const uint32_t hz = slot.hz;
    slot = cards[i];
    slot.ns = ns;
    slot.hz = hz;
    in_slot = true;
}

static void take_out(void) {
    slot.kind = MODEL_NONE;
    in_slot = false;
}

// The main loop, with the card detect.
static void loop_ms(uint32_t ms) {
    for (uint32_t i = 0; i < ms; i++) {
        launch_card_poll(&lcard, now);
        run_ms(1);
    }
}

static void test_card(void) {
    c64sd_bus_t bus;
    static BYTE work[FF_MAX_SS * 8];
    const MKFS_PARM opt = {FM_FAT, 0, 0, 0, 0};
    // Two cards: the folder /Games is on both, with other files; the image
    // A.D64 is on both, with other contents.
    f_unmount("");
    for (unsigned i = 0; i < 2; i++) {
        model_init(&cards[i], &bus, MODEL_SDHC, 16384);
        ramdisk_t raw = {cards[i].mem, cards[i].blocks};
        c64sd_blockdev_t d = {&raw, NULL, rd_read, rd_write, rd_blocks, false};
        c64sd_disk_attach(&d);
        CHECK(f_mkfs("", &opt, work, sizeof(work)) == FR_OK && f_mount(&fs, "", 1) == FR_OK, "format card %u", i);
        f_mkdir("/Games");
        put(i ? "/Games/aa other.prg" : "/Games/basic.prg", i ? high_prg : basic_prg, i ? high_len : basic_len);
        d64b_t b;
        d64b_init(&b, 35, 0);
        d64b_add(&b, i ? "SECOND" : "FIRST", 0x82, d64_files[i ? 2 : 0], i ? 1200 : 3000);
        put("/Games/z.d64", b.data, b.size);
        free(b.data);
        if (!i) {
            f_mkdir("/Only here");
            put("/Only here/x.prg", high_prg, high_len);
        }
        f_unmount("");
    }
    c64sd_disk_attach(NULL);
    model_init(&slot, &bus, MODEL_NONE, 1024);
    free(slot.mem);
    launch_card_init(&lcard, &bus, slot_card_in, feed);

    model_reset();
    service_reset();
    l.cfg.mount = slot_mount;
    l.cfg.card_failed = slot_failed;
    l.cfg.card_generation = slot_generation;
    l.cfg.keepalive = feed_hook;

    // A card that takes 0.9 s to start (the specification allows 1 s): the
    // watchdog (500 ms, hw.h) is fed all the way.
    insert(0);
    slot.ready_after = 2200;
    loop_ms(100);
    fed_ms = slot_ms();
    worst_gap = 0;
    uint32_t t0 = slot_ms();
    CHECK(launch_run_path(&l, "/Games/basic.prg", NULL, false, now), "a slow card: %s", l.error_text);
    feed();
    CHECK(slot_ms() - t0 > 600 && slot_ms() - t0 < 1500, "it takes %u ms", slot_ms() - t0);
    CHECK(worst_gap < 50, "the watchdog waits at most %u ms", worst_gap);
    CHECK(run_until_state(LAUNCH_IDLE, 10000) && !memcmp(&m.ram[0x0801], basic_prg + 2, basic_len - 2), "it runs");

    // One that never starts, and one that holds the data line low.
    for (unsigned i = 0; i < 2; i++) {
        take_out();
        loop_ms(100);
        insert(0);
        slot.never_ready = i == 0;
        worst_gap = 0;
        fed_ms = t0 = slot_ms();
        if (i) {
            CHECK(launch_card_mount(&lcard) == FR_OK, "mounted");
            slot.stuck_busy = true;
        }
        CHECK(!launch_run_path(&l, "/Games/basic.prg", NULL, false, now) && !strcmp(l.error_text, "NO CARD"),
              "a dead card: %s", l.error_text);
        feed();
        CHECK(slot_ms() - t0 >= 500, "it takes %u ms", slot_ms() - t0);
        CHECK(worst_gap < 50, "the watchdog waits at most %u ms", worst_gap);
    }
    CHECK(!lcard.mounted, "a card with a disk error is started again at the next use");

    // The launcher shows /Games of the first card.
    take_out();
    loop_ms(100);
    insert(0);
    loop_ms(100);
    start_launcher();
    char t[40];
    int i;
    CHECK(ask(1, 0xFFFF) && (i = find("GAMES")) >= 0 && ask(2, (uint16_t)i) && find("BASIC.PRG") == 0, "card 1");
    // The other card, with the card detect: the first entry is another
    // program now, so RUN gets the new page and runs nothing.
    take_out();
    loop_ms(100);
    CHECK(ask(4, 0) && r8(1) == 1, "RUN without a card is an error");
    insert(1);
    loop_ms(100);
    unsigned resets = m.resets;
    CHECK(ask(4, 0) && r8(1) == 0 && find("AA OTHER.PRG") == 0 && find("BASIC.PRG") < 0, "RUN gets the new page");
    CHECK(m.resets == resets && l.state == LAUNCH_SERVE, "and starts nothing");
    // Paging lists the new card too.
    take_out();
    loop_ms(100);
    insert(0);
    loop_ms(100);
    CHECK(ask(1, 0) && r8(1) == 0 && find("BASIC.PRG") == 0, "LIST after a change");
    // While the other core has the card's lock, a removal cannot unmount
    // yet; the card that is in at the next use is still started afresh.
    launch_card_t *const c = &lcard;
    take_out();
    c->removed = true;  // as launch_card_poll() leaves it without the lock
    c->generation++;
    insert(1);
    CHECK(c->mounted && ask(1, 0) && r8(1) == 0 && find("AA OTHER.PRG") == 0, "a removal that was not unmounted yet");

    // An image of the same name on the other card.
    CHECK((i = find("Z.D64")) >= 0 && ask(2, (uint16_t)i) && find("SECOND") == 0, "in the image");
    take_out();
    loop_ms(100);
    insert(0);
    loop_ms(100);
    CHECK(ask(5, 0) && r8(1) == 0 && find("FIRST") == 0 && m.resets == resets, "LOAD gets the image's new page");
    // A swap that the card detect does not see: the first read fails, the
    // next request starts the new card.
    insert(1);
    CHECK(ask(5, 0) && r8(1) == 1, "a fast swap: an error first");
    CHECK(ask(5, 0) && r8(1) == 0 && find("SECOND") == 0 && m.resets == resets, "then the new page");
    CHECK(ask(3, 0) && find("AA OTHER.PRG") == 0, "BACK");
    // The same while a folder is opened: the page kept is the old card's.
    CHECK((i = find("Z.D64")) >= 0, "Z.D64");
    insert(0);
    CHECK(ask(2, (uint16_t)i) && r8(1) == 1, "OPEN after a fast swap: an error");
    CHECK(ask(4, 0) && r8(1) == 0 && find("BASIC.PRG") == 0 && m.resets == resets, "RUN gets the new page");

    // A folder that the other card does not have: its root.
    CHECK(ask(3, 0) && (i = find("ONLY HERE")) >= 0 && ask(2, (uint16_t)i) && find("X.PRG") == 0, "/Only here");
    take_out();
    loop_ms(100);
    insert(1);
    loop_ms(100);
    CHECK(ask(1, 0) && r8(1) == 0, "LIST");
    title(t);
    CHECK(!strcmp(t, "/") && find("GAMES") == 0, "the root of the other card: %s", t);

    // Files are closed before the card goes: when it is taken out, after a
    // disk error, and when a removal is only seen at the next use.
    lcard.unmounting = unmounting;
    take_out();
    loop_ms(100);
    CHECK(unmountings == 1 && still_mounted && !lcard.mounted, "taken out: files closed first");
    insert(1);
    loop_ms(100);
    CHECK(ask(1, 0) && r8(1) == 0 && unmountings == 1, "LIST");
    lcard.removed = true;
    lcard.generation++;
    CHECK(ask(1, 0) && r8(1) == 0 && unmountings == 2 && still_mounted, "a removal seen at the next use");
    slot_failed(NULL);
    CHECK(unmountings == 3 && still_mounted, "after a disk error");
    lcard.unmounting = NULL;
    CHECK(ask(1, 0) && r8(1) == 0, "LIST");

    // The entry of a page that is current still runs.
    CHECK(ask(2, 0) && find("AA OTHER.PRG") == 0, "/Games");
    lseq++;
    m.ram[LAUNCH_MB_REQ + 1] = 4;
    m.ram[LAUNCH_MB_REQ + 2] = m.ram[LAUNCH_MB_REQ + 3] = 0;
    m.ram[LAUNCH_MB_REQ] = lseq;
    CHECK(run_until_state(LAUNCH_RESET, 200) && run_until_state(LAUNCH_IDLE, 10000) &&
              !memcmp(&m.ram[0xC000], high_prg + 2, high_len - 2),
          "RUN");

    f_unmount("");
    free(cards[0].mem);
    free(cards[1].mem);
    c64sd_disk_attach(&dev);
    CHECK(f_mount(&fs, "", 1) == FR_OK, "the RAM disk again");
}

static void test_petscii(void) {
    uint8_t out[12];
    launch_petscii(out, "Ab_9\xc3\xa9~x", 10);
    CHECK(!memcmp(out, "AB\xA4" "9?" "?X   ", 10), "letters, underscore, UTF-8, others: %.10s", out);
}

int main(int argc, char **argv) {
    verbose = argc > 1 && !strcmp(argv[1], "-v");
    make_card();
    const struct {
        const char *name;
        void (*fn)(void);
    } tests[] = {
        {"CRC", test_crc},           {"load client", test_client}, {"run flow", test_run},
        {"launcher service", test_launcher}, {"reset during card work", test_reset_in_card_wait},
        {"hotkey", test_hotkey},     {"USB keyboard hotkey", test_usb_hotkey}, {"swap key", test_swap_key}, {"both hotkeys", test_both_hotkeys},
        {"card", test_card},         {"tape entries", test_tape},
        {"reset during a tape's card work", test_tape_reset_in_card_wait}, {"external reset", test_external_reset},
        {"reset button during a run", test_user_reset}, {"short external reset", test_short_external_reset}, {"~RESET held from outside", test_reset_held},
        {"the disk of a program", test_disk}, {"PETSCII names", test_petscii},
    };
    for (size_t i = 0; i < sizeof(tests) / sizeof(tests[0]); i++) {
        const int before = failures;
        printf("%s\n", tests[i].name);
        tests[i].fn();
        if (failures != before) {
            printf("  %d failed\n", failures - before);
        }
    }
    printf("%d checks, %d failed\n", checks, failures);
    return failures ? EXIT_FAILURE : EXIT_SUCCESS;
}
