// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See machine.h.

#include "machine.h"

#include <map>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>

#include "c64bus_pins.h"
#include "c64cia_pins.h"
#include "pins.h"
#include "sv_hw.h"
#if __has_include("controllers.h")
#include "controllers.h"
#define HAVE_LINK 1
#endif

#define SELF_NS 100000u  // with the clocks off, time goes on in these steps

static inline unsigned bit(unsigned v, unsigned n) { return (v >> n) & 1u; }
static inline uint8_t swap01(uint8_t v) { return (uint8_t)((v & ~3u) | bit(v, 0) << 1 | bit(v, 1)); }

const char *from_name(From f) {
    static const char *const names[] = {"open", "RAM", "BASIC", "KERNAL", "char", "colour", "VIC-II", "SID",
                                        "CIA 1", "CIA 2", "I/O", "ROML", "ROMH", "port"};
    return names[(int)f];
}

Machine::Machine(const Config &c) : cfg(c) {
    cycle_ns = c.ntsc ? 1e9 / 1022727.0 : 1e9 / 985249.0;
    vic.reset(c.ntsc ? 263 : 312, c.ntsc ? 65 : 63);
    memset(g_ram, 0, sizeof(g_ram));  // as U1401's board build starts
    memset(g_color, 0, sizeof(g_color));
    cia_init(&cia[0], CIA_MODEL_6526);
    cia_init(&cia[1], CIA_MODEL_6526);
    sv_config_t sc;
    sv_default_config(&sc);
    sc.standard = c.ntsc;
    sc.phi0_hz = c.ntsc ? 1022727 : 985249;
    if (!c.reset_wait) {
        sc.reset_min_ms = 0;
        sc.reset_clocks_ms = 0;
    }
#if HAVE_LINK
    if (c.cias == CiaKind::MODEL) {
        sc.run_mask = SV_RUN_U1401;  // `bringup run u1401`: the CIA model has no I2C
    }
#endif
    extern Machine *board;
    board = this;
    sv_init(&sv, &sc);
    if (c.drive) {
        c.drive->fw.start();
    }
}

// ---- Time and the supervisor --------------------------------------------------

Machine *board;  // for sv_hw_*()

// One pass of U1401's main loop. What it writes to the C64's memory is new to
// the scoreboard, which only sees the bus.
void Machine::poll_u1401() {
    static uint8_t ram0[65536], color0[1024];
    const Firmware &f = *cfg.u1401;
    memcpy(ram0, f.ram, sizeof(ram0));
    memcpy(color0, f.color, sizeof(color0));
    f.poll();
    if (memcmp(ram0, f.ram, sizeof(ram0)) || memcmp(color0, f.color, sizeof(color0))) {
        for (unsigned i = 0; i < sizeof(ram0); i++) {
            if (ram0[i] != f.ram[i]) {
                g_ram[i] = f.ram[i];
                core0_writes++;
            }
        }
        for (unsigned i = 0; i < sizeof(color0); i++) {
            if (color0[i] != f.color[i]) {
                g_color[i] = f.color[i] & 0xF;
                core0_writes++;
            }
        }
    }
}

void Machine::service() {
    watch_reset();
    while (ns >= next_watch) {
        next_watch += SV_WATCH_TICK_US * 1000u;
        sv_watch_tick(&sv);  // from its timer interrupt, also in the middle of a step
    }
    if (!in_step && ns >= next_step) {
        next_step = ns + 1000000u;
        in_step = true;
        sv_step(&sv);
        if (supervisor_loop) {
            supervisor_loop();
        }
        in_step = false;
    }
    const uint64_t us = ns / 1000u;
    if (ns >= next_poll) {
        next_poll = ns + 100000u;
        if (cfg.u1401->chip->on) {
            cfg.u1401->chip->time_us = us;
            poll_u1401();
        }
    }
    if (cfg.cias == CiaKind::FIRMWARE) {
        for (int n = 0; n < 2; n++) {
            rp::Chip *const c = n ? fw_cia2.chip : fw_cia1.chip;
            c->time_us = us;
            if (c->on && cycles % 100u == 0) {
                c->wake_cores();  // core 0 looks at the time
            }
        }
    }
}

void Machine::run_ms(unsigned ms) {
    const uint64_t end = ns + (uint64_t)ms * 1000000u;
    while (ns < end) {
        if (clocks()) {
            cycle();
        } else {
            ns += SELF_NS;
        }
        service();
    }
}

void Machine::wait_ns(uint64_t t) {
    const uint64_t end = ns + t;
    while (ns < end) {
        if (clocks()) {
            cycle();
        } else {
            ns += end - ns < SELF_NS ? end - ns : SELF_NS;
            if (link_until && cfg.cias == CiaKind::FIRMWARE && rails()) {
                // PHI2 stands still; the CIA controllers serve the link.
                fw_cia1.chip->wake_cores();
                fw_cia2.chip->wake_cores();
                settle();
            }
        }
        service();
    }
}

