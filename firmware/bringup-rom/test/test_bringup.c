// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Host test of the bring-up ROM (#259). Runs the assembled ROM (bringup.h,
// from build.py) from reset in the m6502 emulator, in a model of the C64:
// RAM with the 6510 port's banking, the ROMs, colour RAM, a VIC-II model
// (registers, raster counter, banks and the sprite-to-background
// collision), a SID model (OSC3, ENV3 of voice 3) and two CIAs from the 6526
// model of the CIA controllers (firmware/libraries/Compact64Cia). Checks the result
// block and the screen on a good model, then injects one fault at a time and
// checks that the ROM finds it. Also runs every scope loop, from the result
// block request and from the menu.

#define CHIPS_IMPL
#include "m6502.h"

#include <stdarg.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "bringup.h"
#include "cia6526.h"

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

// ---- Faults ----------------------------------------------------------------

// The SID, a broken one, or an empty socket: then a read gives the byte that
// is left on the data bus, and nobody knows which that is on the board (#372).
typedef enum {
    SID_GOOD,
    SID_ENV_DEAD,     // ENV3 stays 0
    SID_ENV_STUCK,    // ENV3 stays $FF
    SID_LINE_LOW,     // D3 of the SID stuck low
    SID_NO_WRITES,    // reads work, no write arrives
    SID_OPEN_FF,      // from here on: no SID
    SID_OPEN_00,
    SID_OPEN_FETCH,   // the last byte of the instruction, $D4
    SID_OPEN_WRITE,   // the last byte written
    SID_OPEN_NOISE,   // another byte each time
    SID_OPEN_NOISE2,  // $00 or $FF at random
    SID_OPEN_TOGGLE,  // $00 and $FF in turn
    SID_OPEN_COUNT,   // counting up
} sid_kind_t;

typedef struct {
    bool ntsc;
    uint16_t ram_lo, ram_hi;   // RAM bits stuck at 0 in this range
    uint8_t ram_mask;
    uint16_t alias;            // RAM address lines stuck low
    uint16_t col_addr;         // a colour RAM cell with a stuck bit
    uint8_t col_mask;
    uint8_t vic_reg, vic_mask; // a VIC-II register bit stuck at 0
    uint8_t vic_set_reg, vic_set_mask; // a VIC-II register bit stuck at 1 (0: none)
    bool irq_stuck;            // ~IRQ held low (a short, a pin not set up)
    unsigned nmi_at, nmi_every; // an NMI pulse at this cycle, and again every nmi_every (0: none)
    bool raster_dead;
    bool bank_swap;            // VA14 and VA15 swapped
    bool char_all_banks;       // ~VA14 stuck high at U301: character ROM in banks 1 and 3 too
    bool char_no_bank;         // ... stuck low: character ROM in no bank
    uint8_t bank_low, bank_high; // ~VA14 (1) and ~VA15 (2) stuck at U1401
    // Lines that only the VIC-II's fetches use: address bits as U1401 sees
    // them, A12 and A13 as U301 sees them, and the data that come back. Stuck
    // low, stuck high, and two exchanged (both bits set, or 0).
    uint16_t va_low, va_high, va_swap;
    uint16_t u301_low, u301_high, u301_swap;
    uint8_t vd_low, vd_high, vd_swap;
    bool cia1_missing, cia2_missing;
    bool tod_dead;
    sid_kind_t sid;
    uint32_t noise_seed;       // for SID_OPEN_NOISE and SID_OPEN_NOISE2 (0: the default)
    uint8_t pb_stuck;          // CIA 1 port B bits held low
    bool kernal_bad, char_bad, char_swap, char_zero;
    bool fire;                 // fire held on control port 2
    bool sense_low;            // the cassette port's sense line: PLAY, or a wire to ground
    uint8_t joy;               // other port 2 lines held low (bit 0 up, 1 down)
} faults_t;

static faults_t F;

// ---- The C64 ---------------------------------------------------------------

static uint8_t ram[65536];
static uint8_t kernal[8192], charrom[4096], basic[8192];
static uint8_t colram[1024];
static uint8_t vic[64], sid[32];
static uint8_t port_ddr, port_data;
static cia_t cia1, cia2;
static m6502_t cpu;
static uint64_t pins;
static uint64_t cycle;
static uint64_t gate_cycle;
static uint32_t lfsr = 0x7FFFF8;
static uint32_t sid_acc, open_rnd;  // voice 3's phase; the noise on the open bus
static unsigned open_reads;
static uint8_t last_write;
static unsigned lines, cpl, tod_cycles;

// Access counts for the scope loops.
static unsigned n_dd00_7, n_dd00_6, n_col_r, n_col_w, n_c000_r, n_c000_w, n_e000_r, n_a000_r, n_d000_char_r,
    n_dc04_r, n_dd04_r, n_d41b_r, n_d012_r, n_motor_toggles, n_border_writes, n_gate_on, n_voice3_loud, n_osc3_changes;
static uint8_t last_port01, last_border, last_osc3;

static uint8_t port_value(void) {
    const uint8_t in = F.sense_low ? 0xEF : 0xFF;  // bit 4: the cassette keys
    return (uint8_t)((port_data & port_ddr) | (in & ~port_ddr));
}

static unsigned raster(void) {
    if (F.raster_dead) return 0;
    return (unsigned)((cycle / cpl) % lines);
}

static unsigned vic_bank(void) {
    unsigned pa = cia_pa_out(&cia2) & 3u;
    if (F.bank_swap) pa = ((pa & 1u) << 1) | (pa >> 1);
    pa = (pa & ~(unsigned)F.bank_low) | F.bank_high;
    return 3u - pa;
}

// The bank as U301 sees it: only the exchange at CIA 2 reaches it.
static unsigned vic_bank_u301(void) {
    unsigned pa = cia_pa_out(&cia2) & 3u;
    if (F.bank_swap) pa = ((pa & 1u) << 1) | (pa >> 1);
    return 3u - pa;
}

static unsigned wrong(unsigned v, unsigned low, unsigned high, unsigned swap) {
    v = (v & ~low) | high;
    const unsigned two = v & swap;
    return two && two != swap ? v ^ swap : v;
}

// The VIC-II's view of memory in its bank: the character ROM at $1000 in
// banks 0 and 2. U301 selects it, U1401 answers.
static uint8_t vic_mem(unsigned bank, unsigned a) {
    a &= 0x3FFF;
    const unsigned at_u301 = wrong(a, F.u301_low, F.u301_high, F.u301_swap);
    const bool rom = !F.char_no_bank && (!(vic_bank_u301() & 1u) || F.char_all_banks) && (at_u301 & 0x3000) == 0x1000;
    a = wrong(a, F.va_low, F.va_high, F.va_swap);
    const uint8_t d = rom ? charrom[a & 0x0FFF] : ram[bank * 0x4000u + a];
    return (uint8_t)wrong(d, F.vd_low, F.vd_high, F.vd_swap);
}

