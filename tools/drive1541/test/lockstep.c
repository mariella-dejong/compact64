// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The 1541 model against the reference in ref.h, on random programs: every cycle
// of the 6502's bus (address, direction, data), the drive's outputs to the serial
// bus, and the registers between instructions. The programs run from RAM, ROM
// and now and then from the 6522s' registers, change themselves, jump anywhere,
// and use the 6522s much. ATN and the other lines change at random times, as do
// the bytes from the disk, so interrupts and SO come in every cycle of every
// instruction.
//
// The model as the firmware has it, without the record of bus cycles, runs the
// same programs beside it and must end in the same state.
//
//   lockstep [MILLIONS [SEED]]   default 20 million cycles

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

// The model with its trace, under other names.
static void trace(uint32_t cycle, uint32_t addr, int write, uint32_t value);
#define D1541_TRACE(d, cycle, addr, write, value) trace((cycle), (addr), (write), (value))
#define d1541_init traced_init
#define d1541_reset traced_reset
#define d1541_run traced_run
#define d1541_status traced_status
#define d1541_set_device traced_set_device
#include "drive1541.c"
#undef d1541_init
#undef d1541_reset
#undef d1541_run
#undef d1541_status
#undef d1541_set_device
void d1541_init(d1541_t *d, const uint8_t *rom, uint8_t device, const d1541_hooks_t *hooks);
void d1541_reset(d1541_t *d, uint32_t cycle);
void d1541_run(d1541_t *d, uint32_t cycle);

#include "ref.h"

#define CYCLES 3000u  // of one program
#define MARGIN 64u
#define NONE 0xFFFFFFFFu

// 64 bits (splitmix64): two seeds of a 32-bit generator soon run the same programs.
static uint64_t rng;
static uint32_t rnd32(void) {
    uint64_t z = rng += 0x9E3779B97F4A7C15u;
    z = (z ^ z >> 30) * 0xBF58476D1CE4E5B9u;
    z = (z ^ z >> 27) * 0x94D049BB133111EBu;
    return (uint32_t)((z ^ z >> 31) >> 32);
}
static uint32_t rnd(uint32_t n) {
    return rnd32() % n;
}

static uint32_t base;  // the model's cycle numbers start here
static uint32_t seen[CYCLES + MARGIN];
static uint8_t outs[CYCLES + MARGIN];  // 0x80 and the outputs: a change in this cycle
static uint8_t bus[MARGIN + CYCLES + MARGIN];

static uint32_t cell(uint32_t addr, int write, uint32_t value) {
    return (addr & 0xFFFFu) | (value & 0xFFu) << 16 | (uint32_t)write << 24;
}

static void trace(uint32_t cycle, uint32_t addr, int write, uint32_t value) {
    const uint32_t k = cycle - base;
    if (k >= CYCLES + MARGIN || seen[k] != NONE) {
        printf("cycle %u used twice or out of range\n", k);
        exit(1);
    }
    seen[k] = cell(addr, write, value);
}

// ---- Hooks ------------------------------------------------------------------

typedef struct {
    fake_disk_t disk;
    uint32_t latest;
    uint32_t pulls;  // a hash
    bool traced;
    d1541_t *model;  // that has the record of the lines, or NULL
    uint8_t ring[D1541_RING];
} world_t;

static uint32_t longest_back, most_over;

static uint8_t on_sync(void *ctx, uint32_t cycle) {
    world_t *w = ctx;
    const int32_t k = (int32_t)(cycle - base);
    const int32_t back = (int32_t)(w->latest - cycle);
    if (back > 0) {
        if ((uint32_t)back > longest_back) {
            longest_back = (uint32_t)back;
        }
    } else {
        w->latest = cycle;
    }
    if (k < -(int32_t)MARGIN || k >= (int32_t)(CYCLES + MARGIN)) {
        printf("sync asks about cycle %d\n", k);
        exit(1);
    }
    if (w->model) {
        // The record, up to some cycles later, and nothing right before and after it.
        const uint32_t more = (cycle * 2654435761u) >> 26;
        for (int32_t i = -(int32_t)D1541_RING_BACK - 2; i <= (int32_t)more + 4; i++) {
            const int32_t at = (int32_t)MARGIN + k + i;
            const bool valid = at >= 0 && at < (int32_t)sizeof(bus) && i >= -(int32_t)D1541_RING_BACK && i <= (int32_t)more;
            w->ring[(cycle + (uint32_t)i + 77u) % D1541_RING] = (uint8_t)(valid ? bus[at] ^ 0xA5u : rnd32());
        }
        w->model->seen = cycle + more;
    }
    return bus[(int32_t)MARGIN + k];
}

