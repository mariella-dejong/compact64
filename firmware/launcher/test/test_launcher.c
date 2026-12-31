// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the launcher (#97). Runs the assembled program (launcher.h,
// from build.py) in the m6502 emulator with a stub KERNAL (CHROUT, GETIN,
// RDTIM), and a model of the supervisor that answers the mailbox requests
// from a made-up card. Feeds keys and checks the screen, the colour RAM,
// the requests, and that the program writes nowhere else. Its SID test (#50)
// runs against a model of voice 3, broken SIDs, and data buses without a SID.

#define CHIPS_IMPL
#include "m6502.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "launcher.h"

#define PAL_HZ 985248u
#define NTSC_HZ 1022727u
#define MS(ms) ((uint64_t)hz * (ms) / 1000u)

#define CHROUT 0xFFD2
#define GETIN 0xFFE4
#define RDTIM 0xFFDE
#define RETURN_TRAP 0xFFF0
#define HIBASE 0x0288
#define COLOR 0x0286
#define COLRAM 0xD800
#define TEXT_COLOUR 14
#define BG_COLOUR 6

enum {
    K_STOP = 0x03, K_RET = 0x0D, K_DOWN = 0x11, K_HOME = 0x13, K_RIGHT = 0x1D,
    K_L = 0x4C, K_BACK = 0x5F, K_F1 = 0x85, K_UP = 0x91, K_LEFT = 0x9D,
};

static int checks, failures;

static void check(bool ok, const char *fmt, ...) {
    checks++;
    if (!ok) {
        failures++;
        va_list ap;
        va_start(ap, fmt);
        fprintf(stderr, "FAIL: ");
        vfprintf(stderr, fmt, ap);
        fprintf(stderr, "\n");
        va_end(ap);
    }
}

// ---- The C64 ---------------------------------------------------------------------

static uint8_t mem[65536];
static m6502_t cpu;
static uint64_t pins;
static uint64_t cycle;
static unsigned hz = PAL_HZ;
static unsigned screen;      // HIBASE * 256
static unsigned bad_writes;  // writes outside the allowed areas
static uint16_t bad_addr;
static bool returned;        // the launcher returned to its caller
static uint8_t sp_at_return;
static uint8_t chrout_log[64];
static unsigned chrout_len;

static uint8_t keys[16];
static unsigned key_head, key_tail;

// ---- The SID (#50) -----------------------------------------------------------------

// Voice 3 with pulse and sawtooth and an envelope at rate 0 (9 cycles a
// step), sustain 15 or 0; and what a read gives without a SID.
enum sid_kind {
    S_PRESENT,
    S_ENV_DEAD,    // ENV3 stays 0
    S_ENV_STUCK,   // ENV3 stays $FF
    S_LINE_LOW,    // D3 of the SID stuck low
    S_NO_WRITES,   // reads work, no write arrives
    // No SID: the byte left on the data bus.
    S_OPEN_FF,
    S_OPEN_00,
    S_OPEN_FETCH,  // the last byte of the instruction, $D4
    S_OPEN_WRITE,  // the last byte written
    S_OPEN_NOISE,
    S_OPEN_NOISE2, // only $00 and $FF
    S_OPEN_TOGGLE, // $00 and $FF in turn
    S_OPEN_COUNT,  // like a sawtooth
    S_OPEN_VIC,    // the screen memory, a byte a cycle
    S_KINDS,
};

static struct {
    enum sid_kind kind;
    uint8_t reg[32];
    uint32_t acc;
    uint8_t env;
    unsigned rate, exp;
    bool attack;
    // The open bus
    uint32_t rnd;
    unsigned reads;
    uint8_t last_write;
    // What the program did
    unsigned writes, loud, unknown;
    uint8_t first_reg, first_val;
    uint64_t t_first, t_last;
} sid;

static void sid_tick(void) {
    const uint8_t ctrl = sid.reg[0x12];
    if (ctrl & 0x08) {
        sid.acc = 0;
    } else {
        sid.acc = (sid.acc + (sid.reg[0x0E] | (unsigned)sid.reg[0x0F] << 8)) & 0xFFFFFFu;
    }
    // The rate counter has 15 bits and is compared with the period for
    // equality: past it, it first runs through all of its values.
    sid.rate = (sid.rate + 1) & 0x7FFFu;
    if (sid.rate != 9) return;
    sid.rate = 0;
    if (sid.attack) {
        if (sid.env < 0xFF) sid.env++;
        if (sid.env == 0xFF) sid.attack = false;
        return;
    }
    if ((ctrl & 1) && sid.env == (sid.reg[0x14] >> 4) * 0x11) return;
    const unsigned e = sid.env;
    const unsigned period = e > 93 ? 1 : e > 54 ? 2 : e > 26 ? 4 : e > 14 ? 8 : e > 6 ? 16 : 30;
    if (++sid.exp >= period) {
        sid.exp = 0;
        if (sid.env) sid.env--;
    }
}

static uint8_t open_bus(void) {
    sid.rnd ^= sid.rnd << 13;
    sid.rnd ^= sid.rnd >> 17;
    sid.rnd ^= sid.rnd << 5;
    sid.reads++;
    switch (sid.kind) {
    case S_OPEN_FF: return 0xFF;
    case S_OPEN_FETCH: return 0xD4;
    case S_OPEN_WRITE: return sid.last_write;
    case S_OPEN_NOISE: return (uint8_t)(sid.rnd >> 11);
    case S_OPEN_NOISE2: return sid.rnd & 0x800 ? 0xFF : 0;
    case S_OPEN_TOGGLE: return sid.reads & 1 ? 0xFF : 0;
    case S_OPEN_COUNT: return (uint8_t)sid.reads;
    case S_OPEN_VIC: return mem[screen + cycle % 1000];
    default: return 0;
    }
}