// The sprites, a bit each, that touch the characters under them.
static uint8_t collisions(void) {
    const unsigned bank = vic_bank();
    const unsigned screen = ((vic[0x18] >> 4) & 15u) * 0x400u;
    const unsigned chars = ((vic[0x18] >> 1) & 7u) * 0x800u;
    uint8_t hit = 0;
    for (unsigned n = 0; n < 8; n++) {
        if (!(vic[0x15] & (1u << n))) continue;
        const unsigned ptr = vic_mem(bank, screen + 0x3F8 + n);
        const int x = vic[2 * n] | (((vic[0x10] >> n) & 1) << 8), y = vic[2 * n + 1];
        for (unsigned i = 0; i < 63; i++) {
            const uint8_t bits = vic_mem(bank, ptr * 64u + i);
            const int ln = y + 1 + (int)(i / 3);
            if (!bits || ln < 51 || ln > 250) continue;
            for (int b = 0; b < 8; b++) {
                const int px = x + (int)(i % 3) * 8 + b - 24;
                if (!(bits & (0x80 >> b)) || px < 0 || px > 319) continue;
                const unsigned code = vic_mem(bank, screen + (unsigned)((ln - 51) / 8 * 40 + px / 8));
                if (vic_mem(bank, chars + code * 8u + (unsigned)((ln - 51) % 8)) & (0x80 >> (px % 8))) hit |= (uint8_t)(1u << n);
            }
        }
    }
    return hit;
}

static uint8_t vic_read(unsigned r) {
    r &= 0x3F;
    switch (r) {
    case 0x11: return (uint8_t)((vic[0x11] & 0x7F) | ((raster() >> 8) << 7));
    case 0x12: return (uint8_t)raster();
    case 0x16: return vic[r] | 0xC0;
    case 0x18: return vic[r] | 0x01;
    case 0x19: return 0x70;
    case 0x1A: return vic[r] | 0xF0;
    case 0x1E: return 0;
    case 0x1F: return collisions();
    default: break;
    }
    if (r >= 0x20 && r <= 0x2E) return (vic[r] | 0xF0) | (r == F.vic_set_reg ? F.vic_set_mask : 0);
    if (r > 0x2E) return 0xFF;
    uint8_t v = vic[r];
    if (r == F.vic_reg) v &= (uint8_t)~F.vic_mask;
    return v;
}

static uint8_t open_bus(void) {
    open_rnd ^= open_rnd << 13;
    open_rnd ^= open_rnd >> 17;
    open_rnd ^= open_rnd << 5;
    open_reads++;
    switch (F.sid) {
    case SID_OPEN_FF: return 0xFF;
    case SID_OPEN_FETCH: return 0xD4;
    case SID_OPEN_WRITE: return last_write;
    case SID_OPEN_NOISE: return (uint8_t)(open_rnd >> 11);
    case SID_OPEN_NOISE2: return open_rnd & 0x800 ? 0xFF : 0;
    case SID_OPEN_TOGGLE: return open_reads & 1 ? 0xFF : 0;
    case SID_OPEN_COUNT: return (uint8_t)open_reads;
    default: return 0;
    }
}

static uint8_t sid_read(unsigned r) {
    r &= 0x1F;
    if (F.sid >= SID_OPEN_FF) return open_bus();
    uint8_t v = 0;  // write-only registers read back as the last bus value; 0 here
    if (r == 0x1B && (sid[0x12] & 0x80)) {
        for (int i = 0; i < 8; i++) {
            const uint32_t b = ((lfsr >> 22) ^ (lfsr >> 17)) & 1u;
            lfsr = ((lfsr << 1) | b) & 0x7FFFFF;
        }
        v = (uint8_t)lfsr;
    } else if (r == 0x1B && (sid[0x12] & 0x40)) {
        // Pulse: high while the phase is at or past the width, and with the test bit.
        const unsigned width = sid[0x10] | (sid[0x11] & 0xFu) << 8;
        v = (sid[0x12] & 8) || (sid_acc >> 12) >= width ? 0xFF : 0;
    } else if (r == 0x1C) {
        const uint64_t e = (cycle - gate_cycle) / 8u;
        v = !(sid[0x12] & 1) ? 0 : e > 255 ? 255 : (uint8_t)e;
        if (F.sid == SID_ENV_DEAD) v = 0;
        if (F.sid == SID_ENV_STUCK) v = 0xFF;
    }
    return F.sid == SID_LINE_LOW ? v & 0xF7 : v;
}

static void sid_write(unsigned r, uint8_t v) {
    r &= 0x1F;
    if (F.sid == SID_NO_WRITES) return;
    if (r == 0x12 && (v & 1) && !(sid[0x12] & 1)) gate_cycle = cycle;
    if (r == 0x04 && (v & 1) && !(sid[0x04] & 1)) n_gate_on++;
    sid[r] = v;
    // Voice 3 is only for the SID test, which is silent; the tone is voice 1's.
    n_voice3_loud += sid[0x12] && (sid[0x18] & 0x0F);
}

static uint16_t ram_addr(uint16_t a) {
    return (uint16_t)(a & ~F.alias);
}

static uint8_t ram_read(uint16_t a) {
    uint8_t v = ram[ram_addr(a)];
    if (a >= F.ram_lo && a <= F.ram_hi) v &= (uint8_t)~F.ram_mask;
    return v;
}

static uint8_t bus_read(uint16_t a) {
    const uint8_t p = port_value();
    const bool lo = p & 1, hi = p & 2, ch = p & 4;
    if (a == 0) return port_ddr;
    if (a == 1) return p;
    if (a >= 0xA000 && a < 0xC000 && lo && hi) {
        n_a000_r += a == 0xA000;
        return basic[a - 0xA000];
    }
    if (a >= 0xE000 && hi) {
        n_e000_r += a == 0xE000;
        return kernal[a - 0xE000];
    }
    if (a >= 0xD000 && a < 0xE000 && (lo || hi)) {
        if (!ch) {
            n_d000_char_r += a == 0xD000;
            return charrom[a - 0xD000];
        }
        if (a < 0xD400) {
            n_d012_r += (a & 0x3F) == 0x12;
            return vic_read(a);
        }
        if (a < 0xD800) {
            const uint8_t v = sid_read(a);
            if ((a & 0x1F) == 0x1B) {
                n_d41b_r++;
                n_osc3_changes += v != last_osc3;
                last_osc3 = v;
            }
            return v;
        }
        if (a < 0xDC00) {
            const unsigned i = a - 0xD800u;
            n_col_r += a == 0xD800;
            uint8_t v = colram[i];
            if (i == F.col_addr - 0xD800u) v &= (uint8_t)~F.col_mask;
            return (uint8_t)(((cycle * 37u) & 0xF0u) | (v & 0x0F));  // the upper four bits are open
        }
        if (a < 0xDD00) {
            n_dc04_r += (a & 0xF) == 4;
            return F.cia1_missing ? 0xFF : cia_read(&cia1, a & 0xF);
        }
        if (a < 0xDE00) {
            n_dd04_r += (a & 0xF) == 4;
            return F.cia2_missing ? 0xFF : cia_read(&cia2, a & 0xF);
        }
        return 0xFF;
    }
    n_c000_r += a == 0xC000;
    return ram_read(a);
}

