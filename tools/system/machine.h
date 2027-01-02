// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The Compact 64 main board for the system simulation (#306): the nets
// between the 6510, the VIC-II, U301, U1401, the two CIAs, the SID and a
// cartridge, worked out phase by phase, and the supervisor's view of them.
// README.md says which of them run the real sources.

#ifndef SYSTEM_MACHINE_H
#define SYSTEM_MACHINE_H

#include <stdint.h>

#include <functional>
#include <string>

#include "cia6526.h"
#include "m6502.h"
#include "rp2350/drive_board.h"
#include "rp2350/firmware.h"
#include "startup.h"
#include "u301.h"
#include "vic.h"

// Lines of a bus, a bit each, that are stuck low or high, or two of them that
// are exchanged (both bits set).
struct Lines {
    uint16_t low, high, swap;
    unsigned operator()(unsigned v) const {
        v = (v & ~(unsigned)low) | high;
        const unsigned two = v & swap;
        return two && two != swap ? v ^ swap : v;
    }
};

// One thing wrong with the board, for the fault tests.
struct Faults {
    bool serial_swap;       // CLK and DATA from the supervisor crossed at U1602
    bool bank_swap;         // ~VA14 and ~VA15 crossed between CIA 2 and the rest
    bool bank_swap_u1401;   // ... only at U1401
    bool va45_swap_u1401;   // VA4 and VA5 (A12 and A13 in the column address) crossed at U1401
    bool va45_swap_u301;    // ... at U301
    bool a1213_swap_u1401;  // A12 and A13 crossed at U1401
    bool d01_swap_u1401;    // D0 and D1 crossed at U1401
    bool casram_inverted;   // ~CASRAM active high at U1401
    bool roms_swapped;      // ~BASIC and ~KERNAL crossed at U1401
    bool charom_open;       // ~CHAROM not connected at U1401 (reads high)
    bool grw_open;          // GR/~W not connected at U1401 (reads high)
    bool rw_open_u1401;     // R/~W not connected at U1401
    bool aec_u1401_high;    // AEC stuck high at U1401
    bool aec_u1401_low;     // ... and low
    bool colord_reversed;   // COLORD0 to COLORD3 in the wrong order at the VIC-II
    bool cas_open_u1401;    // ~CAS does not reach U1401 (U1402)
    bool phi2_open_u1401;   // PHI2 does not reach U1401
    bool aec_inverted_u301; // AEC inverted at U301
    bool ba_high;           // BA stuck high: the 6510 never waits
    bool va14_high_u301;    // ~VA14 stuck high at U301
    bool cia_cs_inverted;   // ~CIA1 active high at CIA 1
    bool cias_swapped;      // ~CIA1 and ~CIA2 crossed
    bool no_cia1, no_cia2;
    bool no_sid;            // the SID's socket is empty
    bool open_noise;        // ... and its reads give another byte each time, the worst case (#50)
    bool irq_nmi_swapped;   // the CIAs' interrupt outputs crossed
    bool reset_high_cias;   // ~RESET does not reach the CIAs
    bool pla_enable_low;    // PLA_ENABLE does not reach U301
    bool aec_early;         // AEC falls so long before PHI2 that U1401 reacts in between
    bool cass_motor_open;   // CASS_MOTOR does not reach the supervisor (reads high: motor off)
    bool cass_rd_open;      // CASS_RD does not reach CIA 1
    unsigned i2c_noise;     // one bit of every n-th byte on the I2C bus wrong; 0: none
    bool sda_open_u1401;    // SDA does not reach U1401: no ACK
    bool swd_swap_cias;     // the SWD lines of the two CIA controllers crossed
    bool cas_early;         // ... and ~CAS rises so long before AEC and PHI2 fall
    // #398, the lines between the VIC-II and U1401.
    Lines va_u1401;         // VA4 and VA5 (bits 4 and 5) at U1401
    Lines bank_u1401;       // ~VA14 and ~VA15 (bits 0 and 1) at U1401
    Lines fetch_a;          // A0 to A7 from U508, and A8 to A11 from the VIC-II
    Lines vic_d;            // D0 to D7 at the VIC-II
    Lines colord;           // COLORD0 to COLORD3 at the VIC-II
};

enum class CiaKind { MODEL, FIRMWARE };

struct Config {
    bool ntsc = false;
    CiaKind cias = CiaKind::MODEL;
    const DriveBoard *drive = nullptr;  // the supervisor's virtual drive, if any
    const Firmware *u1401 = &fw_u1401;
    // The end of the 6510's half. In the timing budget ~CAS rises, AEC falls
    // and PHI2 falls within some 25 ns, less than the controllers need to react:
    // TOGETHER. The other two let them react after each edge.
    enum Ends { TOGETHER, CAS_FIRST, PHI2_FIRST } ends = TOGETHER;
    // Write data comes only when ~RAS falls, after the CIAs' first look.
    bool late_write_data = false;
    // U1401 sees no short pulses on ~KERNAL while the 6510's address settles,
    // before PHI2 rises. Whether a real board has them is not known.
    bool kernal_clean = false;
    // Cartridge.
    bool game = true, exrom = true;  // the levels of ~GAME and ~EXROM
    const uint8_t *roml = nullptr, *romh = nullptr;
    // Supervisor.
    bool u301_loader = true;  // false: SV_SKIP, as the hook in main
    int write_end_clocks = -1;  // see Machine::write_end()
    bool reset_wait = true;   // false: ~RESET released without its waits
    Faults f = {};
};