static uint8_t sid_read(unsigned r) {
    if (sid.kind >= S_OPEN_FF) return open_bus();
    uint8_t v = 0;
    if (r == 0x1B) {
        const uint8_t ctrl = sid.reg[0x12];
        const unsigned pw = sid.reg[0x10] | (sid.reg[0x11] & 0xFu) << 8;
        if (ctrl & 0x40) v = (ctrl & 0x08) || (sid.acc >> 12) >= pw ? 0xFF : 0;
        if (ctrl & 0x20) v = (uint8_t)(sid.acc >> 16);
    } else if (r == 0x1C) {
        v = sid.kind == S_ENV_DEAD ? 0 : sid.kind == S_ENV_STUCK ? 0xFF : sid.env;
    }
    return sid.kind == S_LINE_LOW ? v & 0xF7 : v;
}

static void sid_write(unsigned r, uint8_t v) {
    if (!sid.writes++) {
        sid.first_reg = (uint8_t)r;
        sid.first_val = v;
        sid.t_first = cycle;
    }
    sid.t_last = cycle;
    if (sid.kind == S_NO_WRITES) return;
    if (r == 0x12 && (v & 1) && !(sid.reg[0x12] & 1)) sid.attack = true;
    if (!(v & 1) && r == 0x12) sid.attack = false;
    sid.reg[r] = v;
    // Nothing may be heard: the volume is 0, and voice 3 is off the output
    // whenever it does something. Voices 1 and 2 only get zeros.
    if (sid.reg[0x18] & 0x0F || (r < 0x0E && v)) sid.loud++;
    if (sid.reg[0x12] && r == 0x12 && !(sid.reg[0x18] & 0x80)) sid.loud++;
    // The model knows rate 0 only, and no filter, ring modulation or sync.
    if (sid.reg[0x13] || (sid.reg[0x14] & 0x0F) || (r >= 0x15 && r < 0x18 && v)) sid.unknown++;
}

static bool allowed(uint16_t a) {
    if (a >= 0xD400 && a <= 0xD418) return true;
    if (a >= 0x0100 && a < 0x0200) return true;  // stack
    if (a >= 0xFB && a <= 0xFE) return true;     // ptr, src
    if (a >= screen && a < screen + 1000) return true;
    if (a >= COLRAM && a < COLRAM + 1000) return true;
    if (a >= LAUNCHER_LOAD && a < LAUNCHER_MB_RSP) return true;  // its own BSS
    if (a >= LAUNCHER_MB_REQ && a < LAUNCHER_MB_REQ + LAUNCHER_REQ_SIZE) return true;
    return false;
}

static void bus_write(uint16_t a, uint8_t d) {
    if (a >= LAUNCHER_LOAD && a < LAUNCHER_LOAD + LAUNCHER_SIZE) {
        bad_writes++;  // into its own code
        bad_addr = a;
    } else if (!allowed(a)) {
        bad_writes++;
        bad_addr = a;
    }
    if (a >= 0xD400 && a <= 0xD418) sid_write(a & 0x1F, d);
    sid.last_write = d;
    mem[a] = d;
}

// The stub KERNAL routines run in C when the CPU fetches their first
// opcode, an RTS.
static void chrout(uint8_t c) {
    if (chrout_len < sizeof(chrout_log)) chrout_log[chrout_len++] = c;
    if (c == 0x93) {
        // Like the KERNAL revisions that clear the colour RAM to the
        // background colour: the launcher has to set it itself.
        memset(&mem[screen], 0x20, 1000);
        memset(&mem[COLRAM], BG_COLOUR, 1000);
    }
}

static void set_nz(uint8_t a) {
    uint8_t p = (uint8_t)(cpu.P & ~(M6502_ZF | M6502_NF | M6502_CF));
    if (a == 0) p |= M6502_ZF;
    if (a & 0x80) p |= M6502_NF;
    m6502_set_p(&cpu, p);
}

static unsigned getin_empty;  // GETIN calls without a key, since the last key

static void getin(void) {
    uint8_t k = 0;
    if (key_head != key_tail) {
        k = keys[key_head++ % sizeof(keys)];
        getin_empty = 0;
    } else {
        getin_empty++;
    }
    m6502_set_a(&cpu, k);
    set_nz(k);
}

static void rdtim(void) {
    uint32_t j = (uint32_t)(cycle * 60u / hz);
    m6502_set_a(&cpu, (uint8_t)j);
    m6502_set_x(&cpu, (uint8_t)(j >> 8));
    m6502_set_y(&cpu, (uint8_t)(j >> 16));
}

static void c64_reset(unsigned hibase, uint8_t old_rsp_seq) {
    memset(mem, 0, sizeof(mem));
    for (unsigned a = 0x0400; a < 0x1000; a++) mem[a] = 0xAA;  // to see stray writes
    memset(&mem[COLRAM], BG_COLOUR, 1000);
    memset(&mem[LAUNCHER_MB_RSP], 0x5A, LAUNCHER_RSP_SIZE);  // a stale answer
    mem[LAUNCHER_RSP_SEQ] = old_rsp_seq;
    mem[LAUNCHER_RSP_STATUS] = 0;
    memcpy(&mem[LAUNCHER_LOAD], launcher_code, LAUNCHER_SIZE);
    mem[HIBASE] = (uint8_t)hibase;
    mem[COLOR] = TEXT_COLOUR;
    screen = hibase * 256u;
    mem[CHROUT] = mem[GETIN] = mem[RDTIM] = 0x60;
    mem[RETURN_TRAP] = 0xEA;
    bad_writes = 0;
    returned = false;
    chrout_len = 0;
    const enum sid_kind kind = sid.kind;  // kept, as a socket would
    memset(&sid, 0, sizeof(sid));
    sid.kind = kind;
    sid.rnd = 0x1234567;
    key_head = key_tail = 0;
    getin_empty = 0;
    cycle = 0;

    m6502_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    pins = m6502_init(&cpu, &desc);
    // As if BASIC's SYS had called it: a return address on the stack.
    mem[0x01FF] = (RETURN_TRAP - 1) >> 8;
    mem[0x01FE] = (RETURN_TRAP - 1) & 0xFF;
    pins = M6502_SYNC;
    M6502_SET_ADDR(pins, LAUNCHER_LOAD);
    M6502_SET_DATA(pins, mem[LAUNCHER_LOAD]);
    m6502_set_pc(&cpu, LAUNCHER_LOAD);
    m6502_set_s(&cpu, 0xFD);
    m6502_set_p(&cpu, 0x24);
}