static void bus_write(uint16_t a, uint8_t d) {
    last_write = d;
    const uint8_t p = port_value();
    const bool lo = p & 1, hi = p & 2, ch = p & 4;
    if (a == 0) port_ddr = d;
    if (a == 1) {
        port_data = d;
        const uint8_t now = port_value();
        if ((now ^ last_port01) & 0x20) n_motor_toggles++;
        last_port01 = now;
    }
    if (a >= 0xD000 && a < 0xE000 && (lo || hi) && ch) {
        if (a < 0xD400) {
            const unsigned r = a & 0x3F;
            if (r == 0x20) {
                n_border_writes++;
                last_border = d;
            }
            if (r != 0x19 && r != 0x1E && r != 0x1F) vic[r] = d;
        } else if (a < 0xD800) {
            sid_write(a, d);
        } else if (a < 0xDC00) {
            n_col_w += a == 0xD800;
            colram[a - 0xD800] = d & 0x0F;
        } else if (a < 0xDD00) {
            if (!F.cia1_missing) cia_write(&cia1, a & 0xF, d);
        } else if (a < 0xDE00) {
            if ((a & 0xF) == 0) {
                n_dd00_7 += d == 7;
                n_dd00_6 += d == 6;
            }
            if (!F.cia2_missing) cia_write(&cia2, a & 0xF, d);
        }
        return;
    }
    n_c000_w += a == 0xC000;
    ram[ram_addr(a)] = d;
}

// ~RESET, with what RAM holds.
static void cpu_reset(void) {
    port_ddr = 0;
    port_data = 0;
    m6502_desc_t desc;
    memset(&desc, 0, sizeof(desc));
    pins = m6502_init(&cpu, &desc);
}

static void machine_reset(void) {
    memset(ram, 0, sizeof(ram));
    for (unsigned i = 0; i < sizeof(ram); i++) ram[i] = (uint8_t)(i * 7u + (i >> 8));  // not zeros
    memcpy(kernal, bringup_kernal, sizeof(kernal));
    memcpy(charrom, bringup_char, sizeof(charrom));
    for (unsigned i = 0; i < sizeof(basic); i++) basic[i] = (uint8_t)(i ^ (i >> 5));
    if (F.kernal_bad) kernal[0x1800] ^= 0x10;  // in the unused part
    if (F.char_bad) charrom[0x0123] ^= 0x01;
    if (F.char_swap) {  // as an address line fault would: same bytes, other places
        const uint8_t t = charrom[0x0100];
        charrom[0x0100] = charrom[0x0108];
        charrom[0x0108] = t;
    }
    if (F.char_zero) memset(charrom, 0, sizeof(charrom));
    memset(colram, 0, sizeof(colram));
    memset(vic, 0, sizeof(vic));
    memset(sid, 0, sizeof(sid));
    sid_acc = 0;
    open_rnd = F.noise_seed ? F.noise_seed : 0x2545F491u;
    open_reads = 0;
    port_ddr = 0;
    port_data = 0;
    last_port01 = 0xFF;
    cia_init(&cia1, CIA_MODEL_6526);
    cia_init(&cia2, CIA_MODEL_6526);
    lines = F.ntsc ? 263 : 312;
    cpl = F.ntsc ? 65 : 63;
    tod_cycles = F.ntsc ? 1022727u / 60u : 985248u / 50u;
    cycle = 0;
    n_dd00_7 = n_dd00_6 = n_col_r = n_col_w = n_c000_r = n_c000_w = n_e000_r = n_a000_r = n_d000_char_r = 0;
    n_dc04_r = n_dd04_r = n_d41b_r = n_d012_r = n_motor_toggles = n_border_writes = n_gate_on = 0;
    n_voice3_loud = n_osc3_changes = 0;
    cpu_reset();
}

static void step(void) {
    pins = m6502_tick(&cpu, pins);
    const uint16_t a = M6502_GET_ADDR(pins);
    uint8_t pa = 0xFF;
    if (F.fire) pa &= (uint8_t)~0x10;
    pa &= (uint8_t)~F.joy;
    cia1.pa_pins = (uint8_t)(cia_pa_out(&cia1) & pa);
    cia1.pb_pins = (uint8_t)(cia_pb_out(&cia1) & (uint8_t)~F.pb_stuck);
    cia2.pa_pins = cia_pa_out(&cia2);
    cia2.pb_pins = cia_pb_out(&cia2);
    if (pins & M6502_RW) {
        M6502_SET_DATA(pins, bus_read(a));
    } else {
        bus_write(a, M6502_GET_DATA(pins));
    }
    if (!F.tod_dead && cycle % tod_cycles == 0) {
        cia_tod_tick(&cia1);
        cia_tod_tick(&cia2);
    }
    cia_clock(&cia1);
    cia_clock(&cia2);
    sid_acc = (sid[0x12] & 8) ? 0 : (sid_acc + (sid[0x0E] | (unsigned)sid[0x0F] << 8)) & 0xFFFFFFu;
    cycle++;
    pins &= ~(M6502_IRQ | M6502_NMI);
    if ((!F.cia1_missing && cia_irq(&cia1)) || F.irq_stuck) pins |= M6502_IRQ;
    if (!F.cia2_missing && cia_irq(&cia2)) pins |= M6502_NMI;
    if (F.nmi_at && cycle >= F.nmi_at) {
        const uint64_t since = F.nmi_every ? (cycle - F.nmi_at) % F.nmi_every : cycle - F.nmi_at;
        if (since < 10) pins |= M6502_NMI;
    }
}

#define RB(off) ram[BRINGUP_##off]
#define STATUS(t) ram[BRINGUP_RB_STATUS + BRINGUP_##t]

// Runs until the result block says done or halted, or `max` cycles.
static bool run_tests(uint64_t max) {
    while (cycle < max) {
        for (int i = 0; i < 1000; i++) step();
        const uint8_t s = ram[BRINGUP_RB_STATE];
        if (!memcmp(&ram[BRINGUP_RB_MAGIC], "BRUP", 4) && (s == BRINGUP_STATE_DONE || s == BRINGUP_STATE_HALTED))
            return true;
    }
    return false;
}

static void run_cycles(uint64_t n) {
    const uint64_t end = cycle + n;
    while (cycle < end) step();
}

// The screen row as text (the ROM writes ASCII codes), trailing spaces cut.
static const char *screen_row(unsigned row) {
    static char buf[41];
    for (unsigned c = 0; c < 40; c++) {
        const uint8_t v = ram[0x0400 + row * 40 + c] & 0x7F;
        buf[c] = (v >= 0x20 && v < 0x7F) ? (char)v : '?';
    }
    buf[40] = 0;
    for (int c = 39; c >= 0 && buf[c] == ' '; c--) buf[c] = 0;
    return buf;
}

static bool screen_has(const char *text) {
    for (unsigned r = 0; r < 25; r++)
        if (strstr(screen_row(r), text)) return true;
    return false;
}

static const char *const names[] = {"ZP", "RAM", "COLOR", "KERNAL", "CHAR", "BASIC", "VIC", "RASTER", "BANK",
                                    "CIA1", "CIA2", "IRQ", "NMI", "TOD1", "TOD2", "SID", "PORTS", "CASS",
                                    "VADDR"};

// Every test passes except those in `fail` (bit n: test n), which fail, and
// those in `skip`, which are skipped. BASIC and the cassette keys have no
// status.
static void expect_statuses(const char *what, uint32_t fail, uint32_t skip) {
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) {
        uint8_t want = BRINGUP_ST_PASS;
        if (t == BRINGUP_T_BASIC || t == BRINGUP_T_CASS) want = BRINGUP_ST_NONE;
        if (fail & (1u << t)) want = BRINGUP_ST_FAIL;
        if (skip & (1u << t)) want = BRINGUP_ST_SKIP;
        const uint8_t got = ram[BRINGUP_RB_STATUS + t];
        check(got == want, "%s: %s status %u, expected %u", what, names[t], got, want);
    }
}