static void on_pull(void *ctx, uint32_t cycle, uint8_t out) {
    world_t *w = ctx;
    w->pulls = (w->pulls * 31u + out) * 31u + cycle;
    if (w->traced) {
        outs[cycle - base] = 0x80u | out;
    }
}

static void on_disk(void *ctx, d1541_disk_t *io) {
    world_t *w = ctx;
    for (uint32_t i = io->cycles; i > 0; i--) {
        fake_disk_cycle(&w->disk, io);
        if (i > 1 && io->byte_ready) {
            printf("the model skipped a byte of the disk\n");
            exit(1);
        }
    }
    const uint32_t q = fake_disk_quiet(&w->disk, io);
    // Any smaller number has to do, too.
    io->quiet = w->disk.cycles % 3u ? q : q / 2u;
}

// ---- Programs ---------------------------------------------------------------

static bool unfit(uint32_t op) {
    // JAM, and the stores whose value m6502.h does not model after a carry
    // (unit.c has them).
    return ((op & 0x1Fu) == 0x12u || (op & 0x9Fu) == 0x02u) || op == 0x93u || op == 0x9Bu ||
           op == 0x9Cu || op == 0x9Eu || op == 0x9Fu;
}

static uint32_t address(void) {
    const uint32_t r = rnd(20);
    if (r < 9) {  // a 6522, in any of its places
        uint32_t reg = rnd(16);
        return 0x1800u | rnd(2) << 10 | reg | (rnd(4) ? 0u : rnd(64) << 4) | (rnd(4) ? 0u : rnd(4) << 13);
    }
    if (r < 10) {  // just below, so that an index reaches it
        return 0x17F0u + rnd(16);
    }
    if (r < 18) {
        return rnd(0x800);
    }
    return rnd(0x10000);
}

static void code(uint8_t *mem, uint32_t size) {
    uint32_t p = 0;
    while (p + 8 < size) {
        const uint32_t kind = rnd(16);
        if (kind == 0) {  // a timer with a short time, its interrupt allowed
            const uint32_t via = 0x18u + 4u * rnd(2);
            const uint8_t t[] = {0xA9, (uint8_t)rnd(40), 0x8D, (uint8_t)(rnd(2) ? 4 : 8), (uint8_t)via};
            memcpy(mem + p, t, 5);
            p += 5;
            continue;
        }
        if (kind == 1) {
            const uint32_t via = 0x18u + 4u * rnd(2);
            const uint8_t t[] = {0xA9, (uint8_t)(rnd(4) ? 0 : 1), 0x8D, (uint8_t)(rnd(2) ? 5 : 9), (uint8_t)via};
            memcpy(mem + p, t, 5);
            p += 5;
            continue;
        }
        if (kind == 2) {
            const uint32_t via = 0x18u + 4u * rnd(2);
            const uint8_t t[] = {0xA9, (uint8_t)(0x80u | rnd(128)), 0x8D, 0x0E, (uint8_t)via, 0x58};
            memcpy(mem + p, t, 6);
            p += 6;
            continue;
        }
        if (kind == 3) {  // wait for a byte
            static const uint8_t t[] = {0x50, 0xFE, 0xB8, 0xAD, 0x01, 0x1C};
            memcpy(mem + p, t, 6);
            p += 6;
            continue;
        }
        const uint32_t op = rnd(256);
        if (unfit(op)) {
            continue;
        }
        const uint32_t mode = ops[op] & 0xFFu;
        mem[p++] = (uint8_t)op;
        if (mode == M_ABS || mode == M_ABX || mode == M_ABY || mode == M_JMP || mode == M_JSR ||
            mode == M_JMI) {
            uint32_t a = address();
            if ((mode == M_JMP || mode == M_JSR) && rnd(16)) {
                a = rnd(2) ? 0xC000u + rnd(0x3F00) : 0x200u + rnd(0x5F0);
            }
            mem[p++] = (uint8_t)a;
            mem[p++] = (uint8_t)(a >> 8);
        } else if (mode == M_BRA) {
            mem[p++] = (uint8_t)(rnd(3) ? rnd(16) : 0xF0u + rnd(16));
        } else if (mode != M_IMP && mode != M_PHA && mode != M_PHP && mode != M_PLA &&
                   mode != M_PLP && mode != M_RTS && mode != M_RTI) {
            mem[p++] = (uint8_t)rnd(256);
        }
    }
    while (p < size) {
        mem[p++] = 0xEA;
    }
}