int Machine::i2c(uint8_t addr, const uint8_t *w, size_t wn, uint8_t *r, size_t rn) {
    const Firmware *f = nullptr;
    if (addr == 0x40) {
        f = cfg.f.sda_open_u1401 ? nullptr : cfg.u1401;
    } else if ((addr == 0x41 || addr == 0x42) && cfg.cias == CiaKind::FIRMWARE) {
        f = addr == 0x41 ? &fw_cia1 : &fw_cia2;
    }
    if (f && !f->chip->on) {
        f = nullptr;  // RUN low, or no firmware in it
    }
    const uint64_t byte = 22500;  // 9 bits
    const auto noise = [&](uint8_t v) {
        if (cfg.f.i2c_noise && ++i2c_bytes % cfg.f.i2c_noise == 0) {
            i2c_flipped++;
            v ^= 0x10u;
        }
        return v;
    };
    // The target holds SCL until it can go on: 25 ms at most, as in hw.cpp.
    const auto until = [&](I2c step, uint8_t *b) {
        for (const uint64_t end = ns + 25000000u; ns < end;) {
            if (f->i2c(step, b)) {
                return true;
            }
            wait_ns(1000);
        }
        return false;
    };
    i2c_busy = true;  // SCL goes low
    link_until = UINT64_MAX;
    uint8_t to = addr;
    int result = 0;
    wait_ns(byte);
    if (!f || (wn && !f->i2c(I2c::WRITE_TO, &to))) {
        i2c_busy = false;
        link_until = 0;
        return -1;
    }
    for (size_t i = 0; i < wn && !result; i++) {
        wait_ns(byte);
        uint8_t v = noise(w[i]);
        result = until(I2c::WRITE, &v) ? 0 : -1;
    }
    if (rn && !result) {
        wait_ns(byte);
        if (!f->i2c(I2c::READ_FROM, &to)) {
            result = -1;
        }
        for (size_t i = 0; i < rn && !result; i++) {
            f->i2c(I2c::READ, nullptr);
            uint8_t v = 0;
            result = until(I2c::GET, &v) ? 0 : -1;
            r[i] = noise(v);
            wait_ns(byte);
        }
    }
    f->i2c(I2c::STOP, nullptr);
    i2c_busy = false;
    link_until = cycles + 20;  // the STOP
    wait_ns(20000);
    return result;
}

void Machine::run_cycles(uint64_t n) {
    for (uint64_t i = 0; i < n; i++) {
        cycle();
        service();
    }
}

bool Machine::boot(unsigned ms) {
    const uint64_t end = ns + (uint64_t)ms * 1000000u;
    while (ns < end && sv.state != SV_RUNNING && sv.state != SV_FAULT && sv.state != SV_HELD) {
        run_ms(1);
    }
    return sv.state == SV_RUNNING;
}

// The firmware's variables as they were before its first start: a reset of the
// chip sets them up again.
static void start_firmware(const Firmware &f) {
    static std::map<const Firmware *, std::string> first;
    const auto [was, fresh] = first.try_emplace(&f);
    const size_t data = (size_t)(f.data.end - f.data.begin), bss = (size_t)(f.bss.end - f.bss.begin);
    if (fresh) {
        was->second.assign(f.data.begin, data);
        was->second.append(f.bss.begin, bss);
    } else {
        memcpy(f.data.begin, was->second.data(), data);
        memcpy(f.bss.begin, was->second.data() + data, bss);
    }
    f.start();
}

void Machine::sv_set(sv_out_t o, bool level) {
    if (out[o] == level) {
        return;
    }
    out[o] = level;
    const auto run = [&](const Firmware &f) {
        const bool starts = !on_run || on_run((unsigned)(o - SV_OUT_RUN_U1401), level);
        if (!level || !starts) {
            f.chip->on = false;
        } else {
            start_firmware(f);
            f.chip->time_us = ns / 1000u;
        }
    };
    switch (o) {
    case SV_OUT_POWER_ON:
        t_power = ns;
        u301_loaded = u301_loaded && level;  // it forgets its configuration
        cpu_running = false;
        break;
    case SV_OUT_RUN_U1401:
        run(*cfg.u1401);
        // It starts with its RAM at 0 (power_on_ram()).
        memset(g_ram, 0, sizeof(g_ram));
        memset(g_color, 0, sizeof(g_color));
        break;
    case SV_OUT_RUN_CIA1:
    case SV_OUT_RUN_CIA2:
        if (cfg.cias == CiaKind::FIRMWARE) {
            static_assert(SV_OUT_RUN_CIA1 == SV_OUT_RUN_U1401 + 1 && SV_OUT_RUN_CIA2 == SV_OUT_RUN_U1401 + 2);
            run(o == SV_OUT_RUN_CIA1 ? fw_cia1 : fw_cia2);
        }
        break;
    default:
        break;
    }
}

void Machine::stop_firmware(unsigned n) {
    (n == 0 ? *cfg.u1401 : n == 1 ? fw_cia1 : fw_cia2).chip->on = false;
}

bool Machine::sv_get(sv_in_t in) const {
    switch (in) {
    case SV_IN_RESET_LINE:
        pulse_looks += pulse();
        return reset_line();
    case SV_IN_PGOOD:
    case SV_IN_CAN5V:
    case SV_IN_9V: return rails();
    case SV_IN_CDONE: return u301_loaded;
    case SV_IN_BUTTON: return button;
    default: return false;
    }
}

bool Machine::sv_reset_fell(bool clear) {
    watch_reset();
    const bool fell = reset_fell;
    reset_fell = fell && !clear;
    return fell;
}

uint32_t Machine::sv_count(sv_in_t, uint32_t window_us) {
    const uint64_t end = ns + (uint64_t)window_us * 1000u, before = cycles;
    while (ns < end) {
        if (clocks()) {
            cycle();
        } else {
            ns += SELF_NS;
        }
        service();
    }
    return (uint32_t)(cycles - before);
}

sv_result_t Machine::sv_clock_outputs(bool on) {
    synth_on = on;
    return SV_PASS;
}

sv_result_t Machine::sv_u301_load() {
    if (!cfg.u301_loader) {
        return SV_SKIP;
    }
    u301_loaded = true;
    return SV_PASS;
}