#define BIT(t) (1u << BRINGUP_T_##t)

static void run_good(const char *what) {
    machine_reset();
    check(run_tests(40000000), "%s: done within 40 M cycles (at %llu)", what, (unsigned long long)cycle);
    check(RB(RB_STATE) == BRINGUP_STATE_DONE, "%s: state done", what);
    check(RB(RB_VERSION) == BRINGUP_RB_VERSION_2, "%s: version", what);
}

static void test_good(bool ntsc) {
    memset(&F, 0, sizeof(F));
    F.ntsc = ntsc;
    const char *what = ntsc ? "good NTSC" : "good PAL";
    run_good(what);
    expect_statuses(what, 0, 0);
    const unsigned l = RB(RB_LINES) | RB(RB_LINES + 1) << 8;
    check(l == (ntsc ? 263u : 312u), "%s: %u lines", what, l);
    check(RB(RB_RAM_ERRS) == 0 && RB(RB_RAM_BLOCKS) == 0 && RB(RB_RAM_BLOCKS + 1) == 0, "%s: no RAM errors", what);
    check(RB(RB_RAM_HIGH_SKIPPED) == 0, "%s: RAM under the ROMs tested", what);
    check(RB(RB_ZP_RETRY) == 0, "%s: zero page test passed the first time", what);
    check(RB(RB_RAM_ADDR) == 0 && RB(RB_RAM_ADDR + 1) == 0 && RB(RB_RAM_BITS) == 0,
          "%s: no leftover bad address in the result block (%02x%02x %02x)", what, RB(RB_RAM_ADDR + 1),
          RB(RB_RAM_ADDR), RB(RB_RAM_BITS));
    check((unsigned)(RB(RB_KSUM) | RB(RB_KSUM + 1) << 8) == BRINGUP_KERNAL_SUM, "%s: ROM sum", what);
    check((unsigned)(RB(RB_CSUM) | RB(RB_CSUM + 1) << 8) == BRINGUP_CHAR_SUM, "%s: character ROM sum", what);
    unsigned s1 = 0, s2 = 0;
    for (unsigned i = 0; i < sizeof(basic); i++) {
        s1 += basic[i];
        s1 = (s1 & 0xFF) + (s1 >> 8);
        s2 += s1;
        s2 = (s2 & 0xFF) + (s2 >> 8);
    }
    check((unsigned)(RB(RB_BSUM) | RB(RB_BSUM + 1) << 8) == (s1 | s2 << 8), "%s: BASIC sum", what);
    for (unsigned b = 0; b < 4; b++)
        check(RB(RB_BANKS + b) == (1u << b), "%s: bank %u saw %02x", what, b, RB(RB_BANKS + b));
    check(RB(RB_CIA1) == 0x1F && RB(RB_CIA2) == 0x1F, "%s: CIA flags %02x %02x", what, RB(RB_CIA1), RB(RB_CIA2));
    check(RB(RB_IRQS) >= 8 && RB(RB_IRQS) <= 14, "%s: %u IRQs", what, RB(RB_IRQS));
    check(RB(RB_NMIS) >= 8 && RB(RB_NMIS) <= 14, "%s: %u NMIs", what, RB(RB_NMIS));
    check(RB(RB_TOD1) >= 2 && RB(RB_TOD1) <= 3, "%s: TOD %u tenths", what, RB(RB_TOD1));
    check(RB(RB_PA) == 0xFF && RB(RB_PB) == 0xFF, "%s: ports idle", what);
    check(RB(RB_OSC3) == 32 && RB(RB_ENV3_OFF) == 0 && RB(RB_ENV3) == 0xFF, "%s: SID %02x %02x %02x", what,
          RB(RB_OSC3), RB(RB_ENV3_OFF), RB(RB_ENV3));
    check(strstr(screen_row(17), "PASS 20 00 FF") != NULL, "%s: SID row '%s'", what, screen_row(17));
    // The SID test makes no sound and leaves the registers 0; the tone then
    // uses voice 1.
    unsigned set = 0;
    for (unsigned r = 0x07; r < 0x18; r++) set += sid[r] != 0;
    check(n_voice3_loud == 0 && set == 0 && sid[0x18] == 0x0F, "%s: voice 3 loud %u times, %u registers left, volume %02x",
          what, n_voice3_loud, set, sid[0x18]);
    // The screen.
    check(!strcmp(screen_row(0), "COMPACT 64 BRING-UP ROM 1"), "%s: title '%s'", what, screen_row(0));
    check(!strncmp(screen_row(3), "RAM", 3) && !strncmp(screen_row(3) + 18, "PASS", 4), "%s: RAM row '%s'", what,
          screen_row(3));
    check(strstr(screen_row(9), ntsc ? "263 NTSC" : "312 PAL") != NULL, "%s: raster row '%s'", what, screen_row(9));
    check(strstr(screen_row(10), "1248") != NULL, "%s: bank row '%s'", what, screen_row(10));
    check(screen_has("FIRE ON PORT 2: SCOPE LOOPS"), "%s: menu hint", what);
    check((RB(RB_PASSES) | RB(RB_PASSES + 1) << 8) == 1 && !strcmp(screen_row(22), "PASSES 00001, WITH NEW ERRORS 00000"),
          "%s: one pass, row '%s'", what, screen_row(22));
    check((colram[3 * 40 + 18] & 0x0F) == 5, "%s: PASS in green", what);
    check(vic[0x15] == 0xFF, "%s: eight sprites on", what);
    // They do not cover the hint on row 23 (lines 235 to 242; a sprite at
    // Y shows on lines Y+1 to Y+21) and still show above the border (251).
    bool below = true;
    for (unsigned i = 0; i < 8; i++) below &= vic[0x01 + 2 * i] >= 242 && vic[0x01 + 2 * i] + 1 <= 250;
    check(below, "%s: the sprites are below the hint, on row 24", what);
    check(n_gate_on == 1, "%s: a tone", what);
    check((vic[0x11] & 0x10) && vic[0x18] == 0x14, "%s: display on, screen $0400", what);
    // The colour bars: colours 0 to 15 from column 4.
    bool bars = true;
    for (unsigned c = 0; c < 32; c++) bars &= (colram[21 * 40 + 4 + c] & 0x0F) == c / 2 && ram[0x0400 + 21 * 40 + 4 + c] == 0xA0;
    check(bars, "%s: colour bars", what);
}

typedef struct {
    const char *what;
    faults_t f;
    uint32_t fail, skip;
} fault_case_t;

