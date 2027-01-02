// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The scenarios of the system simulation (#306): the whole computer from
// power-on, good and with one fault at a time. README.md explains them.
//
//   system [-v] [-d] [-f] [-j jobs] [-p folder] [name...]
//
// Without names, all scenarios run, each in a process of its own (the
// firmware can start only once). -p writes the last picture of each as
// <name>.ppm. A name may end in * to select all that start with it. -d runs
// only the first one, in this process, for a debugger or profiler. A fault_
// scenario ends when all that should catch the fault have; with -f it runs
// on to the end of the ROM, and so shows everything that sees the fault.

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/wait.h>
#include <unistd.h>

#include <string>
#include <vector>

#include "bringup.h"
#include "c64build.h"
#include "c64link.h"
#include "images.h"
#include "machine.h"
#include "scenarios.h"

static int checks, failures;
bool verbose;
static bool full_faults;
static const char *picture_folder;

void check(bool ok, const char *fmt, ...) {
    checks++;
    if (!ok) {
        failures++;
        va_list ap;
        va_start(ap, fmt);
        printf("  FAIL: ");
        vprintf(fmt, ap);
        printf("\n");
        va_end(ap);
    }
}

void save_picture(const Machine &m, const char *name) {
    if (picture_folder) {
        m.vic.save_ppm((std::string(picture_folder) + "/" + name + ".ppm").c_str());
    }
}

// ---- The bring-up ROM ------------------------------------------------------------

static const char *const test_names[] = {"ZP", "RAM", "COLOR", "KERNAL", "CHAR", "BASIC", "VIC", "RASTER", "BANK",
                                         "CIA1", "CIA2", "IRQ", "NMI", "TOD1", "TOD2", "SID", "PORTS", "CASS", "VADDR"};
static_assert(sizeof(test_names) / sizeof(test_names[0]) == BRINGUP_T_COUNT, "test names");
#define BIT(t) (1u << BRINGUP_T_##t)

static unsigned rb16(const Machine &m, unsigned a) { return m.ram((uint16_t)a) | m.ram((uint16_t)(a + 1)) << 8; }

// Until the result block says done or halted.
static bool run_bringup(Machine &m, uint64_t max_cycles, uint64_t max_bad = UINT64_MAX) {
    const uint64_t end = m.cycles + max_cycles;
    while (m.cycles < end && m.sv.state == SV_RUNNING && m.sb.bad() < max_bad) {
        m.run_cycles(5000);
        const uint8_t s = m.ram(BRINGUP_RB_STATE);
        if (m.ram(BRINGUP_RB_MAGIC) == 'B' && m.ram(BRINGUP_RB_MAGIC + 1) == 'R' && m.ram(BRINGUP_RB_MAGIC + 2) == 'U' &&
            m.ram(BRINGUP_RB_MAGIC + 3) == 'P' && (s == BRINGUP_STATE_DONE || s == BRINGUP_STATE_HALTED)) {
            m.run_cycles(m.cfg.ntsc ? 2 * 263 * 65 : 2 * 312 * 63);  // two more frames, for the picture
            return true;
        }
    }
    return false;
}

static std::string failed_tests(const Machine &m) {
    std::string s;
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) {
        const uint8_t v = m.ram((uint16_t)(BRINGUP_RB_STATUS + t));
        const bool plain = t == BRINGUP_T_BASIC || t == BRINGUP_T_CASS;
        if (v != (plain ? BRINGUP_ST_NONE : BRINGUP_ST_PASS)) {
            s += s.empty() ? "" : " ";
            s += test_names[t];
            s += v == BRINGUP_ST_FAIL ? "" : v == BRINGUP_ST_SKIP ? "(skipped)" : "(not run)";
        }
    }
    return s;
}

void print_coverage(const Machine &m) {
    printf("  6510 reads:");
    for (int i = 0; i < (int)From::COUNT; i++) {
        if (m.sb.reads_from[i]) {
            printf(" %s %llu", from_name((From)i), (unsigned long long)m.sb.reads_from[i]);
        }
    }
    printf("; writes %llu\n  VIC-II fetches:", (unsigned long long)m.sb.cpu_writes);
    for (int b = 0; b < 4; b++) {
        for (int i = 0; i < (int)From::COUNT; i++) {
            if (m.sb.fetches_from[b][i]) {
                printf(" bank %d %s %llu", b, from_name((From)i), (unsigned long long)m.sb.fetches_from[b][i]);
            }
        }
    }
    printf("; colours %llu\n", (unsigned long long)m.sb.colours);
    if (m.sb.stale_fetches) {
        printf("  known fault #313: %llu fetches gave the value from before the 6510's write in the same cycle\n",
               (unsigned long long)m.sb.stale_fetches);
    }
}

void check_scoreboard(const Machine &m) {
    check(m.sb.bad() == 0, "scoreboard: %llu wrong reads, %llu wrong VIC-II fetches, %llu wrong colours, %llu times two drivers\n%s",
          (unsigned long long)m.sb.bad_reads, (unsigned long long)m.sb.bad_fetches, (unsigned long long)m.sb.bad_colours,
          (unsigned long long)m.sb.contention, m.sb.first.c_str());
    std::string what;
    const unsigned n = m.compare_memory(&what);
    check(n == 0, "%u bytes of U1401's memory are not what the 6510 wrote\n%s", n, what.c_str());
}

static bool colour_bars(const Machine &m) {
    bool bars = true;
    for (unsigned i = 0; i < 32; i++) {
        bars = bars && m.vic.colours[21 * 40 + 4 + i] == i / 2;
    }
    return bars;
}

