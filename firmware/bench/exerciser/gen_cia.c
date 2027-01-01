// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// CIA mode of the exerciser (#182): plays the 6510 towards a CIA controller
// (firmware/cia, bench build) and checks it, cycle by cycle, against its own
// copy of the 6526 model (Compact64Cia).
//
// The accesses come from a 6502 core running random programs (cia_cpu.c,
// `cia_cpu 1`, the default), so that they follow what a real 6510 can do,
// or, as a stress test, are random in every cycle (`cia_cpu 0`): reads
// straight after writes, which no 6510 makes.
//
// A cycle is PHI2 low (phi1), then PHI2 high (phi2). In phi1 the exerciser
// sets A0 to A3 and R/~W, then ~CS for an access, and precharges D to the
// inverse of the expected value before a read; in phi2 it drives D for a
// write. Its inputs to the CIA (~FLAG, the bench TOD pin, ~RESET, and CNT
// and SP in some batches) change in phi1, so the DUT samples them when PHI2
// rises as the model sees them. Every cycle has one sample at the 6510's latch
// point: D for a read, and ~IRQ, which must show the model's interrupt
// output after the previous cycle. With `cia_ports 1` the sample also checks
// the output pins, which must show what the model drives after the previous
// cycle.
//
// CNT and SP are outputs of the CIA in the serial port's output mode (CRA bit
// 6), so only one side may drive them. In `cia_serial` percent of the batches
// the exerciser does, with random edges and data, and takes bit 6 out of what
// the program writes to CRA. In the others it lets go: the program switches
// the CIA's direction as it likes, the sample checks both lines, and the CIA
// sees its own CNT. Every batch ends with ~RESET low, so that the CIA has let
// go before the exerciser may drive them.
//
// With `cia_drive`, CIA 2's batches may run a fast loader instead, against
// a disk drive on CLK and DATA (cia_drive.h), whose lines also follow the
// C64's own pulls on the serial bus.
//
// The DUT and the model step in the same order each cycle: inputs, the
// access (a write, or the side effects of a read), the TOD edge, the clock.

#include "gen_int.h"

#include "cia_cpu.h"
#include "cia_drive.h"
#include "matrix_ref.h"

#include <string.h>

#include <c64bus_bench.h>
#include <c64cia_pins.h>
#include <cia6526.h>
#include <pico/time.h>

#define CB(g) (1ull << (g))
#define CM_A (0xFull << CIA_GPIO_A0)
#define CM_CNT CB(CIA_GPIO_CNT)
#define CM_SP CB(CIA_GPIO_SP)
#define CM_TOD CB(CIA_GPIO_TOD_BENCH)
#define CM_RESET CB(CIA_GPIO_RESET)
#define CM_FLAG CB(CIA_GPIO_FLAG)
#define CM_PHI2 CB(CIA_GPIO_PHI2)
#define CM_RW CB(CIA_GPIO_RW)
#define CM_CS CB(CIA_GPIO_CS)

// ~IRQ in the second sampler's word (GPIO16 to GPIO47 in CIA mode).
#define RX1_IRQ (CIA_GPIO_IRQ - 16)

#define RESET_CYCLES 3

static cia_t model;

// The 6502 core and its 64 KB of memory (cia_cpu.c).
static uint32_t cpu_mem[CIA_CPU_BYTES / 4u];
static cia_cpu_t *const cpu = (cia_cpu_t *)cpu_mem;

static uint64_t cia_idle_pins(void) {
    return CM_CNT | CM_SP | CM_RESET | CM_FLAG | CM_RW | CM_CS;  // PHI2 low
}

// The ports' pins (c64cia_pins.h), per bit, 0 for none. Every line is open
// drain with a pull-up here.
static const uint8_t port_gpio[2][16] = {
    {34, 32, 31, 30, 33, 0, CIA1_GPIO_PA6, CIA1_GPIO_PA7, 39, 37, 36, 35, 38, 0, 0, 0},
    {CIA2_GPIO_VA14N, CIA2_GPIO_VA15N, CIA2_GPIO_PA2, 0, 0, 0, CIA2_GPIO_CLK_IN, CIA2_GPIO_DATA_IN,
     27, 28, 29, 30, 31, 32, 33, 34},
};
// Bits that read their pin whatever the port drives: CIA 2's CLK and DATA
// inputs, whose outputs are other pins.
static const uint16_t port_input_only[2] = {0, 0x00C0};

// The output pins in exp_o and mask_o: GPIO12 to GPIO43.
#define OUT_BASE 12
#define OUT_BIT(g) (1u << ((g) - OUT_BASE))
#define OUT_PC OUT_BIT(CIA2_GPIO_PC)
#define OUT_SP (OUT_BIT(CIA_GPIO_CNT) | OUT_BIT(CIA_GPIO_SP))
#define OUT_SERIAL (OUT_BIT(CIA2_GPIO_ATN_OUT) | OUT_BIT(CIA2_GPIO_CLK_OUT) | OUT_BIT(CIA2_GPIO_DATA_OUT))
#define OUT_BANK (OUT_BIT(CIA2_GPIO_VA14N) | OUT_BIT(CIA2_GPIO_VA15N))

