// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The electronics of a 1541 disk drive (#408): its 6502, two 6522s, 2 KB of
// RAM, the address decoding, the serial bus lines and the signals between
// VIA 2 and the disk. Plain C without pins or clocks. The DOS ROM comes from
// the caller; none is part of this repository. The disk side (bits under the
// head, GCR) is another file, behind d1541_disk_t.
//
// Time is a count of drive cycles (1 MHz, 1 us), 32 bits that may wrap.
//
// The model runs whole instructions, but each access to a 6522 happens at its
// own cycle: first everything that came before it (timers, the disk, ATN) is
// brought up to date. Timers are not counted; the model keeps the cycle at
// which they run out. So what the program and the outside see is the same as
// from a model that steps every cycle, and RAM and ROM accesses, which nobody
// else can see, may run ahead of real time. tools/drive1541/test compares it
// with a model that does step every cycle.
//
// Sources: the MOS MCS6500 hardware and programming manuals, the data sheets
// of the 6522 (MOS, Synertek, Rockwell) and the schematic in Commodore's
// 1540/1541 service manual. drive1541.c names the points they leave open.

#ifndef DRIVE1541_H
#define DRIVE1541_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// ---- The disk side ----------------------------------------------------------

// Between the electronics and the disk. The model owns the struct, fills in
// the first part and calls d1541_hooks_t.disk, which moves the disk on by
// `cycles` cycles with these inputs and then fills in the second part, as it is
// in the last of these cycles.
typedef struct {
    // To the disk.
    uint32_t cycles;  // at least 1, at most `quiet` + 1
    uint8_t motor;    // 1: on
    uint8_t density;  // 0 to 3, PB5 and PB6 of VIA 2; 3 is the fastest (tracks 1 to 17)
    uint8_t phase;    // stepper, 0 to 3, PB0 and PB1; +1 moves the head inwards
    uint8_t writing;  // 1: the head writes `out`
    uint8_t out;      // the byte on port A of VIA 2, for the shift register
    // From the disk.
    uint8_t sync;        // 1: a sync mark is under the head (PB7 is then 0)
    uint8_t data;        // the shift register's 8 bits
    uint8_t byte_ready;  // 1: a byte is complete in the last of these cycles
    uint8_t protect;     // 1: write protected, or the light barrier is covered (PB4 is then 0)
    // For so many more cycles there is certainly no byte_ready, as long as the
    // inputs stay as they are. 0 is always right and costs a call in every
    // cycle. `sync` and `data` may change meanwhile: the model calls again
    // before it reads them. It sets `quiet` to 0 when an input changes.
    uint32_t quiet;
} d1541_disk_t;

// ---- The serial bus ---------------------------------------------------------

// Bus lines, 1 = low. The same bits as IEC_ATN, IEC_CLK and IEC_DATA (iec.h).
#define D1541_ATN 1u
#define D1541_CLK 2u
#define D1541_DATA 4u

// What the drive does to the bus. With ATNA (the ATN acknowledge), DATA also
// depends on ATN without any software: d1541_pulls().
#define D1541_OUT_CLK 2u
#define D1541_OUT_DATA 4u
#define D1541_OUT_ATNA 8u

// The lines the drive pulls for these outputs and bus lines. The gate acts at
// once in a real drive, so the firmware has to apply it whenever ATN changes,
// also between two calls of the model.
static inline uint8_t d1541_pulls(uint8_t out, uint8_t lines) {
    const uint32_t gate = ((uint32_t)out >> 3 ^ lines) & 1u;  // ATNA against ATN
    return (uint8_t)((out & (D1541_OUT_CLK | D1541_OUT_DATA)) | gate << 2);
}

typedef struct {
    // The lines of the bus as they are in cycle `cycle`; waits for that cycle
    // if it has not come yet, which is how the model keeps to real time. The
    // cycles asked about never go back, but they can be in the past, by as much
    // as the model is behind plus 4. So keep a short history; with the present
    // for an answer, the time of an ATN interrupt is wrong by that much. The
    // drive's own pulls may be missing from the answer.
    uint8_t (*sync)(void *ctx, uint32_t cycle);
    // The drive's outputs, D1541_OUT_*, from cycle `cycle` on. Called only
    // when they change, mostly with the next cycle, so before they are due.
    void (*pull)(void *ctx, uint32_t cycle, uint8_t out);
    void (*disk)(void *ctx, d1541_disk_t *disk);
    void *ctx;
} d1541_hooks_t;

// ---- The drive --------------------------------------------------------------