extern "C" {
uint32_t sv_hw_now_ms(void) { return board->now_ms(); }
void sv_hw_set(sv_out_t o, bool level) { board->sv_set(o, level); }
bool sv_hw_get(sv_in_t in) { return board->sv_get(in); }
bool sv_hw_reset_fell(bool clear) { return board->sv_reset_fell(clear); }
uint32_t sv_hw_count_edges(sv_in_t in, uint32_t window_us) { return board->sv_count(in, window_us); }
sv_result_t sv_hw_clock_program(int) { return SV_PASS; }
void sv_hw_standard(int *, uint32_t *) {}  // the scenario's, from the configuration
sv_result_t sv_hw_clock_outputs(bool on) { return board->sv_clock_outputs(on); }
sv_result_t sv_hw_u301_load(void) { return board->sv_u301_load(); }
#if HAVE_LINK
// As in hw.cpp: controllers.c over the link.
static int link_read(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len) { return board->i2c(addr, &reg, 1, buf, len); }
static int link_write(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len) {
    uint8_t b[1 + CT_WRITE_MAX];
    b[0] = reg;
    memcpy(b + 1, buf, len);
    return board->i2c(addr, b, 1 + len, nullptr, 0);
}
static const ct_link_t controllers_link = {link_read, link_write, sv_hw_log};
sv_result_t sv_hw_controllers_ready(uint8_t run, unsigned *which) {
    return ct_ready(&controllers_link, run, board->now_ms(), which);
}
sv_result_t sv_hw_rom_check(bool stubs, unsigned *which) { return ct_roms(&controllers_link, stubs, which); }
sv_result_t sv_hw_version_check(uint8_t run, unsigned *which) { return ct_versions(&controllers_link, run, which); }
void sv_hw_controller_settings(uint8_t run, int standard) { (void)ct_settings(&controllers_link, run, standard == 1); }
sv_result_t sv_hw_clear_ram(bool start, uint32_t left_ms) {
    return ct_clear_ram(&controllers_link, start, board->now_ms(), left_ms);
}
#else
sv_result_t sv_hw_controllers_ready(uint8_t, unsigned *which) {
    *which = 0;
    return SV_SKIP;
}
sv_result_t sv_hw_rom_check(unsigned *which) {
    *which = 0;
    return SV_SKIP;
}
sv_result_t sv_hw_version_check(uint8_t, unsigned *which) {
    *which = 0;
    return SV_SKIP;
}
void sv_hw_controller_settings(uint8_t, int) {}
sv_result_t sv_hw_clear_ram(bool) { return SV_SKIP; }
#endif
uint32_t sv_hw_activity(void) { return 0; }
sv_boot_reason_t sv_hw_boot_reason(void) { return SV_BOOT_POWER_ON; }
void sv_hw_log(const char *line) {
    if (board->print_log) {
        printf("  supervisor: %s\n", line);
    }
    board->log += line;
    board->log += '\n';
}
}

// ---- The nets ----------------------------------------------------------------

const rp::Chip *Machine::cia_chip(int n) const {
    if (cfg.cias != CiaKind::FIRMWARE || (n ? cfg.f.no_cia2 : cfg.f.no_cia1)) {
        return nullptr;
    }
    const rp::Chip *const c = n ? fw_cia2.chip : fw_cia1.chip;
    return c->on ? c : nullptr;
}

bool Machine::cia_sel(int n) const {
    const bool cs = cfg.f.cias_swapped ? (n ? u.n_cia1 : u.n_cia2) : (n ? u.n_cia2 : u.n_cia1);
    return n == 0 && cfg.f.cia_cs_inverted ? cs : !cs;
}

uint64_t Machine::u1401_pins() const {
    const Faults &f = cfg.f;
    const uint64_t own = cfg.u1401->chip->out_enable() & cfg.u1401->chip->out_level();
    uint32_t lo = f.d01_swap_u1401 ? swap01(d) : d;
    uint16_t ad = a;
    if (f.a1213_swap_u1401) {
        ad = (uint16_t)((a & ~0x3000u) | bit(a, 12) << 13 | bit(a, 13) << 12);
    }
    lo |= (uint32_t)ad << C64_GPIO_A0;
    lo |= (uint32_t)(u.n_casram != f.casram_inverted) << C64_GPIO_CASRAM;
    lo |= (uint32_t)(f.roms_swapped ? u.n_kernal : u.n_basic) << C64_GPIO_BASIC;
    lo |= (uint32_t)((f.roms_swapped ? u.n_basic : u.n_kernal) || (cfg.kernal_clean && !phi2)) << C64_GPIO_KERNAL;
    lo |= (uint32_t)(u.n_charom || f.charom_open) << C64_GPIO_CHAROM;
    lo |= (uint32_t)u.n_coloram << C64_GPIO_COLORAM;
    lo |= (uint32_t)(rw || f.rw_open_u1401) << C64_GPIO_RW;
    const unsigned va_in = f.va_u1401(va);
    lo |= bit(va_in, f.va45_swap_u1401 ? 5 : 4) << C64_GPIO_VA4;
    lo |= bit(va_in, f.va45_swap_u1401 ? 4 : 5) << C64_GPIO_VA5;
    uint32_t hi = 0;
    if (u.gr_w || f.grw_open) hi |= C64_HI_GRW;
    const unsigned bank = f.bank_u1401(va14n | (unsigned)va15n << 1);
    if (bit(bank, f.bank_swap_u1401 ? 1 : 0)) hi |= C64_HI_VA14N;
    if (bit(bank, f.bank_swap_u1401 ? 0 : 1)) hi |= C64_HI_VA15N;
    if ((aec || f.aec_u1401_high) && !f.aec_u1401_low) hi |= C64_HI_AEC;
    if (phi2 && !f.phi2_open_u1401) hi |= C64_HI_PHI2;
    if (cas && !f.cas_open_u1401) hi |= C64_HI_CAS;
    hi |= C64_HI_BIT(C64_GPIO_SDA) | C64_HI_BIT(C64_GPIO_SCL) | C64_HI_BIT(C64_GPIO_EE_SDA) | C64_HI_BIT(C64_GPIO_EE_SCL);
    hi |= (uint32_t)(own >> 32) & (C64_HI_COLORD | C64_HI_TRIG | C64_HI_HEARTBEAT);
    return lo | ((uint64_t)hi << 32);
}

