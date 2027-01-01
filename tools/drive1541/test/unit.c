// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Tests of the 1541 model with numbers worked out by hand from the data sheets
// and the schematic: the 6522s' timers, interrupts, ports and latches, the
// address decoding, the serial bus with the ATN gate, the disk signals, SO, and
// what lockstep.c leaves out of the 6502 (the unstable stores, JAM, reset, the
// cycles of each opcode, decimal mode for every pair of numbers).

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// The model itself is in here, for its 6522 registers without a program.
static uint32_t traced_cycles;
static uint32_t last_write_addr, last_write_value, last_write_cycle;
#define D1541_TRACE(d, cycle, addr, write, value)   \
    do {                                            \
        traced_cycles++;                            \
        if (write) {                                \
            last_write_addr = (addr);               \
            last_write_value = (value);             \
            last_write_cycle = (cycle);             \
        }                                           \
    } while (0)
#define d1541_init unit_init
#define d1541_reset unit_reset
#define d1541_run unit_run
#define d1541_status unit_status
#define d1541_set_device unit_set_device
#include "drive1541.c"

static int checks, failures;

#define CHECK(cond, ...)                                  \
    do {                                                  \
        checks++;                                         \
        if (!(cond)) {                                    \
            failures++;                                   \
            printf("%s:%d: %s: ", __FILE__, __LINE__, #cond); \
            printf(__VA_ARGS__);                          \
            printf("\n");                                 \
        }                                                 \
    } while (0)

// ---- The world --------------------------------------------------------------

#define T0 1000u  // the cycle of the reset

static d1541_t d;
static uint8_t rom[0x4000];
static uint8_t low;           // bus lines now
static uint32_t atn_from, atn_to_cycle;  // ATN is low in these cycles
static uint32_t pulled_at;
static uint8_t pulled;
static uint32_t byte_at[8];   // cycles with a byte
static uint8_t shift;         // the shift register
static bool in_sync, protect;
static uint32_t disk_cycle, disk_calls;
static d1541_disk_t disk_seen;

static uint8_t on_sync(void *ctx, uint32_t cycle) {
    (void)ctx;
    return low | (REACHED(cycle, atn_from) && !REACHED(cycle, atn_to_cycle) ? D1541_ATN : 0u);
}

static void on_pull(void *ctx, uint32_t cycle, uint8_t out) {
    (void)ctx;
    pulled_at = cycle;
    pulled = out;
}

static void on_disk(void *ctx, d1541_disk_t *io) {
    (void)ctx;
    disk_calls++;
    disk_cycle += io->cycles;
    io->byte_ready = 0;
    for (int i = 0; i < 8; i++) {
        io->byte_ready |= byte_at[i] == disk_cycle;
    }
    io->data = shift;
    io->sync = in_sync;
    io->protect = protect;
    io->quiet = 0;
    disk_seen = *io;
}

static void start(uint8_t device) {
    const d1541_hooks_t hooks = {on_sync, on_pull, on_disk, NULL};
    low = 0;
    atn_from = atn_to_cycle = 0;
    memset(byte_at, 0, sizeof(byte_at));
    shift = 0;
    in_sync = protect = false;
    disk_cycle = T0 - 1u;
    unit_init(&d, rom, device, &hooks);
    unit_reset(&d, T0);
}

static uint8_t rd(uint32_t addr, uint32_t cycle) {
    return io_read(&d, addr, T0 + cycle);
}

static void wr(uint32_t addr, uint32_t cycle, uint8_t value) {
    io_write(&d, addr, T0 + cycle, value);
}

static bool irq(uint32_t cycle) {
    return irq_in(&d, T0 + cycle);
}

// ---- 6522 -------------------------------------------------------------------

static void test_timer1(void) {
    for (uint32_t base = 0x1800; base <= 0x1C00; base += 0x400) {
        // One shot: written in cycle 100 with 5, $FFFF and the flag in 107.
        start(8);
        wr(base + 14, 90, 0xC0);
        wr(base + 4, 99, 5);
        wr(base + 5, 100, 0);
        static const int counts[] = {5, 4, 3, 2, 1, 0, 0xFFFF, 5, 4, 3, 2, 1, 0, 0xFFFF, 5};
        for (uint32_t i = 0; i < 15; i++) {
            d1541_t saved = d;
            const int lo = rd(base + 4, 101 + i);
            d = saved;
            const int hi = rd(base + 5, 101 + i);
            d = saved;
            CHECK((hi << 8 | lo) == counts[i], "cycle %u: %04X", 101 + i, (unsigned)(hi << 8 | lo));
            const int flag = rd(base + 13, 101 + i);
            d = saved;
            CHECK(flag == (i >= 6 ? 0xC0 : 0), "cycle %u: IFR %02X", 101 + i, (unsigned)flag);
            CHECK(irq(101 + i) == (i >= 6), "cycle %u", 101 + i);
        }
        // Reading the low counter clears the flag from the next cycle on, and no
        // other comes.
        CHECK(rd(base + 13, 120) == 0xC0, "flag stays");
        (void)rd(base + 4, 121);
        CHECK(irq(121) == false && rd(base + 13, 122) == 0, "cleared");
        CHECK(rd(base + 13, 400) == 0, "one shot");

        // Free running: every latch + 2 cycles; the new latch counts from the
        // next reload on.
        start(8);
        wr(base + 11, 89, 0x40);
        wr(base + 14, 90, 0xC0);
        wr(base + 4, 99, 10);
        wr(base + 5, 100, 0);
        uint32_t end = 112;
        for (int i = 0; i < 5; i++) {
            CHECK(!irq(end - 1) && irq(end), "period %d", i);
            CHECK(rd(base + 13, end - 1) == 0 && rd(base + 13, end) == 0xC0, "period %d", i);
            wr(base + 13, end + 1, 0x40);
            CHECK(!irq(end + 2), "cleared by IFR");
            end += 12;
        }
        wr(base + 6, end - 5, 20);
        CHECK(irq(end) && !irq(end - 1), "not yet the new latch");
        wr(base + 7, end + 3, 0);  // clears the flag, too
        CHECK(!irq(end + 4) && !irq(end + 21) && irq(end + 22), "the new latch");
        // A long time at once.
        CHECK(rd(base + 5, end + 22 * 10000 + 3) == 0, "high");
        CHECK(rd(base + 4, end + 22 * 20000 + 3) == 18, "low");
        // Zero in the latch: every 2 cycles.
        start(8);
        wr(base + 11, 89, 0x40);
        wr(base + 14, 90, 0xC0);
        wr(base + 5, 100, 0);
        CHECK(!irq(101) && irq(102), "N = 0");
        wr(base + 13, 102, 0x40);
        CHECK(!irq(103) && irq(104), "N = 0");

        // PB7: low from the write to the end, and inverted each time.
        start(8);
        wr(base + 2, 80, 0x80);
        wr(base + 11, 81, 0x80);
        CHECK(rd(base, 82) & 0x80u, "PB7 before");
        wr(base + 4, 99, 5);
        wr(base + 5, 100, 0);
        CHECK(!(rd(base, 101) & 0x80u) && !(rd(base, 106) & 0x80u) && (rd(base, 107) & 0x80u), "a pulse");
        CHECK(rd(base, 300) & 0x80u, "stays");
        wr(base + 11, 301, 0xC0);
        wr(base + 5, 400, 0);
        CHECK(!(rd(base, 406) & 0x80u) && (rd(base, 407) & 0x80u) && (rd(base, 413) & 0x80u) &&
              !(rd(base, 414) & 0x80u) && (rd(base, 421) & 0x80u), "a square wave");
        // 1000 times later, and 1001 times after that.
        CHECK((rd(base, 407 + 7 * 1002) & 0x80u) && !(rd(base, 407 + 7 * 2003) & 0x80u), "later");
    }
}

static void test_timer2(void) {
    start(8);
    wr(0x180E, 90, 0xA0);
    wr(0x1808, 99, 3);
    wr(0x1809, 100, 0);
    static const int counts[] = {3, 2, 1, 0, 0xFF, 0xFE, 0xFD};
    for (uint32_t i = 0; i < 7; i++) {
        d1541_t saved = d;
        CHECK(rd(0x1808, 101 + i) == counts[i], "cycle %u", 101 + i);
        d = saved;
        CHECK(irq(101 + i) == (i >= 4), "cycle %u", 101 + i);
    }
    CHECK(rd(0x180D, 110) == 0xA0, "flag");
    (void)rd(0x1808, 111);
    CHECK(rd(0x180D, 112) == 0 && rd(0x180D, 70000) == 0, "once");
    // $0100: the high byte counts.
    wr(0x1808, 70001, 0);
    wr(0x1809, 70002, 1);
    CHECK(!irq(70002 + 257) && irq(70002 + 258), "N = 256");

    // Counting pulses on PB6 of VIA 2.
    start(8);
    wr(0x1C02, 80, 0x6F);
    wr(0x1C00, 81, 0x40);
    wr(0x1C0B, 82, 0x20);
    wr(0x1C0E, 83, 0xA0);
    wr(0x1C08, 84, 3);
    wr(0x1C09, 85, 0);
    for (uint32_t i = 0; i < 3; i++) {
        CHECK(rd(0x1C09, 100 + 10 * i) == 0 && !irq(100 + 10 * i), "pulse %u", i);
        wr(0x1C00, 101 + 10 * i, 0);
        wr(0x1C00, 105 + 10 * i, 0x40);
    }
    CHECK(irq(130) && rd(0x1C08, 130) == 0, "three pulses");
}

static void test_interrupts(void) {
    start(8);
    wr(0x1C0E, 10, 0xFF);
    CHECK(rd(0x1C0E, 11) == 0xFF, "IER set");
    wr(0x1C0E, 12, 0x22);
    CHECK(rd(0x1C0E, 13) == 0xDD, "IER cleared");
    wr(0x1C0E, 14, 0x7F);
    wr(0x1C09, 20, 0);
    CHECK(rd(0x1C0D, 30) == 0x20 && !irq(30), "a flag alone is no interrupt");
    wr(0x1C0E, 31, 0xA0);
    CHECK(!irq(31) && irq(32) && rd(0x1C0D, 33) == 0xA0, "now it is");
    wr(0x1C0D, 34, 0x5F);
    CHECK(irq(35), "the other bits do not clear it");
    wr(0x1C0D, 36, 0x20);
    CHECK(irq(36) == false && rd(0x1C0D, 37) == 0, "cleared");

    // A reset clears them, and the ports.
    wr(0x1C0E, 40, 0xFF);
    wr(0x1C02, 41, 0xFF);
    wr(0x1C00, 42, 0x55);
    unit_reset(&d, T0 + 50);
    CHECK(rd(0x1C0E, 60) == 0x80 && rd(0x1C02, 61) == 0 && rd(0x1C0D, 62) == 0, "reset");
}

static void test_ports(void) {
    // VIA 2, port A: the head, with and without the latch.
    start(8);
    shift = 0x3C;
    CHECK(rd(0x1C01, 10) == 0x3C, "through");
    wr(0x1C0C, 11, 0x0E);  // SOE on
    wr(0x1C0B, 12, 0x01);  // latch
    wr(0x1C0E, 13, 0x82);
    byte_at[0] = T0 + 20;
    disk_to(&d, T0 + 19);
    shift = 0xA5;
    disk_to(&d, T0 + 20);
    shift = 0xFF;
    CHECK(!irq(20) && irq(21), "CA1 a cycle after the byte");
    CHECK(rd(0x1C0D, 21) == 0x82, "flag");
    CHECK(rd(0x1C0F, 22) == 0xA5 && rd(0x1C0D, 23) == 0x82, "latched, and the flag stays");
    CHECK(rd(0x1C01, 24) == 0xA5 && rd(0x1C0D, 25) == 0, "latched, the flag goes");
    CHECK(rd(0x1C01, 26) == 0xFF, "open again");
    CHECK(d.v == 1 && d.so_at == T0 + 20, "SO");
    // Without SOE, neither CA1 nor SO.
    wr(0x1C0C, 27, 0x0C);
    d.v = 0;
    byte_at[0] = T0 + 30;
    CHECK(rd(0x1C0D, 32) == 0 && d.v == 0, "SOE off");

    // Outputs to the disk.
    wr(0x1C02, 40, 0x6F);
    wr(0x1C00, 41, 0x4E);  // density 2, LED, motor, phase 2
    (void)rd(0x1C00, 43);
    CHECK(disk_seen.density == 2 && disk_seen.motor == 1 && disk_seen.phase == 2 && d.led, "port B");
    wr(0x1C03, 44, 0xFF);
    wr(0x1C01, 45, 0x69);
    wr(0x1C0C, 46, 0xCE);
    (void)rd(0x1C00, 48);
    CHECK(disk_seen.writing == 1 && disk_seen.out == 0x69, "writing");
    wr(0x1C0C, 49, 0xEE);
    (void)rd(0x1C00, 51);
    CHECK(disk_seen.writing == 0, "reading");
    CHECK(rd(0x1C00, 52) == (0x4E | 0x90), "no sync, not protected: %02X", rd(0x1C00, 52));
    in_sync = true;
    CHECK(rd(0x1C00, 53) == (0x4E | 0x10), "sync");
    in_sync = false;
    protect = true;
    CHECK(rd(0x1C00, 54) == (0x4E | 0x80), "protected");
    wr(0x1C0A, 55, 0x77);
    CHECK(rd(0x1C0A, 56) == 0x77, "shift register");
}

static void test_bus(void) {
    for (uint8_t device = 8; device < 12; device++) {
        start(device);
        CHECK(pulled == (D1541_OUT_CLK | D1541_OUT_DATA | D1541_OUT_ATNA) && pulled_at == T0, "in reset");
        wr(0x1800, 10, 0x00);
        wr(0x1802, 11, 0x1A);
        CHECK(pulled == 0 && pulled_at == T0 + 12, "released in the next cycle");
        CHECK(rd(0x1800, 12) == (device - 8) << 5, "device %u: %02X", device, rd(0x1800, 12));
        low = D1541_CLK;
        CHECK((rd(0x1800, 13) & 0x9Fu) == 0x04, "CLK");
        low = D1541_DATA;
        CHECK((rd(0x1800, 14) & 0x9Fu) == 0x01, "DATA");
        // ATN low pulls DATA without any software, until ATNA.
        low = D1541_ATN;
        CHECK((rd(0x1800, 15) & 0x9Fu) == 0x81, "ATN and the gate");
        CHECK(d1541_pulls(pulled, low) == D1541_DATA, "the gate");
        wr(0x1800, 16, 0x10);
        CHECK(pulled == D1541_OUT_ATNA && d1541_pulls(pulled, low) == 0, "ATNA releases it");
        CHECK((rd(0x1800, 17) & 0x9Fu) == 0x90, "released");
        low = 0;
        CHECK(d1541_pulls(pulled, low) == D1541_DATA && (rd(0x1800, 18) & 0x9Fu) == 0x11, "and the other way");
        wr(0x1800, 19, 0x08);
        CHECK(pulled == D1541_OUT_CLK && (rd(0x1800, 20) & 0x9Fu) == 0x0C, "CLK out, and read back");
        wr(0x1800, 21, 0x02);
        CHECK(pulled == D1541_OUT_DATA && (rd(0x1800, 22) & 0x9Fu) == 0x03, "DATA out, and read back");
    }
    // ATN's edge on CA1.
    for (int positive = 0; positive < 2; positive++) {
        start(8);
        wr(0x180C, 10, (uint8_t)positive);
        wr(0x180E, 11, 0x82);
        atn_from = T0 + 40;
        atn_to_cycle = T0 + 60;
        const uint32_t edge = positive ? 40 : 60;
        CHECK(rd(0x180D, edge) == 0 && rd(0x180D, edge + 1) == 0x82, "edge %d", positive);
        (void)rd(0x1801, edge + 2);
        CHECK(rd(0x180D, edge + 3) == 0 && rd(0x180D, 100) == 0, "once");
    }
    // PCR written in the cycle of the edge: the old direction still counts.
    for (uint32_t write = 39; write <= 40; write++) {
        start(8);
        wr(0x180C, 10, 1);
        atn_from = T0 + 40;
        atn_to_cycle = T0 + 60;
        wr(0x180C, write, 0);
        CHECK(rd(0x180D, 50) == (write == 40 ? 2 : 0), "PCR written in cycle %u", write);
    }
}

// A record of the lines: the short way to port B of VIA 1, which needs a disk
// that is quiet, and pulses of ATN between two looks.
static void test_record(void) {
    static uint8_t ring[D1541_RING];
    for (int i = 0; i < 2; i++) {
        start(8);
        d1541_record(&d, ring, 0, 0);
        memset(ring, D1541_CLK, sizeof(ring));
        d.seen = T0 + 150u;
        wr(0x1802, 10, i ? 0x9A : 0x1A);
        wr(0x180B, 11, 0xC0);
        wr(0x1804, 12, 10);
        wr(0x1805, 13, 0);
        d.disk_next = T0 + 1000u;
        // PB7 changes every 12 cycles from 25 on, where it is an output.
        for (uint32_t c = 14; c < 80; c++) {
            const unsigned pb7 = i && (c - 13u) / 12u % 2u ? 0x80u : 0u;
            CHECK((rd(0x1800, c) & 0x84u) == (pb7 | 4u), "cycle %u: %02X", c, rd(0x1800, c));
        }
        // One cycle of ATN is enough for CA1, whichever its place among the looks. The
        // flag comes with the edge at its end.
        for (uint32_t c = 81; c < 89; c++) {
            d1541_t saved = d;
            ring[(T0 + c) % D1541_RING] |= D1541_ATN;
            CHECK(rd(0x180D, 90) & 2u, "ATN low in cycle %u", c);
            ring[(T0 + c) % D1541_RING] = D1541_CLK;
            d = saved;
            CHECK(!(rd(0x180D, 90) & 2u), "no ATN");
            d = saved;
        }
    }
}

// ---- 6502 and decoding ------------------------------------------------------

// Starts a program at $C000; the IRQ vector is $D000.
static void program(const uint8_t *code, size_t size) {
    memset(rom, 0xEA, sizeof(rom));
    memcpy(rom, code, size);
    rom[0x3FFC] = 0x00;
    rom[0x3FFD] = 0xC0;
    rom[0x3FFE] = 0x00;
    rom[0x3FFF] = 0xD0;
    start(8);
}
#define PROGRAM(...)                            \
    do {                                        \
        static const uint8_t c_[] = {__VA_ARGS__}; \
        program(c_, sizeof(c_));                \
    } while (0)

// Runs n instructions.
static void steps(int n) {
    while (n-- > 0) {
        unit_run(&d, d.now + 1u);
    }
}

static void test_decoding(void) {
    PROGRAM(0xEA);
    CHECK(d.pc == 0xC000 && d.now == T0 + 7 && (unit_status(&d) & 4u) && d.s == 0xFD, "reset");
    for (uint32_t a = 0; a < 0x10000; a += 0x7F) {
        bus_write(&d, 0x0123, T0 + 100, 0x42);
        if (a & 0x8000u) {
            rom[a & 0x3FFFu] = 0x99;
            bus_write(&d, a, T0 + 100, 0x11);
            CHECK(bus_read(&d, rom, a, T0 + 100) == 0x99, "ROM at %04X", a);
        } else if (!(a & 0x1800u)) {
            bus_write(&d, a, T0 + 100, (uint8_t)(a >> 3 | 1));
            CHECK(d.ram[a & 0x7FFu] == (uint8_t)(a >> 3 | 1) &&
                  bus_read(&d, rom, a ^ 0x6000u, T0 + 100) == (uint8_t)(a >> 3 | 1), "RAM at %04X", a);
        } else if ((a & 0x1800u) == 0x1800u) {
            bus_write(&d, (a & 0xFFF0u) | 3u, T0 + 100, (uint8_t)(a >> 4));
            CHECK(d.via[a >> 10 & 1u].ddra == (uint8_t)(a >> 4), "6522 at %04X", a);
        } else {
            CHECK(bus_read(&d, rom, a, T0 + 100) == a >> 8, "nothing at %04X", a);
        }
    }
}

// Cycles of the opcodes without a page crossing, branches not taken, from the
// MOS programming manual; for the undocumented ones from their address modes.
static const char cycles_of[] =
    "7608335532224466" "2508446624274477"
    "6608335542224466" "2508446624274477"
    "6608335532223466" "2508446624274477"
    "6608335542225466" "2508446624274477"
    "2626333322224444" "2606444425255555"
    "2626333322224444" "2505444424244444"
    "2628335522224466" "2508446624274477"
    "2628335522224466" "2508446624274477";

static void test_cycles(void) {
    for (int op = 0; op < 256; op++) {
        const int want = cycles_of[op] - '0';
        if (want == 0) {
            continue;  // JAM
        }
        const uint8_t code[] = {(uint8_t)op, 0x10, 0x02};
        program(code, 3);
        // No branch is taken.
        const bool if_set = op == 0x30 || op == 0x70 || op == 0xB0 || op == 0xF0;
        d.nz = if_set ? 1u : op == 0xD0 ? 0u : 0x80u;
        d.v = d.c = !if_set;
        traced_cycles = 0;
        const uint32_t from = d.now;
        steps(1);
        CHECK(d.now - from == (uint32_t)want, "opcode %02X: %u cycles", op, d.now - from);
        CHECK(traced_cycles == (uint32_t)want, "opcode %02X: %u accesses", op, traced_cycles);
    }
}

static void test_unstable_stores(void) {
    static const struct {
        uint8_t op, a, x, y;
        uint16_t base;   // zero page $10 points there
        uint16_t addr;
        uint8_t value;
    } cases[] = {
        {0x9F, 0xFF, 0x7F, 0x10, 0x0220, 0x0230, 0x7F & 0x03},         // SHA abs,Y
        {0x9F, 0xFF, 0x05, 0xF0, 0x0220, 0x0110, 0x05 & 0x03},         // with a carry: the high byte is the value
        {0x93, 0x0F, 0x36, 0x10, 0x0520, 0x0530, 0x06 & 0x06},         // SHA (zp),Y
        {0x93, 0xF3, 0xF1, 0xFF, 0x0502, 0x0001, 0xF1 & 0x06},
        {0x9E, 0x00, 0x07, 0x01, 0x0620, 0x0621, 0x07 & 0x07},         // SHX
        {0x9E, 0x00, 0x04, 0x80, 0x06A0, 0x0420, 0x04 & 0x07},
        {0x9C, 0x00, 0x01, 0x03, 0x0320, 0x0321, 0x03 & 0x04},         // SHY
        {0x9C, 0x00, 0xF0, 0xFF, 0x0320, 0x0410, 0xFF & 0x04},
        {0x9B, 0x73, 0x31, 0x01, 0x0320, 0x0321, 0x31 & 0x04},         // TAS
    };
    for (size_t i = 0; i < sizeof(cases) / sizeof(cases[0]); i++) {
        const bool indirect = cases[i].op == 0x93;
        const uint8_t code[] = {cases[i].op, indirect ? 0x10 : (uint8_t)cases[i].base,
                                (uint8_t)(cases[i].base >> 8)};
        program(code, 3);
        d.a = cases[i].a;
        d.x = cases[i].x;
        d.y = cases[i].y;
        d.ram[0x10] = (uint8_t)cases[i].base;
        d.ram[0x11] = (uint8_t)(cases[i].base >> 8);
        const uint32_t from = d.now;
        steps(1);
        CHECK(last_write_addr == cases[i].addr && last_write_value == cases[i].value &&
              last_write_cycle == d.now - 1u && d.now - from == (indirect ? 6u : 5u),
              "case %zu: %02X to %04X", i, last_write_value, last_write_addr);
        CHECK(cases[i].op != 0x9B || d.s == (cases[i].a & cases[i].x), "S");
    }
}

static void test_decimal(void) {
    // Every pair of two-digit numbers, with and without carry.
    PROGRAM(0xEA);
    for (uint32_t a = 0; a < 100; a++) {
        for (uint32_t b = 0; b < 200; b++) {
            const uint32_t m = b % 100, in = b / 100;
            const uint32_t ha = a / 10 << 4 | a % 10, hm = m / 10 << 4 | m % 10;
            uint32_t carry = in, v, nz;
            const uint32_t sum = adc_decimal(ha, hm, &carry, &v, &nz);
            const uint32_t s = a + m + in;
            CHECK(sum == ((s % 100) / 10 << 4 | s % 10) && carry == (s > 99), "%u + %u + %u", a, m, in);
            const int diff = (int)a - (int)m - (int)(1 - in);
            const uint32_t t = (uint32_t)(diff + 100) % 100;
            CHECK(sbc_decimal(ha, hm, in) == (t / 10 << 4 | t % 10), "%u - %u, carry %u", a, m, in);
        }
    }
}

static void test_jam(void) {
    // JAM with an interrupt waiting; the bus is still looked at.
    PROGRAM(0x58, 0x02);
    atn_from = T0 + 30;
    atn_to_cycle = T0 + 5000;
    d.via[0].ier = 2;
    d.via[0].pcr = 1;
    unit_run(&d, T0 + 1000);
    CHECK(d.jam && d.pc == 0xC001 && d.atn && d.now >= T0 + 1000 && d.now < T0 + 1020, "jammed");
    unit_reset(&d, T0 + 2000);
    CHECK(!d.jam && d.pc == 0xC000, "a reset ends it");
}

static void test_so(void) {
    // BVC *: a byte in the cycle of the opcode or before ends it, a later one
    // does in the next round of three cycles.
    for (uint32_t e = 30; e < 42; e++) {
        PROGRAM(0xA9, 0x0E, 0x8D, 0x0C, 0x1C, 0x50, 0xFE, 0xE8);
        steps(2);
        const uint32_t loop = d.now;
        byte_at[0] = loop + e;
        d.v = 0;
        while (d.pc == 0xC005) {
            steps(1);
        }
        const uint32_t last = loop + (e + 2) / 3 * 3;  // the round that sees it
        CHECK(d.now == last + 2, "byte at %u: left at %u, not %u", e, d.now - loop, last + 2 - loop);
    }
}

static void test_long_time(void) {
    // More cycles than half of the 32 bits, with an interrupt that waits for CLI
    // and a timer nobody looks at: JMP * with I set.
    PROGRAM(0x4C, 0x00, 0xC0);
    wr(0x1C0E, 8, 0xA0);
    wr(0x1C09, 9, 0);
    d.disk.motor = 0;
    d.ahead = 1u << 20;
    const uint32_t from = d.now;
    // In big steps: the loop itself is not the point.
    for (uint32_t i = 1; i <= 20; i++) {
        const uint32_t t = from + i * 0x0FFFFFFFu;
        d.now = t;
        d.disk_at = t - 1u;
        d.disk_next = t;
        disk_cycle = t - 1u;
        unit_run(&d, t + 30u);
        CHECK(irq_in(&d, d.now), "the interrupt is still there, step %u", i);
        CHECK(!REACHED(d.now, d.via[0].t1_end + 0x20000000u), "timer 1 is not too old, step %u", i);
    }
}

int main(void) {
    test_timer1();
    test_timer2();
    test_interrupts();
    test_ports();
    test_bus();
    test_record();
    test_decoding();
    test_cycles();
    test_unstable_stores();
    test_decimal();
    test_jam();
    test_so();
    test_long_time();
    printf("unit: %d checks, %d failed\n", checks, failures);
    return failures != 0;
}