static uint32_t pc_cycle;     // last cycle with an access to PRB
static bool pc_seen;          // there was one in this batch

static bool serial_driven;    // the exerciser drives CNT and SP in this batch
static uint32_t serial_rng;   // for them alone, so that the program stays the same
static uint32_t cnt_span, cnt_left;  // most cycles between CNT edges, and until the next one
static bool cnt_level, sp_level;

static uint16_t port_pulled;         // bits whose line the exerciser holds low in this batch
static uint16_t port_out;            // what the CIA pulls low (0), as of the last cycle
static uint16_t port_lines;          // the levels on the lines in this cycle
static uint16_t port_settled;        // lines whose level can be checked in this cycle
static uint32_t port_released[16];   // cycle in which the bit's line was last released

// Port lines on GPIO32 to GPIO39 that change during the batch (engine.c's
// ex_set_dyn()): with cia_pins, lines the exerciser pulls low and releases
// at random, one change at a time; in a drive batch (cia_drive), CIA 2's CLK
// and DATA inputs, which follow the serial bus. A read must see a change
// made cia_pin_setup ns (the 6526's port setup time, T_PS, 300 ns) or more
// before PHI2 rises; a change after that and before PHI2 falls may or may
// not be seen, so those bits are not checked. An open-drain line that is
// released rises on the pull-up alone, so its level is not known for
// cia_settle ns after the release either. The bus lines are inputs of the
// DUT alone, so the exerciser drives them push-pull, as fast as the bus's
// own pull-ups (1 kOhm).
#define DYN_HIST 8u
static uint16_t dyn_bits;            // port bits whose lines change in this batch
static uint16_t dyn_rand;            // ... at random (cia_pins)
static uint16_t dyn_pp;              // ... driven push-pull
static uint64_t dyn_gpios;           // ... their GPIOs
static uint64_t dyn_first;           // ... those pulled low when the batch starts
static uint16_t dyn_pulled;          // pulled low now (after the last change)
static uint16_t dyn_start;           // ... when the batch starts
// Each bit's last changes: tick, pulled low after it, and from when to when
// the level is not known.
static uint32_t dyn_t[16][DYN_HIST], dyn_from[16][DYN_HIST], dyn_to[16][DYN_HIST];
static bool dyn_low[16][DYN_HIST];
static uint32_t dyn_n[16];
static uint32_t dyn_rng;             // for them alone, so that the program stays the same

// cia_drive: the drive on CIA 2's serial bus in this batch, and its protocol.
static bool drive_on;
static cia_drive_t drive;
static cia_drive_proto_t drive_proto;
static uint32_t drive_bus;           // ticks from the end of a cycle to the C64's change on the bus
#define DRIVE_BITS 0x00C0u           // CIA 2's PA6 (CLK in) and PA7 (DATA in)

// CIA 1's keys, as the DUT has them (`keys`), with cia_ports.
static uint64_t port_keys(void) {
    if (p->cia_unit == 2) {
        return 0;
    }
    return (uint64_t)(uint32_t)p->cia_keys_lo | ((uint64_t)(uint32_t)p->cia_keys_hi << 32);
}

// With cia_ports: which lines the exerciser pulls low in this batch, as a
// joystick does: none in half of the batches, else a random quarter. Taken
// from the seed alone, so that the traffic stays the same.
static uint64_t ports_begin(uint32_t seed) {
    const unsigned u = p->cia_unit == 2;
    uint64_t pulls = 0;
    port_pulled = 0;
    if (p->cia_ports) {
        const uint32_t h = c64bench_hash32(seed ^ 0x504F5254u);
        const uint32_t h2 = c64bench_hash32(h);
        port_pulled = (h & 0x10000u) ? (uint16_t)(h2 & (h2 >> 16)) : 0;
    }
    for (unsigned i = 0; i < 16; i++) {
        if (!port_gpio[u][i]) {
            port_pulled &= (uint16_t)~(1u << i);
        } else if (port_pulled & (1u << i)) {
            pulls |= 1ull << port_gpio[u][i];
        }
        port_released[i] = RESET_CYCLES;
    }
    port_out = 0xFFFF;
    pc_seen = false;

    dyn_bits = dyn_rand = dyn_pp = 0;
    dyn_gpios = dyn_first = 0;
    dyn_rng = c64bench_hash32(seed ^ 0x44594E31u) | 1u;
    // The drive's lines start as the bus is after a reset: the CIA's port A
    // inputs pull CLK and DATA low through U1602, and the drive is busy.
    const uint16_t drive_bits = drive_on ? DRIVE_BITS : 0;
    const uint16_t drive_low = drive_bits;
    for (unsigned i = 0; i < 16; i++) {
        const uint16_t bit = (uint16_t)(1u << i);
        const uint64_t g = 1ull << port_gpio[u][i];
        if (!port_gpio[u][i] || !(g & EX_DYN_PINS)) {
            continue;
        }
        if (drive_bits & bit) {
            dyn_bits |= bit;
            dyn_pp |= bit;
            port_pulled = (uint16_t)((port_pulled & ~bit) | (drive_low & bit));
        } else if (p->cia_ports && p->cia_pins > 0) {
            dyn_bits |= bit;
            dyn_rand |= bit;
        } else {
            continue;
        }
        dyn_gpios |= g;
        if (port_pulled & bit) {
            dyn_first |= g;
        }
    }
    pulls &= ~dyn_gpios;
    w1_pp = 0;
    for (unsigned i = 0; i < 16; i++) {
        if (dyn_pp & (1u << i)) {
            w1_pp |= 1ull << port_gpio[u][i];
        }
    }
    dyn_pulled = dyn_start = port_pulled & dyn_bits;
    port_pulled &= (uint16_t)~dyn_bits;
    for (unsigned i = 0; i < 16; i++) {
        dyn_n[i] = 0;
    }
    return pulls;
}