static void lines(bool pulses) {
    uint8_t now = 0;
    uint32_t atn_left = MARGIN + 20, other_left = 20;
    for (uint32_t i = 0; i < sizeof(bus); i++) {
        if (--atn_left == 0) {
            now ^= D1541_ATN;
            // Without a record the model does not see what is shorter than its
            // longest time between two looks.
            atn_left = (pulses ? 1u : D1541_AHEAD + 8u) + rnd(rnd(2) ? 8 : 200);
        }
        if (--other_left == 0) {
            now ^= (uint8_t)(rnd(4) << 1);
            other_left = 1 + rnd(12);
        }
        bus[i] = now;
    }
}

// ---- Comparison -------------------------------------------------------------

static ref_t ref;
static d1541_t m, plain;
static world_t w, plain_w;
static uint8_t rom[0x4000], first_ram[2048];
static uint32_t program, interrupts, so_sets, opcodes[256], irq_opcodes[256];

static void fail(const char *what, uint32_t k) {
    printf("program %u, cycle %u: %s\n", program, k, what);
    for (uint32_t i = k > 24 ? k - 24 : 0; i <= k && i < CYCLES + MARGIN; i++) {
        printf("  %5u: %04X %s %02X%s\n", i, seen[i] & 0xFFFFu, seen[i] >> 24 ? "W" : "R",
               seen[i] >> 16 & 0xFFu, seen[i] == NONE ? " (none)" : "");
    }
    printf("  reference: %04X %s %02X  PC %04X A %02X X %02X Y %02X S %02X P %02X\n", ref.addr,
           ref.write ? "W" : "R", ref.data, ref.cpu.PC, ref.cpu.A, ref.cpu.X, ref.cpu.Y, ref.cpu.S,
           ref.cpu.P | 0x30u);
    printf("  model:     now %u PC %04X A %02X X %02X Y %02X S %02X P %02X\n", m.now - base, m.pc,
           m.a, m.x, m.y, m.s, traced_status(&m));
    printf("  disk at %u, next %u, last SO %u, byte in %u + %u cycles, motor %u; reference: %u + %u, "
           "motor %u, CA2 %u\n", m.disk_at - base, m.disk_next - base, m.so_at - base, w.disk.left,
           w.disk.sync_left, m.disk.motor, ref.disk.left, ref.disk.sync_left, ref.io.motor,
           ref_ca2(&ref.via[1]));
    exit(1);
}