// ---- The supervisor ----------------------------------------------------------

// A made-up card: the root folder, two folders, a disk image and an empty
// folder. Every folder is a list of entries.
typedef struct {
    uint8_t kind;
    uint16_t size;
    const char *name;
} entry_t;

typedef struct {
    const char *title;
    unsigned count;
    entry_t (*get)(unsigned i);
} folder_t;

enum { F_ROOT, F_GAMES, F_DISK, F_EMPTY, F_BIG, F_COUNT };

static char namebuf[32];

static entry_t root_entry(unsigned i) {
    // 48 entries: folders at 0 and 21, an image at 22, an empty folder at
    // 23, a big folder at 24, a broken file at 25, the rest .prg files.
    switch (i) {
    case 0: return (entry_t){LAUNCHER_KIND_DIR, 0xFFFF, "GAMES"};
    case 21: return (entry_t){LAUNCHER_KIND_DIR, 0xFFFF, "MORE GAMES"};
    case 22: return (entry_t){LAUNCHER_KIND_D64, 683, "DISK.D64"};
    case 23: return (entry_t){LAUNCHER_KIND_DIR, 0xFFFF, "EMPTY"};
    case 24: return (entry_t){LAUNCHER_KIND_DIR, 0xFFFF, "BIG"};
    case 25: return (entry_t){LAUNCHER_KIND_PRG, 12, "BROKEN.PRG"};
    default:
        snprintf(namebuf, sizeof(namebuf), "FILE %02u.PRG", i);
        return (entry_t){LAUNCHER_KIND_PRG, (uint16_t)(i * 7), namebuf};
    }
}

static entry_t games_entry(unsigned i) {
    static const char *names[] = {"ELITE", "\xc2\xcf\xd5\xcc\xc4\xc5\xd2 DASH", "PARADROID"};
    return (entry_t){LAUNCHER_KIND_PRG, (uint16_t)(100 + i), names[i]};
}

static entry_t disk_entry(unsigned i) {
    static const entry_t e[] = {
        {LAUNCHER_KIND_PRG, 0, "LOADER"},
        {LAUNCHER_KIND_SEQ, 65534, "NOTES"},
        {LAUNCHER_KIND_USR, 1, "U"},
        {LAUNCHER_KIND_REL, 9999, "R"},
        {200, 5, "ODD KIND"},
    };
    return e[i];
}

static entry_t big_entry(unsigned i) {
    snprintf(namebuf, sizeof(namebuf), "B%03u", i);
    return (entry_t){LAUNCHER_KIND_PRG, (uint16_t)i, namebuf};
}

static const folder_t folders[F_COUNT] = {
    [F_ROOT] = {"SD CARD /", 48, root_entry},
    [F_GAMES] = {"/GAMES", 3, games_entry},
    [F_DISK] = {"/DISK.D64", 5, disk_entry},
    [F_EMPTY] = {"/EMPTY", 0, NULL},
    [F_BIG] = {"/BIG", 300, big_entry},
};

typedef struct {
    uint8_t seq, cmd;
    uint16_t arg;
    uint8_t sid;  // REQ_SID when the request was seen
} request_t;

static struct {
    unsigned folder;
    unsigned select;        // the selection in this folder
    unsigned parent_select; // the folder's entry in the root
    bool silent;            // never answers
    uint8_t last_seq;
    request_t log[512];
    unsigned nlog;
    // The pending answer: the body at body_at, the sequence number at seq_at.
    bool pending;
    uint64_t body_at, seq_at;
    uint8_t answer[LAUNCHER_RSP_SIZE];
    uint8_t answer_seq;
    // Statistics for the PAL/NTSC check.
    unsigned answered;
} sv;