typedef struct {
    uint8_t orb, ora, ddrb, ddra;
    uint8_t acr, pcr, ifr, ier;  // ifr: as of the last access or event
    uint8_t sr;
    uint8_t pa_latch;  // port A at the last active edge of CA1
    bool ca2_low, cb2_low;  // in the handshake modes
    bool t1_armed, t2_armed;  // will set its flag when it runs out
    bool pb7;                 // timer 1's output
    bool irq_on;              // IRQ is low from cycle irq_at on, maybe a later one
    uint16_t t1_latch;
    uint8_t t2_latch;
    uint16_t t2_held;   // the counter while it counts pulses
    uint32_t irq_at;
    uint32_t t1_end;    // the next cycle in which the counter is $FFFF
    uint32_t t1_last;   // the last such cycle
    uint32_t t2_end;
} d1541_via_t;

typedef struct {
    // The 6502. N is bit 7 or 15 of nz, and Z is set when the low byte is 0.
    uint16_t pc;
    uint8_t a, x, y, s;
    uint8_t id;  // flags I and D, in their places
    uint8_t c, v;
    bool jam;   // stopped by an undocumented opcode, until a reset
    bool late;  // the last instruction was a taken branch in one page
    uint32_t nz;
    // Time.
    uint32_t now;        // the cycle of the next opcode fetch
    uint32_t due;        // from this cycle on there is something to do first
    uint32_t firm;       // the same without the next look at the bus
    uint32_t next;       // `due`, or 0 cycles away while ATN may interrupt
    bool watch;          // ATN may interrupt: look at it before every instruction
    uint32_t until;
    uint32_t sync_next;  // call hooks.sync at the latest
    uint32_t kept;       // last time old cycle numbers were renewed
    // The last 6522 access, and IRQ in that cycle (bit 0) and in the two before.
    bool acc;
    uint8_t acc_irq;
    uint32_t acc_at;
    // No interrupt in this cycle any more, after CLI or PLP.
    bool decided;
    uint32_t decided_at;
    // The bus.
    uint8_t out;       // D1541_OUT_*
    uint8_t jumpers;   // device number - 8, 0 to 3
    bool atn;          // as last seen, at atn_at
    uint32_t atn_at;
    uint32_t ahead;    // longest time between two calls of hooks.sync, in cycles
    const uint8_t *ring;  // d1541_record(), or NULL
    uint32_t ring_at;
    uint32_t seen;
    uint8_t flip;
    // The disk.
    d1541_disk_t disk;
    uint32_t disk_at;    // the disk is up to date to this cycle
    uint32_t disk_next;  // the first cycle that may have a byte_ready
    uint32_t so_at;      // the last byte_ready that reached the 6502
    bool led;
    d1541_via_t via[2];
    const uint8_t *rom;  // 16 KB, $C000 to $FFFF
    d1541_hooks_t hooks;
    uint8_t ram[2048];
} d1541_t;

// Power-on. `rom` and the hooks' code should be in SRAM. `device` is 8 to 11.
// The RAM is cleared. Call d1541_reset() next.
void d1541_init(d1541_t *d, const uint8_t *rom, uint8_t device, const d1541_hooks_t *hooks);
// The reset line goes high before cycle `cycle`; the first opcode is fetched 7
// cycles later. Calls hooks.pull: in reset, the drive pulls CLK and DATA.
void d1541_reset(d1541_t *d, uint32_t cycle);
// For speed, and not needed: a record of the lines, so that the model need not
// call hooks.sync for every look. The lines of cycle c are
// ring[(c + at) % D1541_RING] ^ flip; only the bits D1541_ATN, D1541_CLK and
// D1541_DATA count. hooks.sync then has to set d->seen, with each call, to the
// last cycle that the model may look up by itself: `cycle` or a later one that is
// in the record already. The record has to stay valid from D1541_RING_BACK cycles
// before `cycle` until the next call, which comes when the model wants to look past
// `seen`. With a record the model finds every edge of ATN, in its own cycle; without
// one it misses a pulse between two looks, which are up to `ahead` cycles apart.
#define D1541_RING 256u
#define D1541_RING_BACK 40u
static inline void d1541_record(d1541_t *d, const uint8_t *ring, uint32_t at, uint8_t flip) {
    d->ring = ring;
    d->ring_at = at;
    d->flip = flip;
    d->seen = d->now - 16u;
}
// The jumpers, which the DOS reads once after a reset.
void d1541_set_device(d1541_t *d, uint8_t device);
// Call it after the disk has changed without the model's knowledge (another disk,
// the light barrier), between two calls of d1541_run(): forgets `quiet`.
static inline void d1541_disk_changed(d1541_t *d) {
    d->disk.quiet = 0;
    d->disk_next = d->disk_at + 1u;
}
// Runs until d->now is at least `cycle`. It ends between two instructions, so up
// to 14 cycles later: an interrupt may follow the last instruction.
void d1541_run(d1541_t *d, uint32_t cycle);
// The status register, with bits 4 and 5 set.
uint8_t d1541_status(const d1541_t *d);

#ifdef __cplusplus
}
#endif

#endif