static uint32_t run_program(void) {
    for (uint32_t i = 0; i < CYCLES + MARGIN; i++) {
        seen[i] = NONE;
    }
    memset(outs, 0, sizeof(outs));
    // A record of the lines must not change anything: for 1 the traced model has
    // it, for 2 the other one, for 3 both. Then ATN may have short pulses.
    const uint32_t record = rnd(4);
    lines(record == 3 && rnd(2));
    code(rom, 0x3FF0);
    code(first_ram + 0x200, 0x600);
    for (uint32_t i = 0; i < 0x200; i += 2) {
        const uint32_t a = address();
        first_ram[i] = (uint8_t)a;
        first_ram[i + 1] = (uint8_t)(a >> 8);
    }
    const uint32_t start = rnd(3) ? 0xC000u + rnd(0x3000) : 0x200u + rnd(0x400);
    const uint32_t irq = rnd(3) ? 0xC000u + rnd(0x3000) : 0x200u + rnd(0x400);
    rom[0x3FFC] = (uint8_t)start;
    rom[0x3FFD] = (uint8_t)(start >> 8);
    rom[0x3FFE] = (uint8_t)irq;
    rom[0x3FFF] = (uint8_t)(irq >> 8);

    base = rnd(2) ? rnd32() : 0u - rnd(CYCLES);
    const uint32_t seed = rnd32();
    const uint8_t device = (uint8_t)(8u + rnd(4));
    memset(&w, 0, sizeof(w));
    w.latest = base - 1u;
    fake_disk_init(&w.disk, seed);
    plain_w = w;
    w.traced = true;
    d1541_hooks_t hooks = {on_sync, on_pull, on_disk, &w};
    traced_init(&m, rom, device, &hooks);
    hooks.ctx = &plain_w;
    d1541_init(&plain, rom, device, &hooks);
    ref_init(&ref, rom, bus + MARGIN, device - 8u, seed);
    memcpy(ref.ram, first_ram, 2048);
    memcpy(m.ram, first_ram, 2048);
    memcpy(plain.ram, first_ram, 2048);
    plain.ahead = 1u + rnd(D1541_AHEAD);  // must not change anything
    if (record & 1u) {
        w.model = &m;
        d1541_record(&m, w.ring, 77u, 0xA5u);
    }
    if (record & 2u) {
        plain_w.model = &plain;
        d1541_record(&plain, plain_w.ring, 77u, 0xA5u);
    }
    traced_reset(&m, base);
    d1541_reset(&plain, base);
    for (int i = 0; i < 7; i++) {
        ref_cycle(&ref);
    }
    ref.cpu.A = m.a = plain.a = (uint8_t)rnd(256);
    ref.cpu.X = m.x = plain.x = (uint8_t)(rnd(2) ? rnd(256) : rnd(16));
    ref.cpu.Y = m.y = plain.y = (uint8_t)(rnd(2) ? rnd(256) : rnd(16));
    ref.cpu.S = m.s = plain.s = (uint8_t)rnd(256);
    ref.cpu.P = (uint8_t)(rnd(256) | 0x14u);
    m.nz = plain.nz = unpack_nz(ref.cpu.P);
    m.c = plain.c = ref.cpu.P & 1u;
    m.v = plain.v = ref.cpu.P >> 6 & 1u;
    m.id = plain.id = ref.cpu.P & 12u;

    uint8_t out = m.out;
    uint32_t k = 7;
    const bool single = rnd(2);
    ref_cycle(&ref);  // cycle 7: the first opcode
    uint32_t op = 0;
    while (k < CYCLES) {
        const uint32_t until = m.now + 1u + (single ? 0u : rnd(200));
        if (until - base >= CYCLES) {
            break;
        }
        traced_run(&m, until);
        const uint32_t end = m.now - base;
        if (m.now - until > most_over) {
            most_over = m.now - until;
        }
        while (k < end) {
            if (seen[k] != cell(ref.addr, ref.write, ref.data)) {
                fail("another bus cycle than the reference", k);
            }
            if (ref.sync) {
                op = ref.data;
                // An instruction that looks at V and lies in a 6522's registers
                // itself: reading its second byte moves the disk on too early.
                const bool in_via = (ref.addr & 0x9800u) == 0x1800u;
                if (unfit(op) || (in_via && (op == 0x08 || op == 0x50 || op == 0x70))) {
                    return k;
                }
                opcodes[op]++;
            }
            // What this cycle did to the outputs shows from the next one on.
            if (outs[k + 1u]) {
                out = outs[k + 1u] & 0x7Fu;
            }
            if (out != ref.out) {
                fail("other serial bus outputs than the reference", k);
            }
            so_sets += ref.so;
            ref_cycle(&ref);
            if (ref.cpu.IR == 1 && (ref.cpu.brk_flags & M6502_BRK_IRQ)) {
                interrupts++;
                irq_opcodes[op]++;
            }
            k++;
        }
        if (ref.cpu.A != m.a || ref.cpu.X != m.x || ref.cpu.Y != m.y || ref.cpu.S != m.s ||
            ref.cpu.PC != m.pc || ((ref.cpu.P ^ traced_status(&m)) & 0xCFu)) {
            fail("other registers than the reference", k);
        }
        if (memcmp(ref.ram, m.ram, 2048) != 0) {
            fail("another RAM than the reference", k);
        }
    }
    d1541_run(&plain, m.now);
    // Without the trace: the same state.
    if (plain.now != m.now || plain.pc != m.pc || plain.a != m.a || plain.x != m.x ||
        plain.y != m.y || plain.s != m.s || plain.v != m.v || plain.c != m.c || plain.id != m.id ||
        plain_w.pulls != w.pulls || plain_w.disk.written != w.disk.written ||
        memcmp(plain.ram, m.ram, 2048) != 0) {
        fail("the model without the trace differs", k);
    }
    return k;
}

int main(int argc, char **argv) {
    const double millions = argc > 1 ? atof(argv[1]) : 20;
    rng = (argc > 2 ? strtoull(argv[2], NULL, 0) : 408u) * 0xD1342543DE82EF95u;
    double cycles = 0;
    for (program = 0; cycles < millions * 1e6; program++) {
        cycles += run_program();
    }
    int kinds = 0, irq_kinds = 0;
    for (int i = 0; i < 256; i++) {
        kinds += opcodes[i] != 0;
        irq_kinds += irq_opcodes[i] != 0;
    }
    printf("lockstep: %u programs, %.0f cycles, %u interrupts, %u bytes ready at SO, %d opcodes "
           "run: the same as the reference\n", program, cycles, interrupts, so_sets, kinds);
    printf("lockstep: interrupts after %d of them; hooks.sync asked up to %u cycles back; "
           "d1541_run() went up to %u cycles too far\n", irq_kinds, longest_back, most_over);
    if (kinds != 256 - 12 - 5 || interrupts < 1000 * millions / 20 || longest_back > 0 || most_over > 14) {
        printf("lockstep: too little covered, or too far back\n");
        return 1;
    }
    return 0;
}