static void bringup_good(const char *name, Config c) {
    Machine m(c);
    m.print_log = verbose;
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    check(run_bringup(m, 12000000, 100), "the ROM finishes (state %u)", m.ram(BRINGUP_RB_STATE));
    printf("  released ~RESET, then %.2f s of C64 time, %llu cycles\n", (double)m.cpu_cycles / 985249.0,
           (unsigned long long)m.cpu_cycles);
    print_coverage(m);
    check(m.ram(BRINGUP_RB_STATE) == BRINGUP_STATE_DONE, "state done");
    const std::string failed = failed_tests(m);
    check(failed.empty(), "the ROM reports: %s", failed.c_str());
    check(rb16(m, BRINGUP_RB_LINES) == (c.ntsc ? 263u : 312u), "%u lines", rb16(m, BRINGUP_RB_LINES));
    check(rb16(m, BRINGUP_RB_KSUM) == BRINGUP_KERNAL_SUM && rb16(m, BRINGUP_RB_CSUM) == BRINGUP_CHAR_SUM, "ROM sums");
    for (unsigned b = 0; b < 4; b++) {
        check(m.ram((uint16_t)(BRINGUP_RB_BANKS + b)) == (1u << b), "bank %u: %02x", b, m.ram((uint16_t)(BRINGUP_RB_BANKS + b)));
    }
    check(m.ram(BRINGUP_RB_OSC3) == 32 && m.ram(BRINGUP_RB_ENV3_OFF) == 0 && m.ram(BRINGUP_RB_ENV3) == 0xFF, "SID: %02x %02x %02x",
          m.ram(BRINGUP_RB_OSC3), m.ram(BRINGUP_RB_ENV3_OFF), m.ram(BRINGUP_RB_ENV3));
    // The picture, from the pixels.
    const auto row = [&](unsigned r) { return m.vic.row_from_pixels(r, bringup_char); };
    if (verbose) {
        for (unsigned r = 0; r < 25; r++) {
            printf("  |%s\n", row(r).c_str());
        }
    }
    check(row(0) == "COMPACT 64 BRING-UP ROM 1", "title in the picture: '%s'", row(0).c_str());
    check(row(3).substr(0, 3) == "RAM" && row(3).substr(18, 4) == "PASS", "RAM row in the picture: '%s'", row(3).c_str());
    check(row(9).find(c.ntsc ? "263 NTSC" : "312 PAL") != std::string::npos, "raster row in the picture: '%s'", row(9).c_str());
    check(row(10).find("1248") != std::string::npos, "bank row in the picture: '%s'", row(10).c_str());
    check(m.vic.colours[3 * 40 + 18] == 5, "PASS in green (%u)", m.vic.colours[3 * 40 + 18]);
    check(colour_bars(m), "the 16 colour bars");
    check_scoreboard(m);
    save_picture(m, name);
}

// The passes after the first (#398): the second one starts well, then VA5 is
// low at U1401 until its end. The error is counted with its pass, the results
// of the first pass stay, and the sense line of the cassette port stops the
// repetition.
static void bringup_repeat() {
    Machine m{Config()};
    m.print_log = verbose;
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    check(run_bringup(m, 12000000, 100) && failed_tests(m).empty(), "the first pass: %s", failed_tests(m).c_str());
    check(rb16(m, BRINGUP_RB_PASSES) == 1, "%u passes", rb16(m, BRINGUP_RB_PASSES));
    const uint64_t start = m.cycles;
    // Until the second pass is behind its RAM test, and has moved the screen
    // and the result block away and back.
    const auto border = [&] { return m.vic.peek(0x20) & 0xF; };
    while (border() != 3 && m.cycles < start + 12000000) {
        m.run_cycles(100);
    }
    check(m.ram(BRINGUP_RB_MAGIC) == 'B' && rb16(m, BRINGUP_RB_PASSES) == 1 && failed_tests(m).empty(), "the result block after the RAM test");
    check_scoreboard(m);
    m.cfg.f.va_u1401.low = 1u << 5;
    while (rb16(m, BRINGUP_RB_PASSES) == 1 && m.cycles < start + 12000000) {
        m.run_cycles(1000);
    }
    m.cfg.f.va_u1401.low = 0;
    printf("  the second pass took %.1f s\n", (double)(m.cycles - start) / 985249.0);
    m.sense_low = true;
    m.run_cycles(2000000);  // longer than the picture stands between two passes
    check(rb16(m, BRINGUP_RB_PASSES) == 2, "%u passes", rb16(m, BRINGUP_RB_PASSES));
    check(failed_tests(m).empty(), "the results of the first pass: %s", failed_tests(m).c_str());
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) {
        const bool hit = BIT(BANK) & (1u << t) || BIT(VADDR) & (1u << t);
        const unsigned n = m.ram((uint16_t)(BRINGUP_RB_ERR_COUNT + t)), pass = rb16(m, BRINGUP_RB_ERR_PASS + 2 * t);
        check(n == hit && pass == (hit ? 2 : 0), "%s: %u errors, first in pass %u", test_names[t], n, pass);
    }
    check(rb16(m, BRINGUP_RB_ERR_PASSES) == 1 && rb16(m, BRINGUP_RB_ERR_FIRST) == 2, "%u passes with errors, first %u",
          rb16(m, BRINGUP_RB_ERR_PASSES), rb16(m, BRINGUP_RB_ERR_FIRST));
    const auto row = [&](unsigned r) { return m.vic.row_from_pixels(r, bringup_char); };
    if (verbose) {
        for (unsigned r = 0; r < 25; r++) {
            printf("  |%s\n", row(r).c_str());
        }
    }
    check(row(1).substr(0, 7) == "HOLDING", "row 1 in the picture: '%s'", row(1).c_str());
    check(row(10).substr(18, 4) == "PASS" && row(10).substr(33) == "01 0002", "bank row in the picture: '%s'", row(10).c_str());
    check(row(22) == "PASSES 00002, WITH NEW ERRORS 00001", "row 22 in the picture: '%s'", row(22).c_str());
    save_picture(m, "bringup_repeat");
}

// ---- The memory map ----------------------------------------------------------------