static void test_faults(void) {
    const fault_case_t cases[] = {
        {"RAM bit 3 stuck in $8000-$8FFF", {.ram_lo = 0x8000, .ram_hi = 0x8FFF, .ram_mask = 0x08}, BIT(RAM), 0},
        {"RAM bit 0 stuck under the KERNAL", {.ram_lo = 0xF000, .ram_hi = 0xF0FF, .ram_mask = 0x01}, BIT(RAM), 0},
        {"RAM address line A11 stuck", {.alias = 0x0800}, BIT(RAM), BIT(VADDR) | BIT(BANK)},
        {"RAM address line A12 stuck", {.alias = 0x1000}, BIT(RAM), BIT(VADDR) | BIT(BANK)},
        {"RAM address line A13 stuck", {.alias = 0x2000}, BIT(RAM), BIT(VADDR) | BIT(BANK)},
        {"colour RAM bit 2 stuck", {.col_addr = 0xD9A5, .col_mask = 0x04}, BIT(COLOR), 0},
        {"VIC-II register bit stuck", {.vic_reg = 0x05, .vic_mask = 0x08}, BIT(VIC), 0},
        {"border colour bit 0 stuck at 1", {.vic_set_reg = 0x20, .vic_set_mask = 0x01}, BIT(VIC), 0},
        {"background colour bit 2 stuck at 1", {.vic_set_reg = 0x21, .vic_set_mask = 0x04}, BIT(VIC), 0},
        {"~IRQ held low", {.irq_stuck = true}, BIT(IRQ), 0},
        {"raster counter dead", {.raster_dead = true}, BIT(RASTER), 0},
        {"VA14 and VA15 swapped", {.bank_swap = true}, BIT(BANK), 0},
        {"~VA14 stuck high at U301", {.char_all_banks = true}, BIT(BANK), 0},
        {"~VA14 stuck low at U301", {.char_no_bank = true}, BIT(BANK) | BIT(VADDR), 0},
        // The floating bus reads $FF: the port lines look idle.
        {"no CIA 1", {.cia1_missing = true}, BIT(CIA1) | BIT(IRQ) | BIT(TOD1), 0},
        {"no CIA 2", {.cia2_missing = true}, BIT(CIA2) | BIT(NMI) | BIT(TOD2), BIT(BANK)},
        {"no TOD clock", {.tod_dead = true}, BIT(TOD1) | BIT(TOD2), 0},
        {"control port line stuck", {.pb_stuck = 0x01}, BIT(PORTS), 0},
        {"ROM image damaged", {.kernal_bad = true}, BIT(KERNAL), 0},
        {"character ROM damaged", {.char_bad = true}, BIT(CHAR), 0},
        {"character ROM bytes swapped", {.char_swap = true}, BIT(CHAR) | BIT(BANK) | BIT(VADDR), 0},
        {"character ROM missing (zeros)", {.char_zero = true}, BIT(CHAR) | BIT(BANK) | BIT(VADDR), 0},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        F = cases[i].f;
        machine_reset();
        const bool done = run_tests(80000000);
        check(done && RB(RB_STATE) == BRINGUP_STATE_DONE, "%s: done (state %u)", cases[i].what, RB(RB_STATE));
        expect_statuses(cases[i].what, cases[i].fail, cases[i].skip);
    }
    // Details of two of them.
    memset(&F, 0, sizeof(F));
    F.ram_lo = 0x8000;
    F.ram_hi = 0x8FFF;
    F.ram_mask = 0x08;
    machine_reset();
    run_tests(40000000);
    const unsigned a = RB(RB_RAM_ADDR) | RB(RB_RAM_ADDR + 1) << 8;
    const unsigned blocks = RB(RB_RAM_BLOCKS) | RB(RB_RAM_BLOCKS + 1) << 8;
    check(a >= 0x8000 && a <= 0x8FFF && RB(RB_RAM_BITS) == 0x08, "stuck bit: first bad $%04x bits %02x", a,
          RB(RB_RAM_BITS));
    check(blocks == 0x0100, "stuck bit: block mask %04x", blocks);
    check(RB(RB_RAM_ERRS) == 255, "stuck bit: errors saturate at 255 (%u)", RB(RB_RAM_ERRS));
    check(strstr(screen_row(3), "FAIL") && strstr(screen_row(3), "08"), "stuck bit: RAM row '%s'", screen_row(3));
    // A13 stuck: found by the address line test, the full test skipped.
    memset(&F, 0, sizeof(F));
    F.alias = 0x2000;
    machine_reset();
    run_tests(40000000);
    check((RB(RB_RAM_ALINES) | RB(RB_RAM_ALINES + 1) << 8) == 0x2000, "A13 stuck: address lines %02x%02x",
          RB(RB_RAM_ALINES + 1), RB(RB_RAM_ALINES));
    check(RB(RB_RAM_HIGH_SKIPPED) == 1, "A13 stuck: full test skipped");
    check(strstr(screen_row(3), "FAIL LINE 2000") != NULL, "A13 stuck: RAM row '%s'", screen_row(3));
    // ~IRQ held low: the handler masks IRQs after 32 entries, the test fails.
    memset(&F, 0, sizeof(F));
    F.irq_stuck = true;
    machine_reset();
    run_tests(40000000);
    check(RB(RB_IRQS) == 32 && STATUS(T_IRQ) == BRINGUP_ST_FAIL, "~IRQ held low: %u IRQs, FAIL", RB(RB_IRQS));
    // RAM at $C000 bad: the part under the ROMs is not tested.
    memset(&F, 0, sizeof(F));
    F.ram_lo = 0xC800;
    F.ram_hi = 0xC800;
    F.ram_mask = 0x80;
    machine_reset();
    run_tests(40000000);
    check(RB(RB_RAM_HIGH_SKIPPED) == 1 && STATUS(T_RAM) == BRINGUP_ST_FAIL, "bad $C800: high part skipped");
}

// Each line that the VIC-II's fetches use, stuck low, stuck high and exchanged
// with the next one (#398).
static void vic_line(const char *what, unsigned n, uint32_t fail) {
    machine_reset();
    const bool done = run_tests(80000000);
    check(done && RB(RB_STATE) == BRINGUP_STATE_DONE, "%s %u: done (state %u)", what, n, RB(RB_STATE));
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++)
        if (fail & (1u << t))
            check(ram[BRINGUP_RB_STATUS + t] == BRINGUP_ST_FAIL, "%s %u: %s does not see it", what, n, names[t]);
    const unsigned got = RB(RB_VLINES) | RB(RB_VLINES + 1) << 8;
    if (fail & BIT(VADDR)) {
        char text[24];
        snprintf(text, sizeof(text), "FAIL LINE %04X", got);
        check(strstr(screen_row(20), text) != NULL, "%s %u: row '%s', expected %s", what, n, screen_row(20), text);
    }
}

static void test_vic_lines(void) {
    for (unsigned n = 0; n < 14; n++) {
        const uint16_t bit = (uint16_t)(1u << n);
        const uint32_t fail = BIT(VADDR) | (n >= 12 ? BIT(BANK) : 0);
        memset(&F, 0, sizeof(F));
        F.va_low = bit;
        vic_line("VIC-II address low", n, fail);
        memset(&F, 0, sizeof(F));
        F.va_high = bit;
        vic_line("VIC-II address high", n, fail);
        if (n < 13) {
            memset(&F, 0, sizeof(F));
            F.va_swap = (uint16_t)(3u << n);
            vic_line("VIC-II address exchanged from", n, n == 12 ? fail : BIT(VADDR));
        }
    }
    for (unsigned n = 0; n < 8; n++) {
        memset(&F, 0, sizeof(F));
        F.vd_low = (uint8_t)(1u << n);
        vic_line("VIC-II data low", n, BIT(VADDR));
        memset(&F, 0, sizeof(F));
        F.vd_high = (uint8_t)(1u << n);
        vic_line("VIC-II data high", n, BIT(VADDR));
        if (n < 7) {
            memset(&F, 0, sizeof(F));
            F.vd_swap = (uint8_t)(3u << n);
            vic_line("VIC-II data exchanged from", n, BIT(VADDR));
        }
    }
    // A12 and A13 at U301, which selects the character ROM with them.
    for (unsigned n = 12; n < 14; n++) {
        memset(&F, 0, sizeof(F));
        F.u301_low = (uint16_t)(1u << n);
        vic_line("U301 address low", n, BIT(BANK));
        memset(&F, 0, sizeof(F));
        F.u301_high = (uint16_t)(1u << n);
        vic_line("U301 address high", n, BIT(BANK));
    }
    memset(&F, 0, sizeof(F));
    F.u301_swap = 0x3000;
    vic_line("U301 address exchanged from", 12, BIT(BANK));
    // ~VA14 and ~VA15 at U1401.
    for (unsigned n = 0; n < 2; n++) {
        memset(&F, 0, sizeof(F));
        F.bank_low = (uint8_t)(1u << n);
        vic_line("bank line low", 14 + n, BIT(BANK));
        memset(&F, 0, sizeof(F));
        F.bank_high = (uint8_t)(1u << n);
        vic_line("bank line high", 14 + n, BIT(BANK));
    }
}