// Line i (a bit of dyn_bits) pulled low (or released) at tick t.
static void dyn_change(unsigned i, uint32_t t, bool pull) {
    const uint16_t bit = (uint16_t)(1u << i);
    const unsigned u = p->cia_unit == 2;
    const uint64_t g = 1ull << port_gpio[u][i];
    w_set(t, g, pull ? g : 0);
    dyn_pulled = (uint16_t)(pull ? (dyn_pulled | bit) : (dyn_pulled & ~bit));
    // Not known: around a change, as the exerciser drives the line; from the
    // release of an open-drain line until the pull-up has raised it, or
    // until the next pull.
    const uint32_t m = DL(0, 20);
    if (pull && dyn_n[i]) {
        const unsigned j = (dyn_n[i] - 1u) % DYN_HIST;
        if ((int32_t)(dyn_to[i][j] - (t + m)) > 0) {
            dyn_to[i][j] = t + m;
        }
    }
    const unsigned k = dyn_n[i]++ % DYN_HIST;
    dyn_t[i][k] = t;
    dyn_low[i][k] = pull;
    dyn_from[i][k] = t - m;
    dyn_to[i][k] = (pull || (dyn_pp & bit)) ? t + m : DL(t, p->cia_settle);
}

// cia_pins: in cycle c (s0 to s2, PHI2 rises at s1), perhaps pulls one of
// the lines low or releases it.
static void dyn_step(uint32_t s0, uint32_t s1, uint32_t s2) {
    if (!dyn_rand) {
        return;
    }
    dyn_rng = c64bench_hash32(dyn_rng);
    if ((int32_t)(dyn_rng % 100u) >= p->cia_pins) {
        return;
    }
    // The line: the n-th of dyn_rand.
    unsigned n = (dyn_rng >> 8) % (unsigned)__builtin_popcount(dyn_rand), i = 0;
    for (;; i++) {
        if ((dyn_rand & (1u << i)) && n-- == 0) {
            break;
        }
    }
    uint32_t t;
    if (p->cia_pin_at >= 0) {
        t = DL(s1, -p->cia_pin_at);
        if ((int32_t)(t - s0) < 0) {
            t = s0;
        }
    } else {
        t = s0 + (c64bench_hash32(dyn_rng) % (s2 - s0));
    }
    dyn_change(i, t, !(dyn_pulled & (1u << i)));
}

// The lines pulled low at tick t: as after the last change not after t.
static uint16_t dyn_at_tick(uint32_t t) {
    uint16_t v = 0;
    for (uint16_t b = dyn_bits; b; b &= (uint16_t)(b - 1u)) {
        const unsigned i = (unsigned)__builtin_ctz(b);
        const uint32_t n = dyn_n[i];
        const uint32_t kept = n < DYN_HIST ? n : DYN_HIST;
        // Before the oldest change kept (each change flips the line).
        bool low = n > DYN_HIST ? !dyn_low[i][(n - kept) % DYN_HIST] : (dyn_start & (1u << i)) != 0;
        for (uint32_t k = 0; k < kept; k++) {
            const unsigned j = (n - 1u - k) % DYN_HIST;
            if ((int32_t)(dyn_t[i][j] - t) <= 0) {
                low = dyn_low[i][j];
                break;
            }
        }
        v |= low ? (uint16_t)(1u << i) : 0;
    }
    return v;
}

// The lines whose level is not known at some time from t0 to t1.
static uint16_t dyn_unknown(uint32_t t0, uint32_t t1) {
    uint16_t v = 0;
    for (uint16_t b = dyn_bits; b; b &= (uint16_t)(b - 1u)) {
        const unsigned i = (unsigned)__builtin_ctz(b);
        for (uint32_t n = dyn_n[i], k = 0; k < DYN_HIST && k < n; k++) {
            const unsigned j = (n - 1u - k) % DYN_HIST;
            if ((int32_t)(dyn_from[i][j] - t1) <= 0 && (int32_t)(dyn_to[i][j] - t0) >= 0) {
                v |= (uint16_t)(1u << i);
                break;
            }
        }
    }
    return v;
}