// The documented map for $01 = $30 to $37 at $8000, $A000, $D000 and $E000:
// r RAM, l ROML, h ROMH, b BASIC, k KERNAL, c character ROM, i I/O.
struct MapMode {
    const char *name;
    bool game, exrom;
    const char *area[8];
};
static const MapMode modes[] = {
    {"no cartridge", true, true, {"rrrr", "rrcr", "rrck", "rbck", "rrrr", "rrir", "rrik", "rbik"}},
    {"8K cartridge", true, false, {"rrrr", "rrcr", "rrck", "lbck", "rrrr", "rrir", "rrik", "lbik"}},
    {"16K cartridge", false, false, {"rrrr", "rrrr", "rhck", "lhck", "rrrr", "rrir", "rhik", "lhik"}},
};

static void run_map(Machine &m) {
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    const uint64_t end = m.cycles + 4000000;
    while (m.cycles < end && m.ram(0x0FFF) != 0xA5) {
        m.run_cycles(2000);
    }
    check(m.ram(0x0FFF) == 0xA5, "the program finishes");
    print_coverage(m);
    check_scoreboard(m);
}

static uint8_t map_ram_byte(const Machine &m, uint16_t a) { return m.ram(a); }

static void map_mode(const MapMode &mode, Config c) {
    c.u1401 = &fw_u1401_map;
    c.game = mode.game;
    c.exrom = mode.exrom;
    c.roml = image_roml;
    c.romh = image_romh;
    Machine m(c);
    m.print_log = verbose;
    run_map(m);
    const uint8_t *const rom = fw_u1401_map.rom;
    for (unsigned cfg = 0; cfg < 8; cfg++) {
        const uint16_t res = (uint16_t)(0x4000 + 32 * cfg);
        for (unsigned page = 0; page < 16; page++) {
            const uint16_t a = (uint16_t)(page * 0x1000 + 0x123);
            const char *const area = mode.area[cfg];
            const char k = page == 8 || page == 9 ? area[0] : page == 10 || page == 11 ? area[1] : page == 13 ? area[2] : page >= 14 ? area[3] : 'r';
            uint8_t want = 0;
            switch (k) {
            case 'r': want = map_ram_byte(m, a); break;
            case 'l': want = image_roml[a & 0x1FFF]; break;
            case 'h': want = image_romh[a & 0x1FFF]; break;
            case 'b': want = rom[a & 0x1FFF]; break;
            case 'k': want = rom[0x2000 + (a & 0x1FFF)]; break;
            case 'c': want = rom[0x4000 + (a & 0xFFF)]; break;
            case 'i': want = 0xF0; break;  // $D123 is $D023, a colour register: 0
            }
            if (page == 0) {
                continue;  // $0123 is in the stack page, not filled
            }
            const uint8_t got = m.ram((uint16_t)(res + page));
            check(got == want, "%s, $01 = $%02x: $%04x reads %02x, expected %02x (%c)", mode.name, 0x30 + cfg, a, got, want, k);
            if (k != 'r' && k != 'i') {
                check(map_ram_byte(m, a) != want, "$%04x: the test cannot tell RAM from %c", a, k);
            }
        }
        if (mode.area[cfg][2] == 'i') {
            const uint8_t got = m.ram((uint16_t)(res + 16)) & 0x0F;
            check(got == ((0x23 ^ 1) & 0xF), "%s, $01 = $%02x: colour RAM $D923 reads %x", mode.name, 0x30 + cfg, got);
        }
    }
    for (unsigned b = 0; b < 4; b++) {
        check(m.sb.fetches_from[b][(int)From::RAM] > 1000, "bank %u: the VIC-II read RAM", b);
        check((m.sb.fetches_from[b][(int)From::CHAR] > 1000) == !(b & 1), "bank %u: character ROM only in banks 0 and 2", b);
    }
}

static void map_ultimax(Config c) {
    c.u1401 = &fw_u1401_map;
    c.game = false;
    c.exrom = true;
    c.roml = image_roml;
    c.romh = image_ultimax;
    Machine m(c);
    m.print_log = verbose;
    run_map(m);
    for (const unsigned page : {8u, 9u, 14u, 15u}) {
        const uint16_t a = (uint16_t)(page * 0x1000 + 0x123);
        const uint8_t want = (page < 10 ? image_roml : image_ultimax)[a & 0x1FFF];
        check(m.ram((uint16_t)(0x0800 + page)) == want, "Ultimax: $%04x reads %02x, expected %02x", a, m.ram((uint16_t)(0x0800 + page)), want);
    }
    check((m.ram(0x0810) & 0x0F) == ((0x23 ^ 1) & 0xF), "Ultimax: colour RAM");
    // Nothing answers in the holes: no chip may drive, and the scoreboard
    // checked that. And the writes there did not reach U1401.
    for (const unsigned page : {1u, 7u, 10u, 11u, 12u}) {
        check(m.ram((uint16_t)(page * 0x1000 + 0x123)) == 0, "Ultimax: $%x123 stayed 0", page);
    }
    check(m.sb.reads_from[(int)From::OPEN] >= 10, "Ultimax: the program read the holes");
    for (unsigned b = 0; b < 4; b++) {
        check(m.sb.fetches_from[b][(int)From::ROMH] > 1000, "Ultimax: the VIC-II read characters from ROMH in bank %u", b);
        check(m.sb.fetches_from[b][(int)From::CHAR] == 0, "Ultimax: no character ROM in bank %u", b);
    }
}