// The SID test (#372) with broken SIDs, and without one, whatever is left on
// the data bus: it has to fail, and nothing else.
static void test_sid(void) {
    const struct {
        const char *what;
        sid_kind_t kind;
        uint32_t seed;
        int osc3;  // right values of OSC3, -1: any but 32
    } cases[] = {
        {"SID: ENV3 stays 0", SID_ENV_DEAD, 0, 32},
        {"SID: ENV3 stays $FF", SID_ENV_STUCK, 0, 32},
        {"SID: D3 stuck low", SID_LINE_LOW, 0, 15},
        {"SID: no writes", SID_NO_WRITES, 0, 15},
        {"no SID, $FF", SID_OPEN_FF, 0, 17},
        {"no SID, $00", SID_OPEN_00, 0, 15},
        {"no SID, the last fetch", SID_OPEN_FETCH, 0, 0},
        {"no SID, the last write", SID_OPEN_WRITE, 0, -1},
        {"no SID, $00 and $FF at random", SID_OPEN_NOISE2, 0, -1},
        {"no SID, $00 and $FF in turn", SID_OPEN_TOGGLE, 0, -1},
        {"no SID, counting up", SID_OPEN_COUNT, 0, -1},
        // With these two the ROM's first test, which looked for changes of
        // OSC3 and an ENV3 of at least $F0, saw a SID.
        {"no SID, noise", SID_OPEN_NOISE, 4 * 0x9E3779B9u, -1},
        {"no SID, other noise", SID_OPEN_NOISE, 7 * 0x9E3779B9u, -1},
        {"no SID, one more noise", SID_OPEN_NOISE, 0, -1},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        memset(&F, 0, sizeof(F));
        F.sid = cases[i].kind;
        F.noise_seed = cases[i].seed;
        run_good(cases[i].what);
        expect_statuses(cases[i].what, BIT(SID), 0);
        const int n = RB(RB_OSC3);
        check(cases[i].osc3 < 0 ? n < 32 : n == cases[i].osc3, "%s: %d right values of OSC3", cases[i].what, n);
        check(strstr(screen_row(17), "FAIL") != NULL, "%s: row '%s'", cases[i].what, screen_row(17));
        check(n_voice3_loud == 0, "%s: silent", cases[i].what);
    }
}

// Zero page or stack bad: the border flashes and the ROM stops.
static void test_zero_page(void) {
    memset(&F, 0, sizeof(F));
    F.ram_lo = 0x0180;
    F.ram_hi = 0x0180;
    F.ram_mask = 0x20;
    machine_reset();
    check(run_tests(5000000), "stack fault: halts");
    check(RB(RB_STATE) == BRINGUP_STATE_HALTED, "stack fault: state halted");
    check(STATUS(T_ZP) == BRINGUP_ST_FAIL, "stack fault: status");
    check(RB(RB_ZP_ADDR) == 0x80 && RB(RB_ZP_ADDR + 1) == 0x01 && RB(RB_ZP_BITS) == 0x20, "stack fault: $%02x%02x %02x",
          RB(RB_ZP_ADDR + 1), RB(RB_ZP_ADDR), RB(RB_ZP_BITS));
    const unsigned before = n_border_writes;
    run_cycles(500000);
    check(n_border_writes - before >= 20, "stack fault: border flashes (%u writes)", n_border_writes - before);
    memset(&F, 0, sizeof(F));
    F.ram_lo = 0x0042;
    F.ram_hi = 0x0042;
    F.ram_mask = 0x01;
    machine_reset();
    run_tests(5000000);
    check(RB(RB_STATE) == BRINGUP_STATE_HALTED && RB(RB_ZP_ADDR) == 0x42 && RB(RB_ZP_ADDR + 1) == 0,
          "zero page fault at $0042");
    // One NMI during the test (RESTORE) is no fault: the second try passes
    // and says so.
    memset(&F, 0, sizeof(F));
    F.nmi_at = 3000;
    run_good("NMI in the zero page test");
    expect_statuses("NMI in the zero page test", 0, 0);
    check(RB(RB_ZP_RETRY) == 1, "NMI in the zero page test: second try reported");
    check(strstr(screen_row(2), "PASS 2ND TRY") != NULL, "NMI in the zero page test: row '%s'", screen_row(2));
    // NMIs that keep coming do halt it: two tries, not an endless loop.
    memset(&F, 0, sizeof(F));
    F.nmi_at = 3000;
    F.nmi_every = 1500;
    machine_reset();
    check(run_tests(5000000) && RB(RB_STATE) == BRINGUP_STATE_HALTED, "NMIs all the time: halts");
}

// Each scope loop, requested in the result block before reset: the access
// it makes again and again, and the request cleared.
static void test_loops(void) {
    for (unsigned n = 1; n <= 14; n++) {
        memset(&F, 0, sizeof(F));
        machine_reset();
        ram[BRINGUP_RB_MODE] = (uint8_t)n;
        ram[BRINGUP_RB_MODE + 1] = (uint8_t)(n ^ 0xFF);
        run_cycles(200000);
        unsigned count = 0;
        switch (n) {
        case 1: count = n_dd00_7 < n_dd00_6 ? n_dd00_7 : n_dd00_6; break;
        case 2: count = n_col_r; break;
        case 3: count = n_col_w; break;
        case 4: count = n_c000_r; break;
        case 5: count = n_c000_w; break;
        case 6: count = n_e000_r; break;
        case 7: count = n_a000_r; break;
        case 8: count = n_d000_char_r; break;
        case 9: count = n_dc04_r; break;
        case 10: count = n_dd04_r; break;
        case 11: count = n_d41b_r; break;
        case 12: count = n_d012_r; break;
        case 13: count = n_motor_toggles * 1000u; break;
        case 14: count = n_gate_on && sid[0x18] == 0x0F ? 100000u : 0; break;
        }
        const unsigned want = n == 13 ? 8000u : (n == 1 ? 5000u : 20000u);
        check(count >= want, "loop %u: %u accesses in 200000 cycles", n, count);
        if (n == 11) {
            check(n_osc3_changes >= 20000 && !(sid[0x18] & 0x0F), "loop 11: the data changes (%u times), silent",
                  n_osc3_changes);
        }
        check(ram[BRINGUP_RB_MODE] == 0 && ram[BRINGUP_RB_MODE + 1] == 0, "loop %u: request cleared", n);
        check(ram[BRINGUP_RB_STATE] != BRINGUP_STATE_DONE, "loop %u: no tests run", n);
    }
    // A request with a wrong check byte runs the tests.
    memset(&F, 0, sizeof(F));
    machine_reset();
    ram[BRINGUP_RB_MODE] = 2;
    ram[BRINGUP_RB_MODE + 1] = 2;
    check(run_tests(40000000) && RB(RB_STATE) == BRINGUP_STATE_DONE, "bad request: tests run");
    // Loop 15 does not exist.
    machine_reset();
    ram[BRINGUP_RB_MODE] = 15;
    ram[BRINGUP_RB_MODE + 1] = 15 ^ 0xFF;
    check(run_tests(40000000) && RB(RB_STATE) == BRINGUP_STATE_DONE, "loop 15: tests run");
}