static void put16(uint8_t *p, unsigned v) {
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void text(uint8_t *dst, const char *s, unsigned len) {
    memset(dst, ' ', len);
    memcpy(dst, s, strlen(s) < len ? strlen(s) : len);
}

static void make_page(unsigned first) {
    const folder_t *f = &folders[sv.folder];
    uint8_t *a = sv.answer;
    memset(a, 0, sizeof(sv.answer));
    if (f->count && first >= f->count) first = (f->count - 1) / 20u * 20u;
    unsigned n = f->count - first < 20 ? f->count - first : 20;
    if (!f->count) first = n = 0;
    a[1] = LAUNCHER_STATUS_OK;
    put16(a + 2, f->count);
    put16(a + 4, first);
    a[6] = (uint8_t)n;
    put16(a + 8, sv.select);
    text(a + 16, f->title, LAUNCHER_TEXT_LEN);
    for (unsigned i = 0; i < n; i++) {
        uint8_t *e = a + LAUNCHER_RSP_ENTRIES - LAUNCHER_MB_RSP + i * LAUNCHER_ENTRY_SIZE;
        entry_t en = f->get(first + i);
        e[LAUNCHER_E_KIND] = en.kind;
        put16(e + LAUNCHER_E_SIZE, en.size);
        text(e + LAUNCHER_E_NAME, en.name, LAUNCHER_NAME_LEN);
    }
}

static void make_error(const char *msg) {
    // The page stays; only the status and the text change.
    memcpy(sv.answer, &mem[LAUNCHER_MB_RSP], sizeof(sv.answer));
    sv.answer[1] = LAUNCHER_STATUS_ERROR;
    text(sv.answer + 16, msg, LAUNCHER_TEXT_LEN);
}

static void answer(uint8_t seq) {
    sv.answer_seq = seq;
    sv.pending = true;
    sv.body_at = cycle + MS(10);
    sv.seq_at = cycle + MS(20);
}

static void supervisor_poll(void) {
    if (sv.pending && cycle >= sv.body_at && sv.body_at) {
        // Everything except the sequence number, which comes last.
        memcpy(&mem[LAUNCHER_MB_RSP + 1], sv.answer + 1, sizeof(sv.answer) - 1);
        sv.body_at = 0;
    }
    if (sv.pending && cycle >= sv.seq_at) {
        mem[LAUNCHER_RSP_SEQ] = sv.answer_seq;
        sv.pending = false;
        getin_empty = 0;  // run_idle: wait until it has been read
        sv.answered++;
    }
    uint8_t seq = mem[LAUNCHER_REQ_SEQ];
    if (seq == sv.last_seq) return;
    sv.last_seq = seq;
    getin_empty = 0;
    request_t r = {seq, mem[LAUNCHER_REQ_CMD],
                   (uint16_t)(mem[LAUNCHER_REQ_ARG] | mem[LAUNCHER_REQ_ARG + 1] << 8),
                   mem[LAUNCHER_REQ_SID]};
    if (sv.nlog < 512) sv.log[sv.nlog++] = r;
    if (sv.silent) return;
    const folder_t *f = &folders[sv.folder];
    switch (r.cmd) {
    case LAUNCHER_CMD_LIST:
        make_page(r.arg == 0xFFFF ? sv.select / 20u * 20u : r.arg);
        break;
    case LAUNCHER_CMD_OPEN: {
        if (r.arg >= f->count) {
            make_error("NO SUCH ENTRY");
            break;
        }
        entry_t e = f->get(r.arg);
        if (sv.folder != F_ROOT || (e.kind != LAUNCHER_KIND_DIR && e.kind != LAUNCHER_KIND_D64)) {
            make_error("NOT A FOLDER");
            break;
        }
        sv.folder = r.arg == 0 || r.arg == 21 ? F_GAMES : r.arg == 22 ? F_DISK
                  : r.arg == 23 ? F_EMPTY : F_BIG;
        sv.parent_select = r.arg;  // where BACK comes back to
        sv.select = 0;
        make_page(0);
        break;
    }
    case LAUNCHER_CMD_BACK:
        sv.folder = F_ROOT;
        sv.select = sv.parent_select;
        make_page(sv.select / 20u * 20u);
        break;
    case LAUNCHER_CMD_RUN:
    case LAUNCHER_CMD_LOAD:
        if (r.arg < f->count && strcmp(f->get(r.arg).name, "BROKEN.PRG") == 0) {
            make_error("?FILE NOT FOUND");
            break;
        }
        return;  // the real one resets the C64: no answer
    default:
        return;  // QUIT, or unknown
    }
    answer(seq);
}

static void supervisor_reset(void) {
    memset(&sv, 0, sizeof(sv));
    sv.folder = F_ROOT;
}

// ---- Running -----------------------------------------------------------------------

static void step(void) {
    pins = m6502_tick(&cpu, pins);
    const uint16_t addr = M6502_GET_ADDR(pins);
    if (pins & M6502_SYNC) {
        switch (addr) {
        case CHROUT: chrout(cpu.A); break;
        case GETIN: getin(); break;
        case RDTIM: rdtim(); break;
        case RETURN_TRAP:
            returned = true;
            sp_at_return = cpu.S;
            break;
        default: break;
        }
    }
    if (pins & M6502_RW) {
        const bool io = addr >= 0xD400 && addr < 0xD420;
        M6502_SET_DATA(pins, io ? sid_read(addr & 0x1F) : mem[addr]);
    } else {
        bus_write(addr, M6502_GET_DATA(pins));
    }
    sid_tick();
    cycle++;
    if ((cycle & 63) == 0) supervisor_poll();
}

// Runs until the launcher waits for a key with nothing left to happen:
// no key queued and no answer on its way.
static void run_idle(void) {
    uint64_t limit = cycle + (uint64_t)hz * 10u;
    getin_empty = 0;
    while (!returned && cycle < limit) {
        step();
        if (getin_empty >= 2 && key_head == key_tail && !sv.pending &&
            sv.last_seq == mem[LAUNCHER_REQ_SEQ])
            break;
    }
    check(cycle < limit, "the launcher settles within 10 s");
}

static void run_ms(unsigned ms) {
    uint64_t end = cycle + MS(ms);
    while (!returned && cycle < end) step();
}

static void press(uint8_t k) {
    keys[key_tail++ % sizeof(keys)] = k;
    run_idle();
}

// ---- Screen checks ---------------------------------------------------------------

static uint8_t to_screen(uint8_t c) {
    if (c < 0x20) return 0x20;
    if (c < 0x40) return c;
    if (c < 0x60) return (uint8_t)(c - 0x40);
    if (c < 0x80) return (uint8_t)(c - 0x20);
    if (c < 0xA0) return 0x20;
    if (c < 0xC0) return (uint8_t)(c - 0x40);
    if (c == 0xFF) return 0x5E;
    return (uint8_t)(c - 0x80);
}

static const uint8_t *row(unsigned r) { return &mem[screen + r * 40u]; }

// Row r as ASCII (screen codes back to upper case), without reverse.
static const char *row_text(unsigned r) {
    static char buf[41];
    for (unsigned i = 0; i < 40; i++) {
        uint8_t c = row(r)[i] & 0x7F;
        buf[i] = c < 0x20 ? (char)(c + 0x40) : (char)c;
    }
    buf[40] = 0;
    return buf;
}

static bool reversed(unsigned r) {
    for (unsigned i = 0; i < 40; i++)
        if (!(row(r)[i] & 0x80)) return false;
    return true;
}

static bool plain(unsigned r) {
    for (unsigned i = 0; i < 40; i++)
        if (row(r)[i] & 0x80) return false;
    return true;
}

static bool starts(unsigned r, unsigned col, const char *s) {
    for (unsigned i = 0; s[i]; i++)
        if ((row(r)[col + i] & 0x7F) != to_screen((uint8_t)s[i])) return false;
    return true;
}

static void check_row(unsigned r, unsigned col, const char *s) {
    check(starts(r, col, s), "row %u col %u is \"%s\": \"%s\"", r, col, s, row_text(r));
}

static int cursor_row(void) {
    int found = -1;
    for (unsigned r = 2; r < 22; r++) {
        if (reversed(r)) {
            if (found >= 0) return -2;  // two rows reversed
            found = (int)r - 2;
        } else if (!plain(r)) {
            return -3;
        }
    }
    return found;
}

static request_t last_request(void) {
    return sv.nlog ? sv.log[sv.nlog - 1] : (request_t){0, 0, 0, 0};
}

static void check_request(unsigned before, uint8_t cmd, uint16_t arg) {
    check(sv.nlog == before + 1, "one request (got %u)", sv.nlog - before);
    request_t r = last_request();
    check(r.cmd == cmd && r.arg == arg, "request %u arg %u (got %u arg %u)",
          cmd, arg, r.cmd, r.arg);
}

static void check_no_request(unsigned before) {
    check(sv.nlog == before, "no request (got %u)", sv.nlog - before);
}

static void check_page(unsigned folder, unsigned first, int cursor) {
    const folder_t *f = &folders[folder];
    unsigned n = f->count - first < 20 ? f->count - first : 20;
    check_row(0, 0, f->title);
    for (unsigned i = 0; i < 20; i++) {
        if (i < n) {
            entry_t e = f->get(first + i);
            char name[29];
            snprintf(name, sizeof(name), "%-28s", e.name);
            check(starts(2 + i, 0, " ") && starts(2 + i, 1, name),
                  "entry %u: \"%s\"", first + i, row_text(2 + i));
        } else if (!(i == 0 && n == 0)) {
            check(starts(2 + i, 0, "                                        "),
                  "row %u blank: \"%s\"", 2 + i, row_text(2 + i));
        }
    }
    check(cursor_row() == cursor, "cursor on %d (got %d)", cursor, cursor_row());
    char status[48];
    if (f->count)
        snprintf(status, sizeof(status), "ENTRIES %u-%u OF %u ", first + 1, first + n, f->count);
    else
        snprintf(status, sizeof(status), "NO ENTRIES ");
    check_row(23, 0, status);
}

// ---- Tests -----------------------------------------------------------------------

static void start(unsigned hibase) {
    c64_reset(hibase, 0x41);
    supervisor_reset();
    sv.last_seq = 0x41;  // the supervisor has seen the old request
    mem[LAUNCHER_REQ_SEQ] = 0x41;
    run_idle();
}

static void test_start(void) {
    start(0x04);
    check(chrout_len >= 3 && chrout_log[0] == 0x8E && chrout_log[1] == 0x08 &&
              chrout_log[2] == 0x93,
          "upper case, no case switch, clear screen");
    check(memcmp(&mem[LAUNCHER_REQ_MAGIC], "LNCH", 4) == 0, "magic LNCH");
    check(mem[LAUNCHER_REQ_VERSION] == LAUNCHER_MB_VERSION, "version");
    check(sv.nlog == 1 && sv.log[0].cmd == LAUNCHER_CMD_LIST && sv.log[0].arg == 0xFFFF &&
              sv.log[0].seq == 0x42,
          "first request LIST $FFFF with the next sequence number");
    bool colours = true;
    for (unsigned i = 0; i < 1000; i++) colours &= mem[COLRAM + i] == TEXT_COLOUR;
    check(colours, "colour RAM in the text colour");
    check_page(F_ROOT, 0, 0);
    check_row(2, 1, "GAMES");
    check_row(2, 30, "DIR");
    check_row(2, 34, "     ");  // no size for folders
    check_row(3, 30, "PRG");
    check_row(3, 34, "    7");
    check_row(24, 0, "RETURN RUN  L LOAD  \x5f BACK  STOP END    ");
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_cursor_and_paging(void) {
    start(0x04);
    unsigned n = sv.nlog;
    press(K_DOWN);
    check_no_request(n);
    check(cursor_row() == 1, "down: cursor on 1 (%d)", cursor_row());
    press(K_UP);
    check(cursor_row() == 0, "up: cursor on 0 (%d)", cursor_row());
    press(K_UP);  // first page: nothing before it
    check_no_request(n);
    check(cursor_row() == 0, "up at the top stays");
    press(K_LEFT);
    check_no_request(n);
    for (int i = 0; i < 19; i++) press(K_DOWN);
    check(cursor_row() == 19, "cursor at the bottom (%d)", cursor_row());
    check_no_request(n);
    press(K_DOWN);  // to the next page
    check_request(n, LAUNCHER_CMD_LIST, 20);
    check_page(F_ROOT, 20, 0);
    n = sv.nlog;
    press(K_UP);  // back to the bottom of the previous page
    check_request(n, LAUNCHER_CMD_LIST, 0);
    check_page(F_ROOT, 0, 19);
    n = sv.nlog;
    press(K_UP);
    press(K_UP);
    press(K_RIGHT);  // a page on, same row
    check_request(n, LAUNCHER_CMD_LIST, 20);
    check_page(F_ROOT, 20, 17);
    n = sv.nlog;
    press(K_RIGHT);  // the last page has 8 entries: the cursor goes to the last
    check_request(n, LAUNCHER_CMD_LIST, 40);
    check_page(F_ROOT, 40, 7);
    n = sv.nlog;
    press(K_RIGHT);
    press(K_DOWN);
    check_no_request(n);
    check(cursor_row() == 7, "no page after the last");
    press(K_LEFT);
    check_request(n, LAUNCHER_CMD_LIST, 20);
    check_page(F_ROOT, 20, 7);
    n = sv.nlog;
    press(K_HOME);
    check_request(n, LAUNCHER_CMD_LIST, 0);
    check_page(F_ROOT, 0, 0);
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_open_and_back(void) {
    start(0x04);
    press(K_RIGHT);
    press(K_DOWN);  // entry 21, MORE GAMES
    unsigned n = sv.nlog;
    press(K_RET);
    check_request(n, LAUNCHER_CMD_OPEN, 21);
    check_page(F_GAMES, 0, 0);
    // Shifted letters (PETSCII $C1 to $DA) show as the graphics set's
    // characters $41 to $5A.
    check(row(3)[1] == (0x42 | 0x00) && row(3)[7] == 0x52, "PETSCII $C2 as screen code $42");
    check_row(3, 34, "  101");
    n = sv.nlog;
    press(K_BACK);
    check_request(n, LAUNCHER_CMD_BACK, 0);
    check_page(F_ROOT, 20, 1);  // back on MORE GAMES
    // Into the image, and the kinds of its files.
    press(K_DOWN);  // 22, DISK.D64
    check_row(4, 30, "D64");
    check_row(4, 34, "  683");
    n = sv.nlog;
    press(K_RET);
    check_request(n, LAUNCHER_CMD_OPEN, 22);
    check_page(F_DISK, 0, 0);
    check_row(2, 30, "PRG");
    check_row(2, 34, "    0");
    check_row(3, 30, "SEQ");
    check_row(3, 34, "65534");
    check_row(4, 30, "USR");
    check_row(5, 30, "REL");
    check_row(5, 34, " 9999");
    check_row(6, 30, "???");
    press(K_BACK);
    check_page(F_ROOT, 20, 2);
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_empty_folder(void) {
    start(0x04);
    press(K_RIGHT);
    press(K_DOWN);
    press(K_DOWN);
    press(K_DOWN);  // 23, EMPTY
    press(K_RET);
    check_page(F_EMPTY, 0, -1);
    check_row(2, 0, " (EMPTY)");
    unsigned n = sv.nlog;
    press(K_RET);
    press(K_L);
    press(K_DOWN);
    press(K_UP);
    press(K_RIGHT);
    press(K_LEFT);
    check_no_request(n);
    press(K_BACK);
    check_page(F_ROOT, 20, 3);
}

static void test_big_folder(void) {
    start(0x04);
    press(K_RIGHT);
    for (int i = 0; i < 4; i++) press(K_DOWN);  // 24, BIG
    press(K_RET);
    check_page(F_BIG, 0, 0);
    for (int i = 0; i < 14; i++) press(K_RIGHT);
    check_page(F_BIG, 280, 0);
    check_row(23, 0, "ENTRIES 281-300 OF 300");
    unsigned n = sv.nlog;
    press(K_RIGHT);
    check_no_request(n);
    for (int i = 0; i < 19; i++) press(K_DOWN);
    check(cursor_row() == 19, "bottom of the last page");
    press(K_DOWN);
    check_no_request(n);
    press(K_LEFT);
    check_request(n, LAUNCHER_CMD_LIST, 260);
    check_page(F_BIG, 260, 19);
    press(K_DOWN);
    check_page(F_BIG, 280, 0);
    // Wrap the sequence number: 300 more requests.
    for (int i = 0; i < 300; i++) press(K_F1);
    check_page(F_BIG, 280, 0);
    check(sv.nlog > 256, "more than 256 requests (%u)", sv.nlog);
    uint8_t s = sv.log[sv.nlog - 1].seq;
    check(s == (uint8_t)(0x42 + sv.nlog - 1), "sequence numbers count up and wrap");
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_run_and_load(void) {
    start(0x04);
    press(K_DOWN);  // 1, FILE 01.PRG
    unsigned n = sv.nlog;
    press(K_RET);
    check_request(n, LAUNCHER_CMD_RUN, 1);
    check_row(23, 0, "LOADING ...");
    n = sv.nlog;
    run_ms(4800);
    check_row(23, 0, "LOADING ...");
    run_ms(400);
    check_row(23, 0, "NO ANSWER - F1 TRIES AGAIN");
    press(K_L);  // not before F1
    check_no_request(n);
    press(K_F1);
    n = sv.nlog;
    press(K_L);
    check_request(n, LAUNCHER_CMD_LOAD, 1);
    run_ms(5200);
    press(K_F1);
    n = sv.nlog;
    press(K_UP);  // GAMES: a folder cannot be loaded
    press(K_L);
    check_no_request(n);
    // A broken file: the error goes on the status line, the page stays.
    press(K_RIGHT);
    for (int i = 0; i < 5; i++) press(K_DOWN);  // 25
    n = sv.nlog;
    press(K_RET);
    check_request(n, LAUNCHER_CMD_RUN, 25);
    check_row(23, 0, "?FILE NOT FOUND                         ");
    check(cursor_row() == 5, "cursor stays after an error");
    check_row(0, 0, "SD CARD /");
    check_row(7, 1, "BROKEN.PRG");
    // F1 reloads the page and keeps the cursor.
    n = sv.nlog;
    press(K_F1);
    check_request(n, LAUNCHER_CMD_LIST, 20);
    check_page(F_ROOT, 20, 5);
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_answer_comes_whole(void) {
    // Halfway through, the body has arrived but not the sequence number:
    // the launcher must still be waiting and show nothing of it.
    start(0x04);
    unsigned n = sv.nlog;
    keys[key_tail++ % sizeof(keys)] = K_RIGHT;
    run_ms(15);
    check(sv.nlog == n + 1 && sv.body_at == 0 && sv.pending, "body there, sequence not yet");
    check_row(23, 0, "PLEASE WAIT");
    check_row(2, 1, "GAMES");
    run_idle();
    check_page(F_ROOT, 20, 0);
}

static void test_stale_answer(void) {
    // An old answer with the sequence number the next request will have
    // from an earlier run must not count: the launcher starts from the
    // answer's sequence number, not the request's.
    c64_reset(0x04, 0x42);
    supervisor_reset();
    sv.silent = true;
    mem[LAUNCHER_REQ_SEQ] = 0x41;
    sv.last_seq = 0x41;
    run_ms(1000);
    check(sv.nlog == 1 && sv.log[0].seq == 0x43, "first request after the old answer (%02X)",
          sv.nlog ? sv.log[0].seq : 0);
    check_row(23, 0, "PLEASE WAIT");
    run_ms(4200);
    check_row(23, 0, "NO ANSWER - F1 TRIES AGAIN");
    check(!returned, "still running");
}

static void test_stop(void) {
    start(0x04);
    press(K_DOWN);
    unsigned n = sv.nlog;
    chrout_len = 0;
    press(K_STOP);
    check(returned, "STOP returns to the caller");
    check(sp_at_return == 0xFF, "with the stack as it was (S=%02X)", sp_at_return);
    check_request(n, LAUNCHER_CMD_QUIT, 0);
    check(memcmp(&mem[LAUNCHER_REQ_MAGIC], "\0\0\0\0", 4) == 0, "magic cleared");
    check(chrout_len == 2 && chrout_log[0] == 0x93 && chrout_log[1] == 0x09,
          "clears the screen and allows the case switch again");

    // STOP while waiting for an answer that never comes.
    start(0x04);
    sv.silent = true;
    press(K_RIGHT);
    run_ms(500);
    check_row(23, 0, "PLEASE WAIT");
    n = sv.nlog;
    press(K_STOP);
    check(returned && sp_at_return == 0xFF, "STOP while waiting returns (S=%02X)", sp_at_return);
    check_request(n, LAUNCHER_CMD_QUIT, 0);
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_screen_elsewhere(void) {
    // Screen memory moved to $0800 (HIBASE = 8): nothing goes to $0400.
    start(0x08);
    check_page(F_ROOT, 0, 0);
    bool untouched = true;
    for (unsigned a = 0x0400; a < 0x07E8; a++) untouched &= mem[a] == 0xAA;
    check(untouched, "$0400 untouched");
    check(bad_writes == 0, "no stray writes (%u, last $%04X)", bad_writes, bad_addr);
}

static void test_ntsc(void) {
    // The same timeout on an NTSC machine: in jiffies, not cycles.
    hz = NTSC_HZ;
    start(0x04);
    check_page(F_ROOT, 0, 0);
    sv.silent = true;
    press(K_F1);
    run_ms(4800);
    check_row(23, 0, "PLEASE WAIT");
    run_ms(400);
    check_row(23, 0, "NO ANSWER - F1 TRIES AGAIN");
    hz = PAL_HZ;
}

static bool row_has(unsigned r, const char *s) {
    return strstr(row_text(r), s) != NULL;
}

static void late_answer(void) {  // to the last request, from sv's folder
    sv.silent = false;
    answer(mem[LAUNCHER_REQ_SEQ]);
}

static void test_late_answer(void) {
    // LIST for the second page: the answer comes after the timeout.
    start(0x04);
    sv.silent = true;
    press(K_RIGHT);
    run_ms(5300);
    const unsigned n = sv.nlog;
    press(K_DOWN);
    press(K_RET);
    press(K_L);
    check(sv.nlog == n, "no request but F1 while an answer is missing");
    check(row_has(3, "FILE 01.PRG"), "the old page stays after the timeout");
    make_page(20);
    late_answer();
    run_ms(100);
    check(row_has(2, "FILE 20.PRG") && row_has(3, "MORE GAMES"), "a late page is shown as a whole");
    press(K_DOWN);
    press(K_RET);
    request_t r = last_request();
    check(r.cmd == LAUNCHER_CMD_OPEN && r.arg == 21, "RETURN acts on the entry it shows");

    // OPEN: the supervisor is in the new folder already.
    start(0x04);
    sv.silent = true;
    press(K_RET);
    run_ms(5300);
    sv.folder = F_GAMES;
    sv.select = 0;
    make_page(0);
    late_answer();
    run_ms(100);
    check(row_has(0, "/GAMES") && row_has(2, "ELITE") && row_text(5)[1] == ' ', "a late folder is shown as a whole");

    // F1 after the timeout gets a new answer.
    start(0x04);
    sv.silent = true;
    press(K_RIGHT);
    run_ms(5300);
    sv.silent = false;
    press(K_F1);
    run_ms(100);
    check(row_has(3, "FILE 01.PRG") && row_has(23, "ENTRIES 1-20 OF 48"), "F1 asks again after a timeout");
    press(K_DOWN);
    press(K_DOWN);
    press(K_RET);
    r = last_request();
    check(r.cmd == LAUNCHER_CMD_RUN && r.arg == 2, "every key works again after F1");
}

static void test_start_again(void) {
    // SYS 49152 after RUN/STOP, with whatever is left in the mailbox.
    start(0x04);
    press(K_STOP);
    check(returned, "RUN/STOP returns");
    const unsigned n = sv.nlog;
    returned = false;
    mem[0x01FF] = (RETURN_TRAP - 1) >> 8;
    mem[0x01FE] = (RETURN_TRAP - 1) & 0xFF;
    pins = M6502_SYNC;
    M6502_SET_ADDR(pins, LAUNCHER_LOAD);
    M6502_SET_DATA(pins, mem[LAUNCHER_LOAD]);
    m6502_set_pc(&cpu, LAUNCHER_LOAD);
    m6502_set_s(&cpu, 0xFD);
    key_head = key_tail = 0;
    run_ms(300);
    check(sv.nlog == n + 1 && last_request().cmd == LAUNCHER_CMD_LIST, "a second start sends a new request");
    check(row_has(0, "SD CARD /"), "a second start shows the page");
}

// The SID test (#50): its result comes with the first request.
static void test_sid(void) {
    static const struct {
        const char *name;
        uint8_t result;
        bool changes;    // the bus changes from read to read: this is not a SID yet
        unsigned max_us; // the time that the test may take
    } kinds[S_KINDS] = {
        [S_PRESENT] = {"a SID", LAUNCHER_SID_PRESENT, false, 5000},
        [S_ENV_DEAD] = {"ENV3 stays 0", LAUNCHER_SID_FAULTY, false, 125000},
        [S_ENV_STUCK] = {"ENV3 stays $FF", LAUNCHER_SID_FAULTY, false, 65000},
        [S_LINE_LOW] = {"D3 stuck low", LAUNCHER_SID_MISSING, false, 2000},
        [S_NO_WRITES] = {"no writes", LAUNCHER_SID_MISSING, false, 2000},
        [S_OPEN_FF] = {"no SID, $FF", LAUNCHER_SID_MISSING, false, 2000},
        [S_OPEN_00] = {"no SID, $00", LAUNCHER_SID_MISSING, false, 2000},
        [S_OPEN_FETCH] = {"no SID, the last fetch", LAUNCHER_SID_MISSING, false, 2000},
        [S_OPEN_WRITE] = {"no SID, the last write", LAUNCHER_SID_MISSING, false, 2000},
        [S_OPEN_NOISE] = {"no SID, noise", LAUNCHER_SID_MISSING, true, 2000},
        [S_OPEN_NOISE2] = {"no SID, $00 and $FF at random", LAUNCHER_SID_MISSING, true, 2000},
        [S_OPEN_TOGGLE] = {"no SID, $00 and $FF in turn", LAUNCHER_SID_MISSING, true, 2000},
        [S_OPEN_COUNT] = {"no SID, counting up", LAUNCHER_SID_MISSING, true, 2000},
        [S_OPEN_VIC] = {"no SID, the VIC-II's fetches", LAUNCHER_SID_MISSING, true, 2000},
    };
    for (unsigned k = 0; k < S_KINDS; k++) {
        sid.kind = (enum sid_kind)k;
        start(0x04);
        const char *n = kinds[k].name;
        const unsigned us = (unsigned)((sid.t_last - sid.t_first) * 1000000u / hz);
        printf("  SID test, %-30s result %u, %6u us\n", n, sv.log[0].sid, us);
        check(sv.nlog == 1 && sv.log[0].sid == kinds[k].result, "%s: result %u, expected %u", n, sv.log[0].sid,
              kinds[k].result);
        check(us <= kinds[k].max_us, "%s: %u us", n, us);
        check(sid.loud == 0 && sid.unknown == 0, "%s: %u loud writes, %u outside the model", n, sid.loud, sid.unknown);
        unsigned left = 0;
        for (unsigned r = 0; r <= 0x18; r++) left += sid.reg[r] != 0;
        check(left == 0, "%s: %u registers are not cleared", n, left);
        check(row_has(2, "GAMES") && bad_writes == 0, "%s: the launcher works on", n);
        if (kinds[k].changes) {
            // A test that only looks for changing values would take this for
            // a SID: 16 reads, 25 cycles apart, as the bring-up ROM's.
            unsigned changes = 0;
            uint8_t last = open_bus();
            for (unsigned i = 0; i < 16; i++, cycle += 25) {
                const uint8_t v = open_bus();
                changes += v != last;
                last = v;
            }
            check(changes >= 4, "%s: only %u changes in 16 reads, so this shows nothing", n, changes);
        }
    }
    // Noise with other seeds.
    unsigned wrong = 0;
    for (unsigned i = 0; i < 200; i++) {
        sid.kind = i & 1 ? S_OPEN_NOISE2 : S_OPEN_NOISE;
        c64_reset(0x04, 0x41);
        supervisor_reset();
        sid.rnd = 0x9E3779B9u * (i + 1);
        while (!mem[LAUNCHER_REQ_SID] && cycle < MS(1000)) step();
        wrong += mem[LAUNCHER_REQ_SID] != LAUNCHER_SID_MISSING;
    }
    check(wrong == 0, "%u of 200 noisy buses are not \"missing\"", wrong);
    // A start with SYS after a program that left the SID playing, its rate
    // counter past the period of rate 0 and the envelope high.
    sid.kind = S_PRESENT;
    c64_reset(0x04, 0x41);
    supervisor_reset();
    memset(sid.reg, 0x5F, 0x19);
    sid.env = 0xFF;
    sid.rate = 10;
    while (!mem[LAUNCHER_REQ_SID] && cycle < MS(1000)) step();
    check(mem[LAUNCHER_REQ_SID] == LAUNCHER_SID_PRESENT, "after a program with sound: result %u", mem[LAUNCHER_REQ_SID]);
    check(sid.first_reg == 0x18 && sid.first_val == 0, "the volume goes to 0 first");
    printf("  SID test, after a program with sound: %u us\n", (unsigned)((sid.t_last - sid.t_first) * 1000000u / hz));
}

int main(void) {
    printf("launcher: %u bytes at $%04X\n", LAUNCHER_SIZE, LAUNCHER_LOAD);
    check(LAUNCHER_SIZE <= 4096, "at most 4 KB");
    check(LAUNCHER_LOAD + LAUNCHER_SIZE + 64 <= LAUNCHER_MB_RSP, "code and data below the answer");
    check(LAUNCHER_RSP_ENTRIES + LAUNCHER_PAGE_ENTRIES * LAUNCHER_ENTRY_SIZE <= LAUNCHER_MB_REQ,
          "answer below the request");
    test_start();
    test_cursor_and_paging();
    test_open_and_back();
    test_empty_folder();
    test_big_folder();
    test_run_and_load();
    test_answer_comes_whole();
    test_stale_answer();
    test_late_answer();
    test_start_again();
    test_stop();
    test_screen_elsewhere();
    test_ntsc();
    test_sid();
    printf("test_launcher: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