// U1401 with BUS_BANK_SOURCE=1 takes two reads in a row of $FFFC and $FFFD for
// a reset. Other reads of them must not change the bank (programs/vector.s).
static void bank_vector(bool clean) {
    static const uint8_t sums[] = {0x18, 0xAD, 0xFC, 0xFF, 0x6D, 0xFD, 0xFF, 0x8D, 0x80, 0x0C, 0x60};
    static uint8_t cartridge[0x2000];
    memcpy(cartridge, sums, sizeof(sums));
    Config c;
    c.u1401 = &fw_u1401_vector;
    c.kernal_clean = clean;
    c.exrom = false;
    c.roml = cartridge;
    Machine m(c);
    m.print_log = verbose;
    run_map(m);
    check(m.sb.fetches_from[2][(int)From::RAM] > 1000, "the VIC-II read bank 2");
    m.button = true;
    m.run_ms(100);
    m.button = false;
    for (const uint64_t end = m.cycles + 2000000; m.cycles < end && m.ram(0x0FFF) != 0x5A;) {
        m.run_cycles(2000);
    }
    check(m.ram(0x0FFF) == 0x5A, "the program runs again after the reset");
    check(m.sb.fetches_from[3][(int)From::RAM] > 1000, "the VIC-II read bank 3");
    check_scoreboard(m);
}

// ~VA14 stuck high at U301 puts the character ROM into banks 1 and 3 too. The
// memory map program looks for that; the bring-up ROM only does since #317.
static void fault_va14() {
    Config c;
    c.u1401 = &fw_u1401_map;
    c.f.va14_high_u301 = true;
    Machine m(c);
    m.print_log = verbose;
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    for (const uint64_t end = m.cycles + 4000000; m.cycles < end && m.ram(0x0FFF) != 0xA5 && !m.sb.bad_fetches;) {
        m.run_cycles(2000);
    }
    printf("  scoreboard: %llu wrong VIC-II fetches\n", (unsigned long long)m.sb.bad_fetches);
    check(m.sb.bad_fetches > 0, "the scoreboard does not see: ~VA14 stuck high at U301");
}

// ---- LOAD over the serial bus ------------------------------------------------------

// The program on image_loaded, however it came: every byte in RAM, and it ran.
static void check_loaded(const Machine &m) {
    bool same = true;
    for (size_t i = 2; i < sizeof(image_loaded); i++) {
        same = same && m.ram((uint16_t)(0xC000 + i - 2)) == image_loaded[i];
    }
    check(same, "the program is whole in RAM");
    check(m.ram(0x0344) == 0x5A, "the program ran and found itself whole (%02x)", m.ram(0x0344));
    const std::string row = m.vic.row_from_pixels(0, bringup_char);
    check(row == "LOADED AND RUNNING", "its text in the picture: '%s'", row.c_str());
}

static void serial_load(Config c, bool good) {
    c.u1401 = &fw_u1401_serial;
    c.drive = &fw_drive;
    Machine m(c);
    m.print_log = verbose;
    fw_drive.insert(image_d64);
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    const uint64_t end = m.cycles + (good ? 6000000 : 1000000);
    while (m.cycles < end && !m.ram(0x0344) && (!m.ram(0x0340) || m.ram(0x0340) == 0xA5)) {
        m.run_cycles(2000);
    }
    const double s = (double)m.cpu_cycles / 985249.0;
    m.run_cycles(40000);
    if (c.write_end_clocks >= 0) {
        printf("  %d clocks: %u writes had lost their byte on D\n", c.write_end_clocks, m.write_end_wrong);
    }
    char message[33] = "";
    for (unsigned i = 0; i < 32; i++) {
        message[i] = (char)m.ram((uint16_t)(0x0350 + i));
    }
    printf("  result %02x after %.2f s, drive status '%.30s'\n", m.ram(0x0340), s, message);
    if (verbose) {
        printf("  D011 %02x D016 %02x D018 %02x, bank %u, $0400:", m.vic.reg[0x11], m.vic.reg[0x16], m.vic.reg[0x18], m.vic_bank());
        for (unsigned i = 0; i < 20; i++) {
            printf(" %02x/%x", m.ram((uint16_t)(0x0400 + i)), m.color((uint16_t)i));
        }
        printf("\n");
    }
    if (!good) {
        check(m.ram(0x0344) != 0x5A, "the load works in spite of the fault");
        return;
    }
    check(m.ram(0x0340) == 0xA5, "the load ends well");
    check(rb16(m, 0x0342) == 0xC000 + sizeof(image_loaded) - 2, "end address %04x", rb16(m, 0x0342));
    check(!strncmp(message, "00, OK,00,00", 12), "the drive's status");
    check(fw_drive.errors() == 0, "the drive counts %u errors", fw_drive.errors());
    check_loaded(m);
    check_scoreboard(m);
    save_picture(m, "serial_load");
}

// ---- Start-up -----------------------------------------------------------------------

static void startup_order() {
    Config c;
    Machine m(c);
    m.print_log = verbose;
    // Step by step: which chip gets what, when.
    uint64_t t_power = 0, t_run = 0, t_clock = 0, t_pla = 0, t_reset = 0;
    bool driven_early = false;
    while (m.now_ms() < 3000 && m.sv.state != SV_RUNNING && m.sv.state != SV_FAULT) {
        m.run_ms(1);
        const auto mark = [&](uint64_t &t, bool on) {
            if (on && !t) {
                t = m.now_ms();
            }
        };
        mark(t_power, m.sv.out[SV_OUT_POWER_ON]);
        mark(t_run, m.sv.out[SV_OUT_RUN_U1401]);
        mark(t_clock, m.cycles > 0);
        mark(t_pla, m.sv.out[SV_OUT_PLA_ENABLE]);
        mark(t_reset, m.sv.state == SV_RELEASE_CHECK || m.sv.state == SV_RUNNING);
        // U1401 does not drive D before ~CAS has run for 50 of its windows of
        // 1 ms. The first of them may have begun before the clocks did.
        const uint64_t drivers = m.cfg.u1401->chip->f_mask[rp::F_PIO0] & 0xFF;
        if (drivers && (!t_clock || m.now_ms() < t_clock + 49)) {
            driven_early = true;
        }
    }
    printf("  ms: POWER_ON %llu, RUN %llu, clocks %llu, PLA_ENABLE %llu, ~RESET released %llu\n", (unsigned long long)t_power,
           (unsigned long long)t_run, (unsigned long long)t_clock, (unsigned long long)t_pla, (unsigned long long)t_reset);
    check(t_power && t_power < t_run && t_run <= t_clock && t_clock < t_pla && t_pla < t_reset, "the order of the start-up");
    check(!driven_early, "U1401's data pins stay inputs until ~CAS has run for 50 ms");
    check((m.cfg.u1401->chip->f_mask[rp::F_PIO0] & 0xFF) == 0xFF, "U1401 drives D when the 6510 starts");
    m.run_ms(20);
    check(m.cpu_cycles > 10000 && m.sb.bad() == 0, "the 6510 runs from its first cycle on\n%s", m.sb.first.c_str());
}