// The menu: fire after the tests, two steps down, fire: loop 3.
static void test_menu(void) {
    memset(&F, 0, sizeof(F));
    machine_reset();
    check(run_tests(40000000), "menu: tests done");
    run_cycles(100000);
    F.fire = true;
    run_cycles(200000);
    check(!strcmp(screen_row(0), "SCOPE LOOPS: UP, DOWN, FIRE"), "menu: title '%s'", screen_row(0));
    F.fire = false;
    run_cycles(100000);
    check(!strcmp(screen_row(2), "> 1 BANK SWITCH, $DD00"), "menu: row 2 '%s'", screen_row(2));
    for (int i = 0; i < 2; i++) {
        F.joy = 0x02;
        run_cycles(60000);
        F.joy = 0;
        run_cycles(200000);
    }
    check(screen_row(4)[0] == '>', "menu: marker on loop 3 '%s'", screen_row(4));
    F.fire = true;
    run_cycles(100000);
    const unsigned before = n_col_w;
    run_cycles(200000);
    check(n_col_w - before >= 20000, "menu: loop 3 writes colour RAM (%u)", n_col_w - before);
    check(screen_has("LOOP RUNNING, RESET TO END"), "menu: running line");
}

// ---- The passes after the first (#398) ----------------------------------------

static unsigned rb16(unsigned a) { return ram[a] | (unsigned)ram[a + 1] << 8; }
#define PASSES rb16(BRINGUP_RB_PASSES)
#define ERR_COUNT(t) ram[BRINGUP_RB_ERR_COUNT + BRINGUP_##t]
#define ERR_PASS(t) rb16(BRINGUP_RB_ERR_PASS + 2u * BRINGUP_##t)

static bool block_there(void) { return !memcmp(&ram[BRINGUP_RB_MAGIC], "BRUP", 4); }

// Until `n` passes are complete and shown: REPEATING or HOLDING is there.
static bool run_passes(unsigned n) {
    for (const uint64_t end = cycle + 12000000ull * n; cycle < end;) {
        run_cycles(1000);
        if (block_there() && PASSES >= n && (strstr(screen_row(1), "REPEATING") || strstr(screen_row(1), "HOLDING"))) return true;
    }
    return false;
}

static unsigned total_errors(void) {
    unsigned n = 0;
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) n += ram[BRINGUP_RB_ERR_COUNT + t];
    return n;
}

// The screen that the VIC-II shows now, row 2 to 20 with the results.
static bool results_shown(const char *first) {
    const unsigned at = (vic[0x18] >> 4) * 0x400u;
    return vic_bank() == 0 && !memcmp(&ram[at + 80], first, 19 * 40);
}

static void test_repeat_good(void) {
    memset(&F, 0, sizeof(F));
    const char *what = "repeat";
    run_good(what);
    char first[19 * 40];
    uint8_t block[BRINGUP_RB_RUN_SIZE];
    memcpy(first, &ram[0x0400 + 80], sizeof(first));
    check(run_passes(1), "%s: the first pass is shown", what);
    memcpy(block, &ram[BRINGUP_RB], sizeof(block));
    const uint64_t start = cycle;
    unsigned looks = 0, shown = 0, gone = 0;
    while (PASSES < 4 || !block_there()) {
        run_cycles(1000);
        looks++;
        shown += results_shown(first);
        gone += !block_there();
        if (cycle > start + 40000000) break;
    }
    run_passes(4);
    const double pass = (double)(cycle - start) / 3 / 985248.0;
    printf("  a pass takes %.1f s; the results are on the screen %u %% of the time, the block is away %.2f s\n", pass,
           100 * shown / looks, gone * 1000.0 / 3 / 985248.0);
    check(PASSES == 4, "%s: %u passes", what, PASSES);
    check(pass < 11.0, "%s: a pass takes %.1f s", what, pass);
    check(shown * 100 > looks * 75, "%s: the results are shown in %u of %u looks", what, shown, looks);
    check(!memcmp(block, &ram[BRINGUP_RB], sizeof(block)), "%s: the results of the first pass stay", what);
    check(total_errors() == 0 && rb16(BRINGUP_RB_ERR_PASSES) == 0 && rb16(BRINGUP_RB_ERR_FIRST) == 0, "%s: no errors", what);
    check(results_shown(first), "%s: the screen", what);
    check(!strcmp(screen_row(22), "PASSES 00004, WITH NEW ERRORS 00000"), "%s: row '%s'", what, screen_row(22));
    check(n_gate_on == 1 && n_voice3_loud == 0, "%s: one tone", what);
    // ~RESET: everything from the start, and no old results meanwhile.
    cpu_reset();
    run_cycles(20000);
    check(ram[BRINGUP_RB_STATE] == BRINGUP_STATE_NONE, "reset: no result yet");
    check(run_passes(1) && PASSES == 1 && RB(RB_STATE) == BRINGUP_STATE_DONE, "reset: the first pass again (%u)", PASSES);
    // The counters end at their limits.
    ram[BRINGUP_RB_PASSES] = ram[BRINGUP_RB_PASSES + 1] = 0xFF;
    ERR_COUNT(T_SID) = 0xFF;
    F.sid = SID_OPEN_00;
    const uint64_t at = cycle;
    while (!(block_there() && rb16(BRINGUP_RB_ERR_PASSES)) && cycle < at + 12000000) run_cycles(1000);
    run_cycles(300000);
    check(PASSES == 0xFFFF && ERR_COUNT(T_SID) == 0xFF && rb16(BRINGUP_RB_ERR_LAST) == 0xFFFF, "limits: %u passes, %u errors",
          PASSES, ERR_COUNT(T_SID));
    check(!strcmp(screen_row(22), "PASSES 65535, WITH NEW ERRORS 00001") && !strncmp(screen_row(17) + 33, "99 ", 3),
          "limits: '%s', '%s'", screen_row(22), screen_row(17));
}