uint64_t Machine::cia_pins(int n) const {
    const rp::Chip *const c = n ? fw_cia2.chip : fw_cia1.chip;
    const uint64_t oe = c->out_enable(), lv = c->out_level();
    // Pull-ups on every line; what the chip drives itself; then the lines
    // that others drive too.
    uint64_t p = ((1ull << 48) - 1) & (~oe | lv);
    const auto set = [&](unsigned g, bool v) { p = (p & ~(1ull << g)) | ((uint64_t)v << g); };
    p = (p & ~0xFFFull) | d | ((uint64_t)(a & 0xFu) << CIA_GPIO_A0);
    set(CIA_GPIO_RESET, reset_line() && !cfg.f.reset_high_cias);
    set(CIA_GPIO_IRQ, (n == 0) != cfg.f.irq_nmi_swapped ? irq_n : nmi_n);
    set(CIA_GPIO_PHI2, phi2);
    set(CIA_GPIO_RW, rw);
    set(CIA_GPIO_CS, !cia_sel(n));
    set(CIA_GPIO_SCL, !i2c_busy);
    if (n == 0) {
        set(CIA_GPIO_FLAG, flag1);
        set(CIA1_GPIO_NMI, nmi_n);
        for (unsigned i = 0; i < 5; i++) {
            if (bit(joy2, i)) {
                set(cia1_pa_gpio[i], false);
            }
        }
    } else {
        set(CIA2_GPIO_VA14N, cfg.f.bank_swap ? va15n : va14n);
        set(CIA2_GPIO_VA15N, cfg.f.bank_swap ? va14n : va15n);
        set(CIA2_GPIO_DATA_IN, serial_data);
        set(CIA2_GPIO_CLK_IN, serial_clk);
    }
    return p;
}

// The open-drain lines, and the serial bus.
void Machine::cia_lines() {
    bool low_irq[2] = {false, false}, low_restore = false;
    bool pa0 = true, pa1 = true, atn = false, clk = false, data = false;
    for (int n = 0; n < 2; n++) {
        if (cfg.cias == CiaKind::FIRMWARE) {
            const rp::Chip *const c = cia_chip(n);
            if (!c) {
                continue;
            }
            const uint64_t oe = c->out_enable(), low = oe & ~c->out_level(), high = oe & c->out_level();
            low_irq[n] = (low >> CIA_GPIO_IRQ) & 1u;
            if (n == 0) {
                low_restore = (low >> CIA1_GPIO_NMI) & 1u;
            } else {
                pa0 = !((low >> CIA2_GPIO_VA14N) & 1u);
                pa1 = !((low >> CIA2_GPIO_VA15N) & 1u);
                atn = (high >> CIA2_GPIO_ATN_OUT) & 1u;
                clk = (high >> CIA2_GPIO_CLK_OUT) & 1u;
                data = (high >> CIA2_GPIO_DATA_OUT) & 1u;
            }
        } else if (!(n ? cfg.f.no_cia2 : cfg.f.no_cia1)) {
            low_irq[n] = cia_irq(&cia[n]);
            if (n == 1) {
                // An input reads high through the 6526's pull-up, and so pulls
                // its bus line low, as on the original board and as
                // board_cia2.c does.
                const uint8_t pa = cia_pa_out(&cia[1]);
                pa0 = pa & 1u;
                pa1 = pa & 2u;
                atn = pa & 8u;
                clk = pa & 0x10u;
                data = pa & 0x20u;
            }
        }
    }
    if (cfg.f.irq_nmi_swapped) {
        const bool t = low_irq[0];
        low_irq[0] = low_irq[1];
        low_irq[1] = t;
    }
    irq_n = !low_irq[0] && !vic.irq();
    nmi_n = !low_irq[1] && !low_restore;
    va14n = cfg.f.bank_swap ? pa1 : pa0;
    va15n = cfg.f.bank_swap ? pa0 : pa1;
    serial_atn = !atn;
    serial_clk = !clk && !ext_clk_low;
    serial_data = !data && !ext_data_low;
}

uint8_t Machine::sid_peek(unsigned r) const {
    r &= 0x1F;
    if (r == 0x1B) {
        // Noise, or pulse: high while the phase is at or past the width, and
        // with the test bit.
        const unsigned width = sid[0x10] | (sid[0x11] & 0xFu) << 8;
        return (sid[0x12] & 0x80) ? (uint8_t)noise
               : (sid[0x12] & 0x40) && ((sid[0x12] & 8) || (acc3 >> 12) >= width) ? 0xFF : 0;
    }
    if (r == 0x1C) {
        const uint64_t e = (cycles - gate_at) / 8u;
        return !(sid[0x12] & 1) ? 0 : e > 255 ? 255 : (uint8_t)e;
    }
    return 0;
}