static void startup_no_loader() {
    Config c;
    c.u301_loader = false;  // sv_hw_u301_load() as in hw.cpp now
    Machine m(c);
    m.print_log = verbose;
    m.boot();
    m.run_ms(100);
    check(m.sv.state == SV_HELD, "state %s, expected held", sv_state_name(m.sv.state));
    check(m.cpu_cycles == 0, "the 6510 does not run");
}

static void startup_soft_reset() {
    Config c;
    Machine m(c);
    m.print_log = verbose;
    check(m.boot(), "start-up");
    m.run_ms(300);
    const uint64_t before = m.cpu_cycles;
    m.button = true;
    m.run_ms(100);
    m.button = false;
    check(m.sv.state == SV_SOFT_RESET, "the button makes a soft reset (state %s)", sv_state_name(m.sv.state));
    m.run_ms(600);
    check(m.sv.state == SV_RUNNING && m.cpu_cycles < before, "the 6510 starts again");
    check(m.ram(0x0300) || m.ram(0x0301), "RAM keeps its contents");
    check(m.sb.bad() == 0, "scoreboard\n%s", m.sb.first.c_str());
}

// Something outside holds ~RESET when the supervisor lets go of it (#368): the
// computer stays on and in reset, and starts when the line goes high.
static void startup_reset_held() {
    Config c;
    Machine m(c);
    m.print_log = verbose;
    const auto held = [&](const char *when) {
        const uint64_t cycles = m.cycles, cpu = m.cpu_cycles;
        m.run_ms(500);
        check(sv_reset_held(&m.sv) && m.sv.error == SV_ERR_RESET_STUCK, "%s: state %s, error %d", when,
              sv_state_name(m.sv.state), m.sv.error);
        check(m.sv.out[SV_OUT_POWER_ON] && m.cycles > cycles + 480000 && m.cpu_cycles == cpu, "%s: rails and clocks on, the 6510 in reset",
              when);
    };
    const auto let_go = [&](const char *when) {
        m.ext_reset = false;
        m.run_ms(300);
        check(m.sv.state == SV_RUNNING && m.sv.error == SV_ERR_NONE && m.cpu_cycles > 250000, "%s: the 6510 runs (%s)",
              when, sv_state_name(m.sv.state));
        check(m.sb.bad() == 0, "%s: scoreboard\n%s", when, m.sb.first.c_str());
    };
    m.ext_reset = true;
    m.run_ms(1500);
    held("start-up");
    let_go("start-up");
    // A soft reset, with the line held for longer than its 500 ms.
    m.ext_reset = true;
    m.button = true;
    m.run_ms(100);
    m.button = false;
    m.run_ms(600);
    held("soft reset");
    let_go("soft reset");
}

// ---- The I2C link ---------------------------------------------------------------------

// The link of all three controllers (#229), while the 6510 and the VIC-II use
// their buses: who they are, and a register written and read back.
static void link_all(bool sda_open, bool ntsc) {
    Config c;
    c.ntsc = ntsc;
    c.cias = CiaKind::FIRMWARE;
    Machine m(c);
    m.print_log = verbose;
    check(m.boot(), "start-up: state %s, error %d", sv_state_name(m.sv.state), m.sv.error);
    // The supervisor told both CIA controllers the video standard (#293).
    for (uint8_t addr = LINK_ADDR_U1501; addr <= LINK_ADDR_U1601; addr++) {
        const uint8_t reg = LINK_REG_SETTINGS;
        uint8_t v = 0xFF;
        check(m.i2c(addr, &reg, 1, &v, 1) == 0 && v == (ntsc ? LINK_SETTINGS_NTSC : 0), "SETTINGS of 0x%02x: 0x%02x", addr, v);
    }
    // The build IDs (#358): in the log of the start-up, and in the registers
    // while the C64 runs. build_id.py gave the supervisor the same sources.
    check(m.log.find("other sources") == std::string::npos, "build IDs: %s", m.log.c_str());
    for (uint8_t u = 0; u < 3; u++) {
        const uint32_t want = u == 0 ? C64BUILD_U1401_SOURCES : C64BUILD_CIA_SOURCES;
        uint32_t id[2] = {};
        for (unsigned w = 0; w < 2; w++) {
            const uint8_t reg = w ? LINK_REG_OPTIONS : LINK_REG_SOURCES;
            uint8_t r[4] = {};
            check(m.i2c((uint8_t)(LINK_ADDR_U1401 + u), &reg, 1, r, 4) == 0, "the build ID of controller %u", u);
            id[w] = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
        }
        char text[32];
        snprintf(text, sizeof(text), "build=%08x-%08x", id[0], id[1]);
        printf("  controller %u: %s\n", u, text);
        check(want && id[0] == want && id[1] && m.log.find(text) != std::string::npos, "%s, sources %08x expected, log: %s",
              text, want, m.log.c_str());
    }
    // What they were built for (#386).
    for (const char *unit : {"u1401", "cia1", "cia2"}) {
        const size_t at = m.log.find(std::string("controllers: ") + unit + " firmware=");
        check(at != std::string::npos && m.log.substr(at, m.log.find('\n', at) - at).find("target=board,300MHz") !=
              std::string::npos, "%s: target=board,300MHz expected, log: %s", unit, m.log.c_str());
    }
    m.cfg.f.sda_open_u1401 = sda_open;
    unsigned good[3] = {}, tries = 60;
    const uint64_t before = m.cpu_cycles;
    for (unsigned i = 0; i < tries; i++) {
        for (unsigned u = 0; u < 3; u++) {
            const uint8_t addr = (uint8_t)(LINK_ADDR_U1401 + u), reg = LINK_REG_ID, scratch = LINK_REG_SCRATCH;
            const uint8_t set[2] = {scratch, (uint8_t)(37 * i + u + 1)};
            uint8_t id[5] = {}, back = 0;
            good[u] += m.i2c(addr, &reg, 1, id, sizeof(id)) == 0 && id[0] == LINK_ID && id[1] == LINK_UNIT_U1401 + u &&
                       id[4] == LINK_PROTOCOL && m.i2c(addr, set, 2, nullptr, 0) == 0 &&
                       m.i2c(addr, &scratch, 1, &back, 1) == 0 && back == set[1];
        }
    }
    printf("  %u rounds in %.0f ms; right: U1401 %u, U1501 %u, U1601 %u\n", tries, (double)(m.cpu_cycles - before) / (ntsc ? 1022.727 : 985.249),
           good[0], good[1], good[2]);
    check(good[0] == (sda_open ? 0 : tries), "U1401 answered %u of %u", good[0], tries);
    check(good[1] == tries && good[2] == tries, "the CIA controllers answered %u and %u of %u", good[1], good[2], tries);
    check(m.cpu_cycles > before + 10000, "the 6510 runs meanwhile");
    check_scoreboard(m);
}