// cia_drive: the C64's pulls on the bus after the previous cycle, from
// drive_bus after its end (s0) on, then the drive's changes of CLK and DATA
// up to the end of this cycle's checks.
static void drive_step(uint32_t s0, uint32_t s2) {
    cia_drive_c64(&drive, s0 + drive_bus, cia_bus_pulls(cia_pa_out(&model)));
    uint32_t t;
    uint8_t low;
    uint8_t was = cia_drive_low(&drive);
    while (cia_drive_next(&drive, DL(s2, 21), &t, &low)) {
        if ((low ^ was) & CIA_BUS_CLK) {
            dyn_change(6, t, low & CIA_BUS_CLK);
        }
        if ((low ^ was) & CIA_BUS_DATA) {
            dyn_change(7, t, low & CIA_BUS_DATA);
        }
        was = low;
    }
}

// The levels on the pins for the read in cycle c, from what the ports drive.
// Returns the bits to check: not those of a line released less than
// cia_settle ns ago, which the pull-ups may not have raised yet.
//
// CIA 1 with keys: the CIA pulls low what its outputs and the keys pull low
// (a key joins a column to a row, matrix_ref.h), and reads what the outputs,
// the keys and the exerciser's pulls (the joysticks) do. A line not yet
// risen can make other bits read low through the keys: those are not
// checked either.
//
// cia_pins: reads see the lines as they were cia_pin_setup ns before PHI2
// rises (s1) and do not check lines that changed from then until PHI2 falls
// (s2); the output pins are checked as the lines are at the sample (t_s).
static uint16_t ports_step(uint32_t c, uint32_t s1, uint32_t s2, uint32_t t_s) {
    const unsigned u = p->cia_unit == 2;
    const uint64_t keys = port_keys();
    const uint16_t ports = (uint16_t)(cia_pa_out(&model) | (cia_pb_out(&model) << 8));
    const uint16_t out = keys ? ex_matrix_lines(keys, ports) : ports;
    const uint16_t released = out & (uint16_t)~port_out;
    const float cycle_ns = 2.0f * (float)p->half_ns * ks / kd;
    uint16_t check = 0xFFFF;
    port_out = out;
    for (unsigned i = 0; i < 16; i++) {
        if (!port_gpio[u][i]) {
            continue;
        }
        if (released & (1u << i)) {
            port_released[i] = c;
        }
        if ((float)(c - port_released[i]) * cycle_ns < (float)p->cia_settle) {
            check &= (uint16_t)~(1u << i);
        }
    }
    // The exerciser's pulls: at the read's setup point, and at the sample.
    const uint32_t t_ps = DL(s1, -p->cia_pin_setup);
    const uint16_t pulled = port_pulled | dyn_at_tick(t_ps);
    const uint16_t unknown = dyn_unknown(t_ps, DL(s2, 20));
    port_lines = (uint16_t)((out | port_input_only[u]) & ~(port_pulled | dyn_at_tick(t_s)));
    port_settled = (uint16_t)(check & ~dyn_unknown(t_s, t_s));
    uint16_t pins_now = (uint16_t)((out | port_input_only[u]) & ~pulled);
    if (keys) {
        // Bits that read the same at both extremes: the lines not yet
        // risen and the changing ones still low, or all of them high.
        pins_now = ex_matrix_lines(keys, ports & (uint16_t)~pulled);
        check = (uint16_t)~(ex_matrix_lines(keys, ports & (uint16_t)~(pulled & ~unknown)) ^
                            ex_matrix_lines(keys, ports & (uint16_t)~(pulled | unknown) & check));
    } else {
        check &= (uint16_t)~unknown;
    }
    model.pa_pins = (uint8_t)pins_now;
    model.pb_pins = (uint8_t)(pins_now >> 8);
    return check;
}

// The levels on the output pins in cycle c, after ports_step().
static void outputs_step(uint32_t c, rec_t *r) {
    const unsigned u = p->cia_unit == 2;
    for (unsigned i = 0; i < 16; i++) {
        if (port_gpio[u][i] && (port_settled & ~port_input_only[u] & (1u << i))) {
            r->mask_o |= OUT_BIT(port_gpio[u][i]);
            r->exp_o |= (port_lines & (1u << i)) ? OUT_BIT(port_gpio[u][i]) : 0;
        }
    }
    if (!u) {
        return;  // CIA 1's ~PC is not connected
    }
    // Serial bus, through the inverting driver U1602: a high PA3 to PA5 pulls
    // ATN, CLK and DATA low, and so does PA6 or PA7 as an output set to low.
    const unsigned pa = port_out & 0xFFu;
    r->mask_o |= OUT_SERIAL;
    r->exp_o |= (pa & 0x08u) ? OUT_BIT(CIA2_GPIO_ATN_OUT) : 0;
    r->exp_o |= ((pa & 0x10u) || !(pa & 0x40u)) ? OUT_BIT(CIA2_GPIO_CLK_OUT) : 0;
    r->exp_o |= ((pa & 0x20u) || !(pa & 0x80u)) ? OUT_BIT(CIA2_GPIO_DATA_OUT) : 0;
    // ~PC: low in the cycle after an access to PRB, then released.
    const float cycle_ns = 2.0f * (float)p->half_ns * ks / kd;
    if (pc_seen && c == pc_cycle + 1) {
        r->mask_o |= OUT_PC;
    } else if (!pc_seen || (float)(c - pc_cycle - 2) * cycle_ns >= (float)p->cia_settle) {
        r->mask_o |= OUT_PC;
        r->exp_o |= OUT_PC;
    }
}