// Who drives D0 to D7. What nobody drives keeps its level, as the charge on
// the lines does.
void Machine::drive_d() {
    d_drivers = 0;
    const auto add = [&](const char *name, uint8_t mask, uint8_t value) { driver[d_drivers++] = {name, mask, value}; };
    const bool buf = !u.n_buf_oe;
    if (cpu_d_out && buf && u.caec) {
        add("6510", 0xFF, cpu_d);
    }
    const rp::Chip *const m = cfg.u1401->chip;
    uint8_t oe = (uint8_t)m->out_enable();
    if (oe) {
        uint8_t v = (uint8_t)m->out_level();
        if (cfg.f.d01_swap_u1401) {
            oe = swap01(oe);
            v = swap01(v);
        }
        add("U1401", oe, v);
    }
    if (buf && !u.n_vic && rw && phi2) {
        add("VIC-II", 0xFF, (uint8_t)cfg.f.vic_d(vic.peek(vic_reg)));
    }
    const bool sid_read = buf && !u.n_sid && rw && phi2;
    if (sid_read && !cfg.f.no_sid) {
        add("SID", 0xFF, sid_peek(a));
    }
    if (buf && !u.n_roml && rw && cfg.roml) {
        add("ROML", 0xFF, cfg.roml[a & 0x1FFF]);
    }
    if (buf && !u.n_romh && rw && cfg.romh) {
        add("ROMH", 0xFF, cfg.romh[a & 0x1FFF]);
    }
    for (int n = 0; n < 2; n++) {
        const char *const name = n ? "CIA 2" : "CIA 1";
        if (cfg.cias == CiaKind::FIRMWARE) {
            const rp::Chip *const c = cia_chip(n);
            const uint8_t e = c ? (uint8_t)c->out_enable() : 0;
            if (e) {
                add(name, e, (uint8_t)c->out_level());
            }
        } else if (!(n ? cfg.f.no_cia2 : cfg.f.no_cia1) && cia_sel(n) && rw && phi2 && reset_line()) {
            add(name, 0xFF, cia_peek(&cia[n], a & 0xFu));
        }
    }
    uint8_t v = sid_read && cfg.f.open_noise ? (uint8_t)noise : d;
    for (int i = 0; i < d_drivers; i++) {
        v = (uint8_t)((v & ~driver[i].mask) | (driver[i].value & driver[i].mask));
    }
    d = v;
}

void Machine::check_contention() {
    for (int i = 0; i < d_drivers; i++) {
        for (int k = i + 1; k < d_drivers; k++) {
            if (driver[i].mask & driver[k].mask) {
                sb.contention++;
                complain("%s and %s both drive D (A %04x)", driver[i].name, driver[k].name, a);
                return;
            }
        }
    }
}

bool Machine::settle_once(bool chips) {
    const Faults &f = cfg.f;
    const uint16_t a0 = a;
    const uint8_t va0 = va, latch0 = latch, port = port_value();

    // U301 and its level shifters.
    u.n_cas = cas;
    u.n_loram = port & 1u;
    u.n_hiram = port & 2u;
    u.n_charen = port & 4u;
    u.n_va14 = va14n || f.va14_high_u301;
    u.a15 = bit(a, 15);
    u.a14 = bit(a, 14);
    u.a13 = bit(a, 13);
    u.a12 = bit(a, 12);
    u.a11 = bit(a, 11);
    u.a10 = bit(a, 10);
    u.a9 = bit(a, 9);
    u.a8 = bit(a, 8);
    u.ba = ba || f.ba_high;
    u.aec = aec != f.aec_inverted_u301;
    u.r_w = rw;
    u.n_exrom = cfg.exrom;
    u.n_game = cfg.game;
    u.va4 = bit(va, f.va45_swap_u301 ? 5 : 4);
    u.va5 = bit(va, f.va45_swap_u301 ? 4 : 5);
    u.n_dma = true;
    u.pla_enable = out[SV_OUT_PLA_ENABLE] && u301_loaded && !f.pla_enable_low;
    u301_eval(u);

    // The address bus. A0 to A15 have pull-ups (R210 to R213 for A12 to A15).
    const bool cpu_on = !u.n_buf_oe && u.caec;
    a = 0xFFFF;
    rw = true;
    if (cpu_on) {
        a = cpu_a;
        rw = !cpu_write;
    } else {
        if (!aec) {
            a = (uint16_t)((a & ~0x0F00u) | (vic_a & 0x0F00u));
        }
        if (!u.aec_n_oe) {
            a = (uint16_t)((a & 0xFF00u) | latch);  // U508
        }
        if (!aec) {
            a = (uint16_t)f.fetch_a(a);
        }
    }
    // VA0 to VA7: U505 and U506 from the 6510's address, or the VIC-II.
    if (!u.n_aec) {
        va = (uint8_t)(cas ? a : a >> 8);
    } else if (!aec) {
        va = (uint8_t)(cas ? vic_a : (vic_a & 0xC0u) | ((vic_a >> 8) & 0x3Fu));
    }
    if (ras) {
        latch = va;
    }
    if (cas) {
        vic_reg = va & 0x3Fu;
    }
    drive_d();
    cia_lines();
    const uint8_t d0 = d;
    const bool va14_0 = va14n, va15_0 = va15n, irq0 = irq_n, nmi0 = nmi_n;

    rp::Chip *const m = cfg.u1401->chip;
    if (m->on && chips) {
        m->set_pins(u1401_pins());
        m->settle();
    }
    if (cfg.cias == CiaKind::FIRMWARE && chips) {
        for (int n = 0; n < 2; n++) {
            if (cia_chip(n)) {
                rp::Chip *const c = n ? fw_cia2.chip : fw_cia1.chip;
                c->set_pins(cia_pins(n));
                c->settle();
            }
        }
    }
    drive_d();
    cia_lines();
    const uint64_t oe = m->out_enable(), lv = m->out_level();
    const uint8_t col = (uint8_t)(((oe & lv) >> C64_GPIO_COLORD0) & 0xFu);
    colord = f.colord_reversed ? (uint8_t)(bit(col, 0) << 3 | bit(col, 1) << 2 | bit(col, 2) << 1 | bit(col, 3))
                               : (uint8_t)f.colord(col);

    // Settled if what each part has just worked with is still so.
    return a == a0 && va == va0 && latch == latch0 && d == d0 && va14n == va14_0 && va15n == va15_0 && irq_n == irq0 &&
           nmi_n == nmi0;
}

// chips: with what the controllers make of it; else only the nets and U301.
void Machine::settle(bool chips) {
    for (int i = 0; !settle_once(chips); i++) {
        if (i > 50) {
            rp::die("the board does not settle (A %04x, D %02x)", a, d);
        }
    }
    if (chips) {
        check_contention();
    }
}