// ---- Faults ---------------------------------------------------------------------------

struct FaultCase {
    const char *name;
    const char *what;
    void (*set)(Config &);
    // What has to catch it: tests of the ROM (bits), or 0 where the ROM can
    // not or need not see it; the scoreboard; the start-up.
    uint32_t rom;
    bool scoreboard;
    bool bars = false;  // the colour bars on the screen show it
};
#define SET(field) [](Config &c) { c.f.field = true; }
#define LINES(field, n) [](Config &c) { c.f.field = 1u << (n); }
static const FaultCase faults[] = {
    {"bank_swap", "~VA14 and ~VA15 crossed at CIA 2", SET(bank_swap), BIT(BANK), true},
    {"bank_swap_u1401", "~VA14 and ~VA15 crossed at U1401", SET(bank_swap_u1401), BIT(BANK), true},
    {"va45_swap_u1401", "VA4 and VA5 (A12, A13) crossed at U1401", SET(va45_swap_u1401), BIT(BANK) | BIT(VADDR), true},
    {"va45_swap_u301", "VA4 and VA5 (A12, A13) crossed at U301", SET(va45_swap_u301), BIT(BANK), true},
    {"a1213_swap_u1401", "A12 and A13 crossed at U1401", SET(a1213_swap_u1401), 0, true},
    {"va4_low_u1401", "VA4 (A12) stuck low at U1401", LINES(va_u1401.low, 4), BIT(BANK) | BIT(VADDR), true},
    {"va4_high_u1401", "VA4 (A12) stuck high at U1401", LINES(va_u1401.high, 4), BIT(BANK) | BIT(VADDR), true},
    {"va5_low_u1401", "VA5 (A13) stuck low at U1401", LINES(va_u1401.low, 5), BIT(BANK) | BIT(VADDR), true},
    {"va5_high_u1401", "VA5 (A13) stuck high at U1401", LINES(va_u1401.high, 5), BIT(BANK) | BIT(VADDR), true},
    {"va14_high_u1401", "~VA14 stuck high at U1401", LINES(bank_u1401.high, 0), BIT(BANK), true},
    {"va15_high_u1401", "~VA15 stuck high at U1401", LINES(bank_u1401.high, 1), BIT(BANK), true},
    {"a6_low_fetch", "A6 from U508 stuck low in the VIC-II's fetches", LINES(fetch_a.low, 6), BIT(VADDR), true},
    {"a11_high_fetch", "A11 from the VIC-II stuck high in its fetches", LINES(fetch_a.high, 11), BIT(VADDR), true},
    // The registers read back what was written, so only the fetches show it;
    // the scoreboard looks at the bus, not at the VIC-II's pins.
    {"d01_swap_vic", "D0 and D1 crossed at the VIC-II", [](Config &c) { c.f.vic_d.swap = 3; }, BIT(VADDR), false},
    {"colord0_low", "COLORD0 stuck low at the VIC-II", LINES(colord.low, 0), 0, true, true},
    {"colord3_high", "COLORD3 stuck high at the VIC-II", LINES(colord.high, 3), 0, true, true},
    {"d01_swap_u1401", "D0 and D1 crossed at U1401", SET(d01_swap_u1401), 0, true},
    {"casram_inverted", "~CASRAM active high at U1401", SET(casram_inverted), 0, true},
    {"roms_swapped", "~BASIC and ~KERNAL crossed at U1401", SET(roms_swapped), 0, true},
    {"charom_open", "~CHAROM not connected at U1401", SET(charom_open), BIT(CHAR), true},
    {"grw_open", "GR/~W not connected at U1401", SET(grw_open), BIT(COLOR), true},
    {"rw_open_u1401", "R/~W not connected at U1401", SET(rw_open_u1401), 0, true},
    {"aec_u1401_low", "AEC stuck low at U1401", SET(aec_u1401_low), 0, true},
    {"colord_reversed", "COLORD0 to COLORD3 reversed at the VIC-II", SET(colord_reversed), 0, true, true},
    {"cas_open_u1401", "~CAS does not reach U1401", SET(cas_open_u1401), 0, true},
    {"phi2_open_u1401", "PHI2 does not reach U1401", SET(phi2_open_u1401), 0, true},
    {"aec_inverted_u301", "AEC inverted at U301", SET(aec_inverted_u301), 0, true},
    {"ba_high", "BA stuck high: no RDY", SET(ba_high), 0, true},
    {"cia_cs_inverted", "~CIA1 active high at CIA 1", SET(cia_cs_inverted), 0, true},
    {"cias_swapped", "~CIA1 and ~CIA2 crossed", SET(cias_swapped), BIT(BANK), true},
    {"no_cia1", "CIA 1 missing", SET(no_cia1), BIT(CIA1) | BIT(IRQ) | BIT(TOD1), true},
    {"no_cia2", "CIA 2 missing", SET(no_cia2), BIT(CIA2) | BIT(NMI) | BIT(TOD2) | BIT(BANK), true},
    {"no_sid", "SID missing", SET(no_sid), BIT(SID), false},
    {"no_sid_noise", "SID missing, and its reads give another byte each time",
     [](Config &c) { c.f.no_sid = c.f.open_noise = true; }, BIT(SID), false},
    {"irq_nmi_swapped", "~IRQ and ~NMI crossed at the CIAs", SET(irq_nmi_swapped), BIT(IRQ) | BIT(NMI), false},
    {"reset_high_cias", "the CIAs held in reset", SET(reset_high_cias), BIT(CIA1) | BIT(CIA2), true},
    {"pla_enable_low", "PLA_ENABLE does not reach U301", SET(pla_enable_low), 0, true},
    {"aec_early", "AEC falls long before PHI2 (with the CIAs' firmware)", [](Config &c) {
         c.f.aec_early = true;
         c.cias = CiaKind::FIRMWARE;
     }, 0, true},
    {"bank_writes_cas", "BUS_BANK_SOURCE=1, and ~CAS rises long before AEC and PHI2 fall", [](Config &c) {
         c.f.cas_early = true;
         c.u1401 = &fw_u1401_writes;
     }, 0, true},
    {"no_reset_wait", "~RESET released without its waits", [](Config &c) { c.reset_wait = false; }, 0, true},
};