// Who drives CNT and SP in this batch, from the seed alone.
static void serial_begin(uint32_t seed) {
    serial_rng = c64bench_hash32(seed ^ 0x53455249u);
    serial_driven = (int32_t)(serial_rng % 100u) < p->cia_serial;
    static const uint8_t spans[4] = {1, 4, 16, 64};
    cnt_span = spans[(serial_rng >> 16) & 3u];
    cnt_left = RESET_CYCLES + 2;
    cnt_level = sp_level = true;
}

// The levels on CNT and SP in the next cycle. Edges are at least two cycles
// apart.
static void serial_step(bool in_reset) {
    if (in_reset) {
        cnt_level = sp_level = true;
    } else if (!serial_driven) {
        // As the CIA left them after the previous cycle; pulled up when it
        // does not drive them.
        cnt_level = model.cnt_out;
        sp_level = !(model.ta.cr & 0x40u) || model.sp_out;
    } else {
        serial_rng = c64bench_hash32(serial_rng);
        sp_level = serial_rng & 1u;
        if (--cnt_left == 0) {
            cnt_level = !cnt_level;
            cnt_left = p->cia_cnt > 0 ? (uint32_t)p->cia_cnt : 2u + (serial_rng >> 8) % cnt_span;
        }
    }
}

void ex_cia_go_idle(void) {
    ex_set_serial(false);
    ex_set_dyn(0, 0, 0);
    ex_set_pulls(0);
    ex_set_idle(cia_idle_pins());
}

static uint8_t check_of(unsigned reg) {
    switch (reg) {
    case CIA_PRA:
    case CIA_PRB:
        return CK_CIA_PORT;
    case CIA_TALO:
    case CIA_TAHI:
    case CIA_TBLO:
    case CIA_TBHI:
        return CK_CIA_TIMER;
    case CIA_TOD10:
    case CIA_TODSEC:
    case CIA_TODMIN:
    case CIA_TODHR:
        return CK_CIA_TOD;
    case CIA_ICR:
        return CK_CIA_ICR;
    default:
        return CK_CIA_REG;
    }
}

// A value to write: timer latches mostly small, so that the timers
// underflow often in a batch.
static uint8_t write_value(unsigned reg) {
    const uint32_t r = rnd();
    switch (reg) {
    case CIA_TALO:
    case CIA_TBLO:
        return (r & 3u) ? (uint8_t)((r >> 8) & 0x1Fu) : (uint8_t)(r >> 16);
    case CIA_TAHI:
    case CIA_TBHI:
        return (r & 7u) ? 0 : (uint8_t)((r >> 8) & 3u);
    default:
        return (uint8_t)(r >> 8);
    }
}

enum { A_IDLE, A_READ, A_WRITE };

static int pick_access(void) {
    const int32_t w[3] = {p->cia_w_idle > 0 ? p->cia_w_idle : 0, p->cia_w_read > 0 ? p->cia_w_read : 0,
                          p->cia_w_write > 0 ? p->cia_w_write : 0};
    const int32_t total = w[0] + w[1] + w[2];
    if (total <= 0) {
        return A_IDLE;
    }
    int32_t x = (int32_t)(rnd() % (uint32_t)total);
    for (int i = 0; i < 3; i++) {
        if (x < w[i]) {
            return i;
        }
        x -= w[i];
    }
    return A_IDLE;
}