// ---- One cycle ----------------------------------------------------------------

void Machine::cycle() {
    vic.next();
    ba = vic.ba();
    phase1();
    phase2();
    if (cfg.drive) {
        run_drive();
    }
    if (each_cycle) {
        each_cycle();
    }
    cycles++;
    ns_part += cycle_ns;
    const uint64_t whole = (uint64_t)ns_part;
    ns += whole;
    ns_part -= (double)whole;
    cfg.u1401->chip->time_us = ns / 1000u;  // its core 1 looks at it too (bank_vector())
}

// The virtual drive in the supervisor, once per cycle: its loop looks at the
// bus several times in a microsecond.
void Machine::run_drive() {
    rp::Chip *const c = cfg.drive->fw.chip;
    c->time_us = ns / 1000u;
    c->wake_cores();
    uint64_t p = 0;
    const auto set = [&](unsigned g, bool v) { p |= (uint64_t)v << g; };
    set(SV_PIN_RESET_LINE, reset_line());
    set(SV_PIN_SER_ATN, serial_atn);
    set(SV_PIN_SER_CLK, serial_clk);
    set(SV_PIN_SER_DATA, serial_data);
    c->set_pins(p);
    c->settle();
    const uint64_t high = c->out_enable() & c->out_level();
    // U1602 inverts: high pulls the line low.
    ext_clk_low = (high >> (cfg.f.serial_swap ? SV_PIN_SER_DATA_IN : SV_PIN_SER_CLK_IN)) & 1u;
    ext_data_low = (high >> (cfg.f.serial_swap ? SV_PIN_SER_CLK_IN : SV_PIN_SER_DATA_IN)) & 1u;
}

// The VIC-II's half: PHI2 and AEC are low since the end of the last cycle.
void Machine::phase1() {
    const Vic::Fetch f = vic.phi1();
    vic_a = f.addr;
    settle();
    ras = false;
    settle();
    cas = false;
    settle();
    check_vic(f, false);
    vic.got(f, (uint8_t)cfg.f.vic_d(d), colord);
    ras = cas = true;
    settle();
}

void Machine::phase2() {
    const bool steals = vic.takes_phi2();
    Vic::Fetch f = {};
    if (steals) {
        f = vic.phi2();
        vic_a = f.addr;
    }
    cpu_tick();
    aec = !steals;
    settle();
    phi2 = true;
    if (cfg.cias == CiaKind::FIRMWARE && cycles < link_until) {
        // Their core 0 serves the link in this half while SCL is low.
        fw_cia1.chip->wake_cores();
        fw_cia2.chip->wake_cores();
    }
    cpu_d_out = cpu_write && !cpu_port && !cfg.late_write_data;
    settle();
    ras = false;
    cpu_d_out = cpu_write && !cpu_port;
    settle();
    cas = false;
    settle();
    if (steals) {
        if (cpu_running && !cpu_write && !cpu_port && (u.rdy || u.n_buf_oe)) {
            // RDY has to stop its read; else it takes the VIC-II's byte.
            sb.bad_reads++;
            complain("the 6510 reads $%04x in a cycle that the VIC-II has", cpu_a);
        }
        check_vic(f, f.kind == Vic::Fetch::SCREEN);
        vic.got(f, (uint8_t)cfg.f.vic_d(d), colord);
    } else {
        check_cpu();
    }
    end_of_access();
    if (cfg.ends == Config::PHI2_FIRST) {
        phi2 = false;
        settle();
        ras = cas = true;
        settle();
        aec = false;
        settle();
    } else {
        // U301 and the multiplexers follow every edge at once.
        ras = cas = true;
        settle(cfg.ends == Config::CAS_FIRST || cfg.f.cas_early);
        aec = false;
        settle(cfg.f.aec_early);
        if (cfg.write_end_clocks >= 0 && cpu_running && cpu_write && !cpu_port) {
            write_end((unsigned)cfg.write_end_clocks);
        }
        phi2 = false;
        settle();
    }
    cpu_d_out = false;
    cia_clock_all();
}

// The end of a write, with so many PIO clocks of U1401 between the moment its
// state machines see the selects of the VIC-II's address and the last sample of
// D by the CIA controllers and by U1401's core 1 (#314). settle(false) has just
// set the nets.
void Machine::write_end(unsigned clocks) {
    rp::Chip *const m = cfg.u1401->chip;
    m->set_pins(u1401_pins());
    m->clocks(clocks);
    drive_d();
    if (d != cpu_d) {
        write_end_wrong++;
    }
    m->set_pins(u1401_pins());
    m->settle_core1();
    for (int n = 0; n < 2; n++) {
        if (cfg.cias == CiaKind::FIRMWARE && cia_chip(n)) {
            rp::Chip *const c = n ? fw_cia2.chip : fw_cia1.chip;
            c->set_pins(cia_pins(n));
            c->settle();
        }
    }
}

void Machine::cpu_tick() {
    if (!reset_line()) {
        cpu_running = false;
        cpu_a = 0xFFFF;
        cpu_write = cpu_port = false;
        port_ddr = port_data = 0;
        return;
    }
    if (!cpu_running) {
        cpu_running = true;
        cpu_cycles = 0;
        g_pra = g_ddra = 0;
        rdy_seen = true;
        m6502_desc_t desc;
        memset(&desc, 0, sizeof(desc));
        cpu_pins = m6502_init(&cpu, &desc);
    }
    cpu_pins &= ~(M6502_IRQ | M6502_NMI | M6502_RDY);
    if (!irq_n) cpu_pins |= M6502_IRQ;
    if (!nmi_n) cpu_pins |= M6502_NMI;
    if (!rdy_seen) cpu_pins |= M6502_RDY;
    cpu_pins = m6502_tick(&cpu, cpu_pins);
    cpu_a = M6502_GET_ADDR(cpu_pins);
    cpu_write = !(cpu_pins & M6502_RW);
    cpu_d = M6502_GET_DATA(cpu_pins);
    cpu_port = cpu_a < 2;
    cpu_cycles++;
}