static void fault_case(const FaultCase &fc) {
    Config c;
    fc.set(c);
    Machine m(c);
    m.print_log = verbose;
    const bool up = m.boot();
    const auto rom_sees = [&](unsigned t) {
        const uint8_t v = m.ram((uint16_t)(BRINGUP_RB_STATUS + t));
        return m.ram(BRINGUP_RB_MAGIC) == 'B' && (v == BRINGUP_ST_FAIL || v == BRINGUP_ST_SKIP);
    };
    bool done = false;
    const uint64_t end = m.cycles + 14000000;
    while (up && !done && m.cycles < end && m.sv.state == SV_RUNNING) {
        done = run_bringup(m, 100000);
        bool caught = !fc.scoreboard || m.sb.bad();
        for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) {
            caught = caught && (!(fc.rom & (1u << t)) || rom_sees(t));
        }
        if (caught && !full_faults && !fc.bars) {
            break;
        }
    }
    const std::string failed = failed_tests(m);
    std::string mem;
    const unsigned differ = m.compare_memory(&mem);
    const bool picture = m.vic.row_from_pixels(0, bringup_char) == "COMPACT 64 BRING-UP ROM 1";
    printf("  start-up %s; ROM %s; scoreboard %llu; memory %u; picture %s\n",
           up ? "passes" : sv_state_name(m.sv.state),
           !done ? ("runs, so far: " + failed).c_str() : m.ram(BRINGUP_RB_STATE) == BRINGUP_STATE_HALTED ? "halts" : failed.empty() ? "sees nothing" : ("fails " + failed).c_str(),
           (unsigned long long)m.sb.bad(), differ, picture ? "right" : "wrong");
    if (verbose) {
        printf("%s", m.sb.first.c_str());
    }
    for (unsigned t = 0; t < BRINGUP_T_COUNT; t++) {
        if (fc.rom & (1u << t)) {
            check(rom_sees(t), "the ROM's %s test does not see: %s", test_names[t], fc.what);
        }
    }
    if (fc.scoreboard) {
        check(m.sb.bad() + differ > 0, "the scoreboard does not see: %s", fc.what);
    }
    if (fc.bars) {
        check(done && !colour_bars(m), "the colour bars do not show: %s", fc.what);
    }
    save_picture(m, fc.name);
}

// The one fault here that nothing sees: with AEC stuck high at U1401, the whole
// ROM runs and every byte is right. README.md explains it. If this scenario
// fails some day, the fault has become visible and belongs into the list above.
static void unseen_aec_high() {
    Config c;
    c.f.aec_u1401_high = true;
    bringup_good("unseen_aec_u1401_high", c);
}

// ---- Running them ------------------------------------------------------------------------