// One cycle from s0 (PHI2 falls, phi1 starts) to s2 (the next fall).
static void gen_cycle(uint32_t s0, uint32_t s1, uint32_t s2, uint32_t c, bool in_reset) {
    // Inputs as they will be at the end of this cycle.
    const bool tod = p->cia_tod > 0 && (c % (uint32_t)p->cia_tod) == 0;
    const bool flag_low = p->cia_flag > 0 && (c % (uint32_t)p->cia_flag) == 0;
    serial_step(in_reset);
    if (drive_on) {
        drive_step(s0, s2);
    }
    const uint32_t mid1 = DL(s0, 150);
    w_set(mid1, CM_TOD | CM_FLAG | CM_RESET,
          (tod ? CM_TOD : 0) | (flag_low ? 0 : CM_FLAG) | (in_reset ? 0 : CM_RESET));
    if (serial_driven) {
        w_set(mid1, CM_CNT | CM_SP, (cnt_level ? CM_CNT : 0) | (sp_level ? CM_SP : 0));
    }

    w_set(s1, CM_PHI2, CM_PHI2);
    w_set(s2, CM_PHI2, 0);

    // ~CS and the address. cia_cs_at < 0 (as before #247): ~CS released
    // shortly after the previous cycle, the address t_addr into phase 1
    // and ~CS t_pla later. Else as on the board: in phase 1 the VIC-II has
    // the bus, so A0 to A3 carry its address (random here) and R/~W is
    // high; the 6510 drives them once AEC is high, t_pla before ~CS falls
    // cia_cs_at ns after PHI2 rises, and ~CS rises again cia_cs_off ns
    // after PHI2 falls, when AEC falls.
    const bool board_cs = p->cia_cs_at >= 0;
    w_set(DL(s0, 10), CM_CS, CM_CS);
    if (board_cs) {
        w_set(DL(s0, 30), CM_A | CM_RW, ((uint64_t)(c64bench_hash32(c ^ 0x56494341u) & 0xFu) << CIA_GPIO_A0) | CM_RW);
    }
    int acc;
    unsigned reg;
    uint8_t wvalue = 0;
    bool rw = true;
    if (p->cia_cpu) {
        // The core's cycle: A0 to A3 and R/~W from its address bus while it
        // has the bus, ~CS where it addresses the CIA.
        const cia_cpu_bus_t b = cia_cpu_cycle(cpu);
        reg = b.addr & 0xFu;
        rw = !b.aec || b.rw;
        acc = (b.cia && !in_reset) ? (b.rw ? A_READ : A_WRITE) : A_IDLE;
        wvalue = b.data;
    } else {
        acc = in_reset ? A_IDLE : pick_access();
        reg = rnd() & 0xFu;
        rw = acc != A_WRITE;
        wvalue = write_value(reg);
    }
    if (serial_driven && reg == CIA_CRA) {
        wvalue &= (uint8_t)~0x40u;  // the CIA must not drive CNT and SP
    }
    const uint32_t t_a = board_cs ? DL(s1, p->cia_cs_at - p->t_pla) : SC(s0, p->t_addr);
    w_set(t_a, CM_A | CM_RW, ((uint64_t)reg << CIA_GPIO_A0) | (rw ? CM_RW : 0));
    if (acc != A_IDLE) {
        w_set(DL(t_a, p->t_pla), CM_CS, 0);
        if (board_cs) {
            w_set(DL(s2, p->cia_cs_off), CM_CS, CM_CS);
        }
    }

    rec_t r = {.check = CK_CIA_IRQ, .addr = (uint16_t)reg, .cycle = c};
    model.cnt_in = cnt_level;
    model.sp_in = sp_level;
    model.flag_in = !flag_low;
    if (in_reset) {
        cia_reset(&model);
        if (p->cia_cpu) {
            cia_cpu_set_irq(cpu, false);
        }
        return;  // no checks while ~RESET is low
    }
    r.exp_c = cia_irq(&model) ? 0 : 1;  // ~IRQ: low while active
    r.mask_c = 1;

    const uint32_t t_s = p->sample_mode ? DL(s1, p->sample_off) : SC(s2, -p->t_setup);
    if (p->cia_ports) {
        dyn_step(s0, s1, s2);
    }
    const uint16_t port_check = p->cia_ports ? ports_step(c, s1, s2, t_s) : 0;
    if (p->cia_ports) {
        outputs_step(c, &r);
        if (!serial_driven) {
            r.mask_o |= OUT_SP;
            r.exp_o |= (cnt_level ? OUT_BIT(CIA_GPIO_CNT) : 0) | (sp_level ? OUT_BIT(CIA_GPIO_SP) : 0);
        }
    }
    if (acc != A_IDLE && reg == CIA_PRB) {
        pc_cycle = c;
        pc_seen = true;
    }
    if (acc == A_READ) {
        const uint8_t v = cia_peek(&model, reg);
        if (p->cia_cpu) {
            cia_cpu_read_data(cpu, v);
        }
        r.check = check_of(reg);
        r.exp_d = v;
        r.mask_d = r.check != CK_CIA_PORT ? 0xFF : (uint8_t)(reg == CIA_PRA ? port_check : port_check >> 8);
        // Precharge D to the inverse in phi1, released before PHI2 rises.
        const uint32_t pre = DL(s0, p->t_pre_start);
        const uint32_t pre_end = DL(s1, -p->t_pre_end);
        if ((int32_t)(pre_end - pre) >= 8 && (int32_t)(pre - (d_end + 4)) >= 0) {
            d_set(pre, (uint8_t)~v, 0xFF, 0xFF);
            d_set(pre_end, 0, 0, 0xFF);
        }
        cia_read_effects(&model, reg);
    } else if (acc == A_WRITE) {
        const uint8_t v = wvalue;
        d_set(SC(s1, p->t_dv), v, 0xFF, 0xFF);
        d_set(DL(s2, p->t_dhold), 0, 0, 0xFF);
        cia_write(&model, reg, v);
    }
    // The DUT sees a TOD edge when the pin is high in this cycle's sample
    // and was low in the last one; the pin goes low again next cycle.
    if (tod) {
        cia_tod_tick(&model);
    }
    cia_clock(&model);
    if (p->cia_cpu) {
        cia_cpu_set_irq(cpu, cia_irq(&model));
    }

    sample(t_s, &r);
}