// A fault in one pass only: counted with its pass, the first results stay.
static void test_repeat_errors(void) {
    const struct {
        const char *what;
        faults_t f;
        unsigned test, row;
        uint32_t also;  // other tests that see it
    } cases[] = {
        {"VA5 low for a pass", {.va_low = 0x2000}, BRINGUP_T_BANK, 10, BIT(VADDR)},
        {"a RAM bit on the screen's page", {.ram_lo = 0x0650, .ram_hi = 0x0650, .ram_mask = 0x10}, BRINGUP_T_RAM, 3, 0},
        {"a RAM bit in the result block", {.ram_lo = 0x02F8, .ram_hi = 0x02F8, .ram_mask = 0x10}, BRINGUP_T_RAM, 3, 0},
        {"a RAM bit under the KERNAL", {.ram_lo = 0xF650, .ram_hi = 0xF650, .ram_mask = 0x10}, BRINGUP_T_RAM, 3, 0},
        {"a colour RAM bit", {.col_addr = 0xD9A5, .col_mask = 0x04}, BRINGUP_T_COLOR, 4, 0},
        {"no SID for a pass", {.sid = SID_OPEN_NOISE}, BRINGUP_T_SID, 17, 0},
    };
    for (unsigned i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const char *what = cases[i].what;
        const unsigned t = cases[i].test;
        memset(&F, 0, sizeof(F));
        run_good(what);
        check(run_passes(2), "%s: two good passes", what);
        uint8_t block[BRINGUP_RB_RUN_SIZE];
        memcpy(block, &ram[BRINGUP_RB], sizeof(block));
        F = cases[i].f;
        check(run_passes(3), "%s: the third pass", what);
        memset(&F, 0, sizeof(F));
        check(run_passes(4) && PASSES == 4, "%s: the fourth pass", what);
        check(!memcmp(block, &ram[BRINGUP_RB], sizeof(block)), "%s: the first results stay", what);
        for (unsigned k = 0; k < BRINGUP_T_COUNT; k++) {
            const bool hit = k == t || (cases[i].also & (1u << k));
            check(ram[BRINGUP_RB_ERR_COUNT + k] == hit && rb16(BRINGUP_RB_ERR_PASS + 2 * k) == (hit ? 3 : 0),
                  "%s: %s failed %u times, first in pass %u", what, names[k], ram[BRINGUP_RB_ERR_COUNT + k],
                  rb16(BRINGUP_RB_ERR_PASS + 2 * k));
        }
        check(rb16(BRINGUP_RB_ERR_PASSES) == 1 && rb16(BRINGUP_RB_ERR_FIRST) == 3 && rb16(BRINGUP_RB_ERR_LAST) == 3,
              "%s: %u passes with errors, first %u, last %u", what, rb16(BRINGUP_RB_ERR_PASSES),
              rb16(BRINGUP_RB_ERR_FIRST), rb16(BRINGUP_RB_ERR_LAST));
        const uint8_t *const kept = &ram[BRINGUP_RB_ERR_BLOCK];
        check(kept[BRINGUP_RB_STATUS - BRINGUP_RB + t] == BRINGUP_ST_FAIL, "%s: the results of pass 3 are kept", what);
        if (t == BRINGUP_T_RAM) {
            const unsigned a = BRINGUP_RB_RAM_ADDR - BRINGUP_RB;
            check((kept[a] | kept[a + 1] << 8) == cases[i].f.ram_lo && kept[a + 2] == 0x10, "%s: address %02x%02x, bits %02x",
                  what, kept[a + 1], kept[a], kept[a + 2]);
        }
        check(!strncmp(screen_row(cases[i].row) + 18, "PASS", 4) && !strcmp(screen_row(cases[i].row) + 33, "01 0003"),
              "%s: row '%s'", what, screen_row(cases[i].row));
        check(!strcmp(screen_row(22), "PASSES 00004, WITH NEW ERRORS 00001"), "%s: row '%s'", what, screen_row(22));
    }
    // A chip that was never there is counted, but is no new error.
    memset(&F, 0, sizeof(F));
    F.cia1_missing = F.cia2_missing = true;
    F.sid = SID_OPEN_NOISE;
    machine_reset();
    check(run_passes(3), "no CIAs, no SID: three passes");
    check(ERR_COUNT(T_CIA1) == 3 && ERR_PASS(T_CIA1) == 1 && ERR_COUNT(T_SID) == 3 && ERR_COUNT(T_RAM) == 0 &&
              ERR_COUNT(T_VADDR) == 0 && ERR_COUNT(T_BANK) == 0 && rb16(BRINGUP_RB_ERR_PASSES) == 0,
          "no CIAs, no SID: %u %u %u, new errors in %u passes", ERR_COUNT(T_CIA1), ERR_COUNT(T_SID), ERR_COUNT(T_RAM),
          rb16(BRINGUP_RB_ERR_PASSES));
    // ... and VA5 is tested without CIA 2.
    F.va_low = 0x2000;
    run_passes(4);
    check(ERR_COUNT(T_VADDR) == 1 && ERR_PASS(T_VADDR) == 4 && rb16(BRINGUP_RB_ERR_FIRST) == 4, "no CIA 2: VA5 low in pass %u",
          ERR_PASS(T_VADDR));
    // The zero page test: a second try is an error now, and two failures halt.
    memset(&F, 0, sizeof(F));
    run_good("repeat, zero page");
    run_passes(1);
    while (strstr(screen_row(1), "REPEATING") && last_border != 5) run_cycles(100);
    F.nmi_at = (unsigned)cycle + 2000;
    run_passes(2);
    check(ERR_COUNT(T_ZP) == 1 && ERR_PASS(T_ZP) == 2 && STATUS(T_ZP) == BRINGUP_ST_PASS, "second try in pass 2: %u errors",
          ERR_COUNT(T_ZP));
    F.ram_lo = F.ram_hi = 0x0042;
    F.ram_mask = 0x01;
    for (const uint64_t end = cycle + 12000000; cycle < end && RB(RB_STATE) != BRINGUP_STATE_HALTED;) run_cycles(1000);
    check(RB(RB_STATE) == BRINGUP_STATE_HALTED && PASSES == 2 && RB(RB_ZP_ADDR) == 0x42 && RB(RB_ZP_BITS) == 1,
          "zero page bad in pass 3: state %u, %u passes, $%02x", RB(RB_STATE), PASSES, RB(RB_ZP_ADDR));
}

// The picture stands still while the sense line is low or RB_HOLD is set.
static void test_hold(void) {
    for (unsigned way = 0; way < 2; way++) {
        const char *what = way ? "RB_HOLD" : "sense line low";
        memset(&F, 0, sizeof(F));
        F.cia1_missing = F.cia2_missing = true;
        machine_reset();
        F.sense_low = way == 0;
        if (way) {
            run_cycles(300000);
            RB(RB_HOLD) = 1;  // during the first pass
        }
        check(run_passes(1), "%s: first pass", what);
        const unsigned border = n_border_writes;
        run_cycles(20000000);
        check(PASSES == 1 && n_border_writes == border && !strncmp(screen_row(1), "HOLDING", 7), "%s: %u passes, row '%s'", what,
              PASSES, screen_row(1));
        F.sense_low = false;
        RB(RB_HOLD) = 0;
        check(run_passes(2) && PASSES == 2, "%s ends: %u passes", what, PASSES);
    }
    // Fire opens the menu between later passes, too.
    memset(&F, 0, sizeof(F));
    run_good("menu");
    run_passes(2);
    F.fire = true;
    run_cycles(200000);
    check(!strcmp(screen_row(0), "SCOPE LOOPS: UP, DOWN, FIRE") && PASSES == 2, "menu after pass 2: '%s'", screen_row(0));
}

int main(void) {
    test_good(false);
    test_good(true);
    test_faults();
    test_vic_lines();
    test_sid();
    test_zero_page();
    test_loops();
    test_menu();
    test_repeat_good();
    test_repeat_errors();
    test_hold();
    printf("bring-up ROM: %d checks, %d failures\n", checks, failures);
    return failures ? 1 : 0;
}