// The end of the 6510's half: what each chip takes from the bus.
void Machine::end_of_access() {
    rdy_seen = u.n_buf_oe || u.rdy;
    const bool buf = !u.n_buf_oe;
    if (cpu_running) {
        if (!cpu_write) {
            const uint8_t v = cpu_a == 0 ? port_ddr : cpu_a == 1 ? port_value() : d;
            M6502_SET_DATA(cpu_pins, v);
        }
    }
    if (buf && !u.n_vic) {
        if (!rw) {
            vic.write(vic_reg, (uint8_t)cfg.f.vic_d(d));
        } else if (rdy_seen) {
            vic.read_effects(vic_reg);
        }
    }
    if (buf && !u.n_sid) {
        const unsigned r = a & 0x1Fu;
        if (!rw) {
            if (r == 0x12 && (d & 1) && !(sid[0x12] & 1)) {
                gate_at = cycles;
            }
            sid[r] = d;
        }
    }
    acc3 = (sid[0x12] & 8) ? 0 : (acc3 + (sid[0x0E] | (unsigned)sid[0x0F] << 8)) & 0xFFFFFFu;
    for (int i = 0; i < 3; i++) {
        noise = ((noise << 1) | (((noise >> 22) ^ (noise >> 17)) & 1u)) & 0x7FFFFFu;
    }
    for (int n = 0; n < 2; n++) {
        cia_acc[n] = {cia_sel(n), rw, (uint8_t)(a & 0xFu), d};
    }
    // The 6510's port changes at the end of the cycle.
    if (cpu_running && cpu_write && cpu_port) {
        (cpu_a ? port_data : port_ddr) = cpu_d;
    }
}

// The CIAs of the model: the access and the clock at the fall of PHI2.
void Machine::cia_clock_all() {
    if (cfg.cias == CiaKind::FIRMWARE) {
        return;
    }
    const uint64_t tod_ns = 1000000000u / (cfg.ntsc ? 60 : 50);
    const bool tod = ns >= tod_at;
    if (tod) {
        tod_at += tod_ns;
    }
    for (int n = 0; n < 2; n++) {
        cia_t *const c = &cia[n];
        if (!reset_line() || cfg.f.reset_high_cias) {
            cia_reset(c);
            continue;
        }
        c->cnt_in = c->sp_in = true;
        c->flag_in = n ? true : flag1;
        if (n == 0) {
            c->pa_pins = (uint8_t)(cia_pa_out(c) & ~joy2);
            c->pb_pins = cia_pb_out(c);
            for (unsigned col = 0; keys && col < 8; col++) {
                if (!((c->pa_pins >> col) & 1u)) {
                    c->pb_pins &= (uint8_t)~(keys >> (8 * col));
                }
            }
        } else {
            c->pa_pins = (uint8_t)((cia_pa_out(c) & 0x3Fu) | (serial_clk ? 0x40 : 0) | (serial_data ? 0x80 : 0));
            c->pb_pins = cia_pb_out(c);
        }
        if (cia_acc[n].sel) {
            if (cia_acc[n].rw) {
                cia_read_effects(c, cia_acc[n].reg);
            } else {
                cia_write(c, cia_acc[n].reg, cia_acc[n].d);
            }
        }
        if (tod) {
            cia_tod_tick(c);
        }
        cia_clock(c);
    }
    cia_lines();
}

// ---- The scoreboard -------------------------------------------------------------

void Machine::complain(const char *fmt, ...) {
    if (sb.first.size() > 600) {
        return;
    }
    char text[200];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(text, sizeof(text), fmt, ap);
    va_end(ap);
    char line[260];
    snprintf(line, sizeof(line), "    cycle %llu: %s\n", (unsigned long long)cpu_cycles, text);
    sb.first += line;
}

// The C64's memory map for the 6510, area by area, as the Programmer's
// Reference Guide and the usual tables of the 32 modes give it.
From Machine::cpu_from(uint16_t ad, bool write) const {
    if (ad < 2 && !write) {
        return From::PORT;
    }
    const uint8_t p = port_value();
    const bool lo = p & 1, hi = p & 2, ch = p & 4;
    const bool ultimax = !cfg.game && cfg.exrom, k16 = !cfg.game && !cfg.exrom, k8 = cfg.game && !cfg.exrom;
    const auto io = [&] {
        switch ((ad >> 8) & 0xF) {
        case 0: case 1: case 2: case 3: return From::VIC;
        case 4: case 5: case 6: case 7: return From::SID;
        case 8: case 9: case 10: case 11: return From::COLOR;
        case 12: return From::CIA1;
        case 13: return From::CIA2;
        default: return From::IO;
        }
    };
    const unsigned page = ad >> 12;
    if (ultimax) {
        return page == 0 ? From::RAM : page == 8 || page == 9 ? From::ROML : page == 13 ? io() : page >= 14 ? From::ROMH : From::OPEN;
    }
    if (page == 13 && (lo || hi)) {
        if (ch) {
            return io();
        }
        if (!write && !(k16 && !hi)) {
            return From::CHAR;
        }
    }
    if (write) {
        return From::RAM;
    }
    if ((page == 8 || page == 9) && (k8 || k16) && lo && hi) {
        return From::ROML;
    }
    if (page == 10 || page == 11) {
        if (k16 && hi) {
            return From::ROMH;
        }
        if (!k16 && lo && hi) {
            return From::BASIC;
        }
    }
    if (page >= 14 && hi) {
        return From::KERNAL;
    }
    return From::RAM;
}