static uint32_t build_cia_batch(uint32_t seed, ex_lists_t *l, uint64_t *first, uint64_t *pulls) {
    drive_on = p->cia_cpu && p->cia_unit == 2 && p->cia_ports &&
               (int32_t)(c64bench_hash32(seed ^ 0x44524956u) % 100u) < p->cia_drive;
    *pulls = ports_begin(seed);
    serial_begin(seed);
    rng = c64bench_hash32(seed) | 1u;
    *first = (cia_idle_pins() & ~CM_RESET) | dyn_first;
    lists_begin(seed, *first);
    rng = c64bench_hash32(seed) | 1u;
    cia_init(&model, p->cia_model ? CIA_MODEL_8521 : CIA_MODEL_6526);
    const uint32_t t0 = DL(0, 2000);
    if (drive_on) {
        // The drive's 1 MHz scales with `speed`, as the C64's cycles do, so
        // that the protocol works at every speed; the bus delay does not.
        const float period = 1000.0f * ks;
        drive_bus = DL(0, p->cia_bus_ns);
        cia_drive_proto(c64bench_hash32(seed ^ 0x50524F54u), 2.0f * (float)p->half_ns / 1000.0f,
                        (float)drive_bus / period, &drive_proto);
        const uint32_t phase = c64bench_hash32(seed ^ 0x50484153u) % (uint32_t)lroundf(period);
        cia_drive_init(&drive, &drive_proto, seed, t0 + phase, period, cia_bus_pulls(cia_pa_out(&model)));
    }
    if (p->cia_cpu) {
        const cia_cpu_cfg_t cfg = {.unit = p->cia_unit == 2 ? 2u : 1u,
                                   .cia_pct = (unsigned)(p->cia_cpu_pct < 0 ? 0 : p->cia_cpu_pct),
                                   .badlines = p->cia_rdy != 0, .sprites = p->cia_rdy != 0,
                                   .poll = (int32_t)(seed % 100u) < p->cia_poll,
                                   .serial = (int32_t)((serial_rng >> 8) % 100u) < p->cia_poll_serial,
                                   .poll_min = (uint8_t)(p->cia_poll_min < 0 ? 0 : p->cia_poll_min > 194 ? 194 : p->cia_poll_min),
                                   .drive = drive_on, .proto = drive_proto};
        cia_cpu_init(cpu, &cfg, seed);
    }

    const float half = (float)p->half_ns * ks;
    uint32_t c = 0, end = (uint32_t)p->cycles;  // then RESET_CYCLES with ~RESET low
    for (; c < end + RESET_CYCLES; c++) {
        if (c < end && (full || l_w0.n + 32 > l_w0.cap || l_w1.n + 8 > l_w1.cap || l_d.n + 16 > l_d.cap ||
                          s_n + 4 > EX_S_WORDS)) {
            end = c;
        }
        const uint32_t s0 = t0 + (uint32_t)lroundf((float)(2 * c) * half);
        const uint32_t s1 = t0 + (uint32_t)lroundf((float)(2 * c + 1) * half);
        const uint32_t s2 = t0 + (uint32_t)lroundf((float)(2 * c + 2) * half);
        gen_cycle(s0, s1, s2, c, c < RESET_CYCLES || c >= end);
        q_flush(s1);
    }
    const uint32_t t_end = t0 + (uint32_t)lroundf((float)(2 * c) * half) + DL(0, 300);
    w_set(t_end, CM_CS | CM_RW | CM_TOD | CM_FLAG | CM_CNT | CM_SP, CM_CS | CM_RW | CM_FLAG | CM_CNT | CM_SP);
    d_set(t_end, 0, 0, 0xFF);
    lists_end(t_end, l);
    return end;
}

// The output pins in sample i. A group counts the samples right after a
// change that can be seen, so err / n is the part of the changes that came
// after the sample point.
static bool check_outputs(uint32_t i, uint32_t got, ex_stats_t *st, uint8_t *check) {
    const rec_t *r = &recs[i];
    const uint32_t serial = p->cia_unit == 2 ? OUT_SERIAL : 0;
    const uint32_t bank = p->cia_unit == 2 ? OUT_BANK : 0;
    const uint32_t groups[] = {~(serial | OUT_PC | OUT_SP | bank), serial, OUT_PC, OUT_SP, bank};
    const uint32_t changed = i ? recs[i - 1].mask_o & r->mask_o & (recs[i - 1].exp_o ^ r->exp_o) : 0;
    const uint32_t wrong = (got ^ r->exp_o) & r->mask_o;
    for (unsigned g = 0; g < 5; g++) {
        st->n[CK_CIA_OUT + g] += (changed & groups[g]) != 0;
        if (wrong & groups[g]) {
            st->err[CK_CIA_OUT + g]++;
            *check = (uint8_t)(CK_CIA_OUT + g);
        }
    }
    return wrong != 0;
}