static std::vector<Scenario> scenarios() {
    std::vector<Scenario> s;
    s.push_back({"startup", "the supervisor's start-up, in order", startup_order});
    s.push_back({"startup_no_loader", "without a loader for U301 the 6510 stays in reset", startup_no_loader});
    s.push_back({"startup_soft_reset", "the reset button", startup_soft_reset});
    s.push_back({"startup_reset_held", "~RESET still held from outside when the supervisor lets go", startup_reset_held});
    const auto good = [&](const char *name, const char *what, void (*set)(Config &)) {
        s.push_back({name, what, [=] {
                         Config c;
                         set(c);
                         bringup_good(name, c);
                     }});
    };
    good("bringup_pal", "the bring-up ROM, PAL", [](Config &) {});
    good("bringup_ntsc", "the bring-up ROM, NTSC", [](Config &c) { c.ntsc = true; });
    good("bringup_firmware", "the same with both CIA controllers' firmware", [](Config &c) { c.cias = CiaKind::FIRMWARE; });
    good("bringup_bank_writes", "U1401 with BUS_BANK_SOURCE=1", [](Config &c) {
        c.u1401 = &fw_u1401_writes;
    });
    s.push_back({"bank_vector", "the same: a reset, and other reads of its vector", [] { bank_vector(false); }});
    s.push_back({"bank_vector_clean", "the same without pulses on ~KERNAL between the cycles", [] { bank_vector(true); }});
    good("bringup_cas_first", "~CAS rises well before AEC and PHI2 fall", [](Config &c) { c.ends = Config::CAS_FIRST; });
    good("bringup_edges", "PHI2 falls before ~CAS rises, and write data comes late", [](Config &c) {
        c.cias = CiaKind::FIRMWARE;
        c.ends = Config::PHI2_FIRST;
        c.late_write_data = true;
    });
    s.push_back({"bringup_repeat", "the second pass, with VA5 low at U1401 in a part of it", bringup_repeat});
    for (const MapMode &mode : modes) {
        const std::string n = std::string("map_") + (mode.exrom ? "none" : mode.game ? "8k" : "16k");
        s.push_back({n, std::string("the memory map, ") + mode.name, [&mode] { map_mode(mode, Config()); }});
    }
    s.push_back({"map_ultimax", "the memory map, Ultimax cartridge", [] { map_ultimax(Config()); }});
    s.push_back({"serial_load", "a program from the virtual drive, over the serial bus", [] { serial_load(Config(), true); }});
    s.push_back({"serial_load_firmware", "the same with the CIA controllers' firmware", [] {
                     Config c;
                     c.cias = CiaKind::FIRMWARE;
                     serial_load(c, true);
                 }});
    // tools/timing/budget.toml leaves at most 7 clocks (cia-write-char and
    // ram-write-char, #314); U1401 answers after 10.
    s.push_back({"write_end", "7 PIO clocks between ~CHAROM and the last sample of a write", [] {
                     Config c;
                     c.cias = CiaKind::FIRMWARE;
                     c.write_end_clocks = 7;
                     serial_load(c, true);
                 }});
    s.push_back({"fault_write_end", "the same with 12 clocks", [] {
                     Config c;
                     c.cias = CiaKind::FIRMWARE;
                     c.write_end_clocks = 12;
                     serial_load(c, false);
                 }});
    s.push_back({"link_firmware", "the I2C link to all three controllers, while the C64 runs", [] { link_all(false, false); }});
    s.push_back({"link_ntsc", "the same on an NTSC machine: the CIA controllers know it", [] { link_all(false, true); }});
    s.push_back({"fault_link_sda", "SDA not connected at U1401", [] { link_all(true, false); }});
    s.push_back({"fault_serial_swap", "CLK and DATA from the supervisor crossed", [] {
                     Config c;
                     c.f.serial_swap = true;
                     serial_load(c, false);
                 }});
    media_scenarios(s);
    s.push_back({"fault_va14_high_u301", "~VA14 stuck high at U301, with the memory map program", fault_va14});
    for (const FaultCase &f : faults) {
        s.push_back({std::string("fault_") + f.name, f.what, [&f] { fault_case(f); }});
    }
    s.push_back({"unseen_aec_u1401_high", "AEC stuck high at U1401, which nothing here notices", unseen_aec_high});
    return s;
}

static bool wanted(const std::string &name, const std::vector<std::string> &names) {
    for (const std::string &n : names) {
        if (n == name || (n.back() == '*' && name.compare(0, n.size() - 1, n, 0, n.size() - 1) == 0)) {
            return true;
        }
    }
    return names.empty();
}

int main(int argc, char **argv) {
    unsigned jobs = 2;
    bool direct = false;
    int opt;
    while ((opt = getopt(argc, argv, "vdfj:p:")) != -1) {
        if (opt == 'v') {
            verbose = true;
        } else if (opt == 'f') {
            full_faults = true;
        } else if (opt == 'd') {
            direct = true;
        } else if (opt == 'j') {
            jobs = (unsigned)atoi(optarg);
        } else if (opt == 'p') {
            picture_folder = optarg;
        } else {
            return 2;
        }
    }
    const std::vector<std::string> names(argv + optind, argv + argc);
    struct Job {
        Scenario s;
        FILE *out;
        pid_t pid;
        int status;
        bool started, done;
    };
    std::vector<Job> list;
    for (const Scenario &s : scenarios()) {
        if (wanted(s.name, names)) {
            list.push_back({s, nullptr, 0, 0, false, false});
        }
    }
    if (list.empty()) {
        fprintf(stderr, "no such scenario\n");
        return 2;
    }
    if (direct) {
        list[0].s.run();
        printf("  %d checks, %d failures\n", checks, failures);
        return failures != 0;
    }
    size_t shown = 0, bad = 0;
    unsigned running = 0;
    while (shown < list.size()) {
        for (Job &j : list) {
            if (!j.started && running < jobs) {
                j.started = true;
                j.out = tmpfile();
                fflush(stdout);
                j.pid = fork();
                if (j.pid == 0) {
                    dup2(fileno(j.out), 1);
                    dup2(fileno(j.out), 2);
                    j.s.run();
                    printf("  %d checks, %d failures\n", checks, failures);
                    fflush(stdout);
                    _exit(failures ? 1 : 0);
                }
                running++;
            }
        }
        int status;
        const pid_t pid = wait(&status);
        for (Job &j : list) {
            if (j.pid == pid) {
                j.done = true;
                j.status = status;
                running--;
            }
        }
        while (shown < list.size() && list[shown].done) {
            Job &j = list[shown++];
            const bool ok = WIFEXITED(j.status) && WEXITSTATUS(j.status) == 0;
            bad += !ok;
            printf("%s %s: %s\n", ok ? "ok  " : "FAIL", j.s.name.c_str(), j.s.what.c_str());
            rewind(j.out);
            char buf[4096];
            size_t n;
            while ((n = fread(buf, 1, sizeof(buf), j.out)) > 0) {
                fwrite(buf, 1, n, stdout);
            }
            if (WIFSIGNALED(j.status)) {
                printf("  killed by signal %d\n", WTERMSIG(j.status));
            }
            fclose(j.out);
            fflush(stdout);
        }
    }
    printf("system simulation: %zu scenarios, %zu failed\n", list.size(), bad);
    return bad ? 1 : 0;
}