// Where a byte on the data bus should come from.
enum class From : uint8_t { OPEN, RAM, BASIC, KERNAL, CHAR, COLOR, VIC, SID, CIA1, CIA2, IO, ROML, ROMH, PORT, COUNT };
const char *from_name(From f);

struct Machine {
    explicit Machine(const Config &c);

    Config cfg;
    sv_t sv;                // the supervisor's state machine
    uint64_t ns = 0;        // since the supervisor started
    uint64_t cycles = 0;    // PHI2 cycles since the clocks came on
    uint64_t cpu_cycles = 0;  // since the last release of ~RESET

    // Runs for `ms` of simulated time.
    void run_ms(unsigned ms);
    // Until the supervisor has released ~RESET, or `ms` are over.
    bool boot(unsigned ms = 3000);
    // One PHI2 cycle; the caller lets time pass with it.
    void cycle();
    void run_cycles(uint64_t n);

    // For so long, from inside the supervisor's code, which waits.
    void wait_ns(uint64_t t);
    // One transaction of the supervisor's I2C controller at 400 kHz: 0, or
    // negative without an answer.
    int i2c(uint8_t addr, const uint8_t *w, size_t wn, uint8_t *r, size_t rn);
    // More of the supervisor's main loop, after sv_step().
    std::function<void()> supervisor_loop;
    std::function<void()> each_cycle;
    // RUN of controller n (0: U1401, 1 and 2: the CIAs) changes. False: it has
    // no firmware that starts. Without the hook, all have one.
    std::function<bool(unsigned n, bool level)> on_run;
    // Its firmware stops, with RUN still high: a rescue reset over SWD.
    void stop_firmware(unsigned n);

    void write_end(unsigned clocks);
    unsigned write_end_wrong = 0;  // writes whose byte was no longer on D

    // Controls and the outside world.
    uint64_t keys = 0;      // the keyboard: bit 8 * column + row
    bool sense_low = false; // the cassette port: PLAY is down
    bool motor_on() const { return !(port_value() & 0x20u); }
    uint8_t joy2 = 0;       // control port 2: lines pressed (bit 0 up ... bit 4 fire)
    bool button = false;
    bool ext_reset = false; // ~RESET, pulled low by the user port, the serial bus or a cartridge
    // The same for `ns_long`, in `ns_wait` from now; it ends by itself, also inside
    // the supervisor's code. pulse_looks: how often the supervisor read the
    // line while it was low.
    void pulse_reset(uint64_t ns_wait, uint64_t ns_long) {
        pulse_begin = ns + ns_wait;
        pulse_end = pulse_begin + ns_long;
        pulse_looks = 0;
    }
    bool pulse() const { return ns >= pulse_begin && ns < pulse_end; }
    mutable unsigned pulse_looks = 0;
    bool ext_clk_low = false, ext_data_low = false;  // the serial bus, pulled by another device
    bool flag1 = true;      // ~FLAG of CIA 1: the cassette read line and the serial bus's SRQ
    bool serial_atn = true, serial_clk = true, serial_data = true;  // the levels on the bus
    bool print_log = false;
    unsigned i2c_flipped = 0;  // bits, by the fault i2c_noise
    // Bytes of RAM and colour RAM that U1401's core 0 changed: the direct RAM
    // load, and the clear of a cold reset. The scoreboard takes them over;
    // the scenarios compare them with the file.
    uint64_t core0_writes = 0;
    std::string log;

    // The chips.
    Vic vic;
    uint8_t ram(uint16_t a) const { return cfg.u1401->ram[a]; }  // in U1401
    uint8_t color(uint16_t a) const { return cfg.u1401->color[a & 0x3FF]; }
    uint8_t port_value() const {
        const uint8_t in = sense_low ? 0xEF : 0xFF;  // the port's inputs: pull-ups, and CASS_SENSE
        return (uint8_t)((port_data & port_ddr) | (in & ~port_ddr));
    }
    m6502_t cpu;
    uint8_t vic_bank() const { return (uint8_t)(3u - (va14n | va15n << 1)); }