static void check_cia_batch(uint32_t batch, ex_stats_t *st) {
    for (uint32_t i = 0; i < n_recs; i++) {
        const rec_t *r = &recs[i];
        if (r->check == EX_TRACE_EXTRA) {
            continue;
        }
        const uint8_t got_d = (uint8_t)(ex_rx0[i] & 0xFFu);
        const uint8_t got_c = (uint8_t)((ex_rx1[i] >> RX1_IRQ) & 1u);
        const bool bad_d = ((got_d ^ r->exp_d) & r->mask_d) != 0;
        const bool bad_c = ((got_c ^ r->exp_c) & r->mask_c) != 0;
        const uint32_t got_o = ((ex_rx0[i] & 0xFFFFu) >> OUT_BASE) | (ex_rx1[i] << (16 - OUT_BASE));
        uint8_t check_o = 0;
        const bool bad_o = check_outputs(i, got_o, st, &check_o);
        st->samples++;
        if (r->check != CK_CIA_IRQ) {
            st->n[r->check]++;
            st->err[r->check] += bad_d;
        }
        st->n[CK_CIA_IRQ]++;
        st->err[CK_CIA_IRQ] += bad_c;
        if (bad_d || bad_c || bad_o) {
            st->errors++;
            if (ex_failure_count < EX_MAX_FAILURES) {
                ex_failures[ex_failure_count++] = (ex_failure_t){
                    .batch = batch, .cycle = r->cycle, .check = bad_d ? r->check : bad_c ? CK_CIA_IRQ : check_o,
                    .addr = r->addr, .exp_d = r->exp_d, .got_d = got_d, .mask_d = r->mask_d,
                    .exp_c = r->exp_c, .got_c = got_c, .mask_c = r->mask_c,
                    .exp_o = r->exp_o, .got_o = got_o, .mask_o = r->mask_o};
            }
        }
    }
}

void ex_cia_run_batches(uint32_t batches, uint32_t seed, ex_stats_t *st) {
    ex_lists_t l;
    uint64_t first, pulls;
    ex_run_result_t res;
    for (uint32_t b = 0; b < batches; b++) {
        const uint32_t cycles = build_cia_batch(seed + b, &l, &first, &pulls);
        st->moved += moved;
        if (max_move > st->max_move) {
            st->max_move = max_move;
        }
        if (full || cycles < (uint32_t)p->cycles) {
            st->overflow++;
        }
        if (full) {
            continue;
        }
        ex_set_pulls(pulls);
        ex_set_dyn(dyn_gpios, first, w1_pp);
        ex_set_serial(serial_driven);
        ex_run(&l, first, &res);
        st->batches++;
        st->cycles += cycles;
        st->tx_stall += res.tx_stall;
        st->rx_stall += res.rx_stall;
        st->timeout += res.timeout;
        if (!res.timeout && !res.tx_stall && !res.rx_stall) {
            check_cia_batch(seed + b, st);
        }
    }
    ex_cia_go_idle();
}

// The few reads to compare between two rounds: all of a round's samples would
// take too long.
#define HOLD_READS 256u
static uint16_t hold_reads[HOLD_READS];

bool ex_cia_hold(uint32_t ms, uint32_t seed, ex_hold_t *h, ex_stats_t *st) {
    ex_lists_t l;
    uint64_t first, pulls;
    ex_run_result_t res;
    memset(h, 0, sizeof(*h));
    const uint32_t cycles = build_cia_batch(seed, &l, &first, &pulls);
    if (full || cycles < (uint32_t)p->cycles) {
        ex_cia_go_idle();
        return false;
    }
    uint32_t n = 0;
    for (uint32_t i = 0; i < n_recs && n < HOLD_READS; i++) {
        if (recs[i].check == CK_CIA_PORT && recs[i].mask_d) {
            hold_reads[n++] = (uint16_t)i;
        }
    }
    const float ks = 100.0f / (float)p->speed;
    const uint32_t round_us = (uint32_t)((float)(cycles + RESET_CYCLES) * 2.0f * (float)p->half_ns * ks / 1000.0f);
    ex_set_pulls(pulls);
    ex_set_dyn(dyn_gpios, first, w1_pp);
    ex_set_serial(serial_driven);
    const uint64_t t0 = time_us_64(), end = t0 + (uint64_t)ms * 1000u;
    uint64_t start = t0;
    for (;;) {
        ex_run(&l, first, &res);
        h->rounds++;
        if (res.timeout || res.tx_stall || res.rx_stall) {
            h->bad++;
        } else {
            for (uint32_t k = 0; k < n; k++) {
                const rec_t *const r = &recs[hold_reads[k]];
                h->late += ((ex_rx0[hold_reads[k]] ^ r->exp_d) & r->mask_d) != 0;
            }
            h->reads += n;
        }
        const uint64_t now = time_us_64();
        if (now >= end) {
            h->run_us = (uint32_t)(now - t0);
            break;
        }
        // From one start to the next, less the time with PHI2.
        const uint32_t gap = (uint32_t)(now - start) > round_us ? (uint32_t)(now - start) - round_us : 0;
        h->max_gap_us = gap > h->max_gap_us ? gap : h->max_gap_us;
        start = now;
    }
    st->batches = 1;
    st->cycles = cycles;
    st->tx_stall = res.tx_stall;
    st->rx_stall = res.rx_stall;
    st->timeout = res.timeout;
    if (!res.timeout && !res.tx_stall && !res.rx_stall) {
        check_cia_batch(seed, st);
    }
    ex_cia_go_idle();
    return true;
}