int Machine::expected(From f, uint16_t ad) const {
    switch (f) {
    case From::RAM: return g_ram[ad];
    case From::BASIC: return cfg.u1401->rom[C64_ROM_BASIC + (ad & 0x1FFF)];
    case From::KERNAL: return cfg.u1401->rom[C64_ROM_KERNAL + (ad & 0x1FFF)];
    case From::CHAR: return cfg.u1401->rom[C64_ROM_CHAR + (ad & 0xFFF)];
    case From::ROML: return cfg.roml ? cfg.roml[ad & 0x1FFF] : -1;
    case From::ROMH: return cfg.romh ? cfg.romh[ad & 0x1FFF] : -1;
    default: return -1;
    }
}

void Machine::check_cpu() {
    if (!cpu_running || (!cpu_write && !u.n_buf_oe && !u.rdy)) {
        return;  // RDY low: the 6510 reads again. It holds no write.
    }
    const From f = cpu_from(cpu_a, cpu_write);
    if (cpu_write) {
        sb.cpu_writes++;
        if (f == From::RAM) {
            last_write.cycle = cycles;
            last_write.a = cpu_a;
            last_write.old = g_ram[cpu_a];
            g_ram[cpu_a] = cpu_port ? d : cpu_d;  // $00 and $01: whatever is on the bus
        } else if (f == From::COLOR) {
            g_color[cpu_a & 0x3FF] = cpu_d & 0xF;
        } else if (f == From::CIA2 && (cpu_a & 0xD) == 0) {
            ((cpu_a & 2) ? g_ddra : g_pra) = cpu_d;
        }
        for (int i = 0; i < d_drivers; i++) {
            if (strcmp(driver[i].name, "6510")) {
                sb.bad_reads++;
                complain("%s drives D in a write to %04x", driver[i].name, cpu_a);
            }
        }
        return;
    }
    sb.cpu_reads++;
    sb.reads_from[(int)f]++;
    if (f == From::PORT) {
        return;
    }
    const char *who = "nobody";
    uint8_t mask = 0;
    if (d_drivers) {
        who = driver[0].name;
        mask = driver[0].mask;
    }
    const char *want = "U1401";
    uint8_t want_mask = 0xFF;
    switch (f) {
    case From::VIC: want = "VIC-II"; break;
    case From::SID:
        want = cfg.f.no_sid ? "nobody" : "SID";
        want_mask = cfg.f.no_sid ? 0 : 0xFF;
        break;
    case From::CIA1: want = "CIA 1"; break;
    case From::CIA2: want = "CIA 2"; break;
    case From::ROML: want = "ROML"; break;
    case From::ROMH: want = "ROMH"; break;
    case From::OPEN:
    case From::IO: want = "nobody"; want_mask = 0; break;
    case From::COLOR: want_mask = 0x0F; break;
    default: break;
    }
    int v = expected(f, cpu_a);
    uint8_t got = d;
    if (f == From::COLOR) {
        v = g_color[cpu_a & 0x3FF];
        got &= 0x0F;
    }
    if (strcmp(who, want) || mask != want_mask || (v >= 0 && got != v)) {
        sb.bad_reads++;
        complain("the 6510 reads %04x (%s): %02x from %s, expected %02x from %s", cpu_a, from_name(f), got, who,
                 v < 0 ? 0 : v, want);
    }
}

void Machine::check_vic(const Vic::Fetch &f, bool with_colour) {
    if (!cpu_running || f.kind == Vic::Fetch::REFRESH) {
        return;  // before that, U1401 may not be there yet
    }
    const unsigned bank = 3u - ((g_pra | ~g_ddra) & 3u);
    const bool ultimax = !cfg.game && cfg.exrom;
    From from = From::RAM;
    int v = g_ram[bank * 0x4000u + f.addr];
    if (ultimax && (f.addr & 0x3000) == 0x3000) {
        from = From::ROMH;
        v = expected(from, (uint16_t)(0x1000 | (f.addr & 0xFFF)));
    } else if (!ultimax && !(bank & 1) && (f.addr & 0x3000) == 0x1000) {
        from = From::CHAR;
        v = expected(from, f.addr);
    }
    sb.vic_fetches++;
    sb.fetches_from[bank][(int)from]++;
    const char *const want = from == From::ROMH ? "ROMH" : "U1401";
    const char *const who = d_drivers ? driver[0].name : "nobody";
    if (from == From::RAM && d != v && d == last_write.old && last_write.a == bank * 0x4000u + f.addr &&
        last_write.cycle + 1 == cycles) {
        sb.stale_fetches++;
    } else if (d != v || strcmp(who, want)) {
        sb.bad_fetches++;
        complain("the VIC-II reads %04x in bank %u (%s): %02x from %s, expected %02x", f.addr, bank, from_name(from), d,
                 who, v);
    }
    if (with_colour) {
        sb.colours++;
        const uint8_t c = g_color[f.addr & 0x3FF];
        if (colord != c) {
            sb.bad_colours++;
            complain("the VIC-II reads colour %x for %04x, expected %x", colord, f.addr, c);
        }
    }
}

unsigned Machine::compare_memory(std::string *what) const {
    unsigned n = 0;
    const auto differ = [&](const char *kind, unsigned ad, unsigned have, unsigned want) {
        if (n++ < 4 && what) {
            char t[100];
            snprintf(t, sizeof(t), "    %s %04x: U1401 has %02x, expected %02x\n", kind, ad, have, want);
            *what += t;
        }
    };
    for (unsigned i = 0; i < 65536; i++) {
        if (cfg.u1401->ram[i] != g_ram[i]) {
            differ("RAM", i, cfg.u1401->ram[i], g_ram[i]);
        }
    }
    for (unsigned i = 0; i < 1024; i++) {
        if (cfg.u1401->color[i] != g_color[i]) {
            differ("colour RAM", 0xD800 + i, cfg.u1401->color[i], g_color[i]);
        }
    }
    return n;
}