    // What the scoreboard found: it knows what a C64's memory should hold
    // from the 6510's writes alone, and what the memory map gives (from the
    // documented table, not from U301), and looks at every byte on the bus.
    struct {
        uint64_t cpu_reads, cpu_writes, vic_fetches, colours;
        uint64_t bad_reads, bad_fetches, bad_colours, contention;
        // Fetches of the byte that the 6510 wrote in the half cycle just
        // before, and that gave its old value (#313): a known fault of U1401's
        // firmware, counted here and not in bad_fetches.
        uint64_t stale_fetches;
        uint64_t reads_from[(int)From::COUNT];
        uint64_t fetches_from[4][(int)From::COUNT];  // per VIC-II bank
        std::string first;  // the first few, as text
        uint64_t bad() const { return bad_reads + bad_fetches + bad_colours + contention; }
    } sb = {};
    // Bytes that differ between the scoreboard's memory and U1401's.
    unsigned compare_memory(std::string *what = nullptr) const;

    // The supervisor's hardware (sv_hw.h).
    uint32_t now_ms() const { return (uint32_t)(ns / 1000000u); }
    void sv_set(sv_out_t out, bool level);
    bool sv_get(sv_in_t in) const;
    bool sv_reset_fell(bool clear);
    uint32_t sv_count(sv_in_t in, uint32_t window_us);
    sv_result_t sv_clock_outputs(bool on);
    sv_result_t sv_u301_load();

    // Accesses of the SID model, for the tests.
    uint8_t sid[32] = {};

  private:
    // Supervisor outputs and rails.
    bool out[SV_OUT_COUNT] = {};
    uint64_t t_power = 0;
    bool synth_on = false, u301_loaded = false;
    uint64_t next_step = 0, next_watch = 0, next_poll = 0;
    uint64_t phi_edges = 0;
    bool in_step = false, i2c_busy = false;
    uint64_t link_until = 0;  // the CIA controllers' link is awake up to this cycle
    unsigned i2c_bytes = 0;
    void poll_u1401();
    bool rails() const { return out[SV_OUT_POWER_ON] && ns - t_power > 5000000u; }
    bool clocks() const { return rails() && synth_on; }
    bool reset_line() const { return !out[SV_OUT_RESET_HOLD] && !ext_reset && !pulse() && rails(); }
    uint64_t pulse_begin = 0, pulse_end = 0;
    // The latch of GPIO1's falling edge, brought up to date in every cycle.
    bool reset_was = false, reset_fell = false;
    void watch_reset() {
        const bool high = reset_line();
        reset_fell = reset_fell || (reset_was && !high);
        reset_was = high;
    }
    double cycle_ns, ns_part = 0;
    void run_drive();
    void service();  // the supervisor and U1401's core 0, when they are due

    // The bus. Levels.
    bool phi2 = false, aec = false, ras = true, cas = true, ba = true;
    uint16_t a = 0xFFFF;
    bool rw = true;
    uint8_t va = 0xFF, latch = 0xFF, d = 0xFF, colord = 0;
    uint8_t vic_reg = 0;  // the VIC-II's register number, from VA0 to VA5 before ~CAS falls
    bool va14n = true, va15n = true, irq_n = true, nmi_n = true;
    U301Pins u = {};
    // What the 6510 and the VIC-II put out.
    uint64_t cpu_pins = 0;
    bool cpu_running = false, cpu_write = false, cpu_port = false;
    uint16_t cpu_a = 0xFFFF;
    uint8_t cpu_d = 0;
    bool cpu_d_out = false, rdy_seen = true;
    uint16_t vic_a = 0x3FFF;
    uint8_t port_ddr = 0, port_data = 0;
    int d_drivers = 0;
    struct Driver {
        const char *name;
        uint8_t mask, value;
    } driver[8];
    bool contention = false;

    void settle(bool chips = true);
    bool settle_once(bool chips);
    const rp::Chip *cia_chip(int n) const;
    void drive_d();
    void check_contention();
    uint64_t u1401_pins() const;
    uint64_t cia_pins(int n) const;
    void phase1();
    void phase2();
    void cpu_tick();
    void end_of_access();

    // SID
    uint32_t noise = 0x7FFFF8, acc3 = 0;  // voice 3
    uint64_t gate_at = 0;
    uint8_t sid_peek(unsigned r) const;

    // CIAs from the model
    cia_t cia[2];
    struct {
        bool sel, rw;
        uint8_t reg, d;
    } cia_acc[2] = {};
    uint64_t tod_at = 0, tod_n = 0;
    bool cia_sel(int n) const;
    void cia_clock_all();
    void cia_lines();  // va14n, va15n, irq_n, nmi_n

    // Scoreboard
    uint8_t g_ram[65536], g_color[1024];
    uint8_t g_pra = 0, g_ddra = 0;
    struct {
        uint64_t cycle = UINT64_MAX;
        uint16_t a = 0;
        uint8_t old = 0;
    } last_write;  // of the 6510 to RAM
    From cpu_from(uint16_t a, bool write) const;
    int expected(From f, uint16_t a) const;  // -1: not known here
    void check_cpu();
    void check_vic(const Vic::Fetch &f, bool with_colour);
    void complain(const char *fmt, ...) __attribute__((format(printf, 2, 3)));
};

#endif
