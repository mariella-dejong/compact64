// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A disk drive on CIA 2's serial bus, for the CIA bench test (#184): the
// drive side of a 2-bit fast loader, and the bus lines as CIA 2 sees them.
// Portable C: the exerciser uses it (gen_cia.c), and so does the host test
// tools/cia/test/drive.c.
//
// The protocol is a common kind of fast loader. The drive pulls DATA low
// while it is busy and lets go when it has a byte ready. The C64 waits for
// DATA high, then pulls ATN as a strobe. The drive sees ATN in its wait loop
// (one look every `poll` drive cycles), waits `lead` cycles and puts the
// byte on CLK (bit 6 of $DD00) and DATA (bit 7) two bits at a time, a pair
// every `period` drive cycles, low bits first; a released line is a 1. Then
// it pulls DATA again (busy), waits for ATN released, and `gap` cycles later
// is ready with the next byte. The C64 reads $DD00 at fixed cycles after its
// ATN write, `first` cycles after it and then every `space` cycles, shifts
// the pairs together with LSR and EOR, as fast loaders do, and stores the
// byte. cia_drive_proto() picks the numbers so that each read falls in the
// middle of its pair whatever the drive's poll jitter, except in the
// `offset` programs, whose reads land anywhere in a pair, near its edges
// too.
//
// The drive's clock is its own: 1 MHz, against the C64's 0.985 MHz (PAL), so
// its edges drift through the C64's cycles. A line on the bus is low when
// either side pulls it. The C64's pulls (CIA 2's outputs through U1602) come
// `bus` after the CIA changes them, and reach CIA 2's own inputs (PA6, PA7)
// that way too.
//
// Times are in ticks, whatever unit the caller uses, as uint32_t that may
// wrap.

#ifndef EXERCISER_CIA_DRIVE_H
#define EXERCISER_CIA_DRIVE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Bus lines, as bits: pulled low (1) or not.
#define CIA_BUS_ATN 1u
#define CIA_BUS_CLK 2u
#define CIA_BUS_DATA 4u

// The C64's pulls from CIA 2's port A outputs (cia_pa_out(): 1 where an
// input): PA3 to PA5 high pull ATN, CLK and DATA through U1602, and so does
// PA6 or PA7 as an output set low.
static inline uint8_t cia_bus_pulls(uint8_t pa_out) {
    return (uint8_t)(((pa_out & 0x08u) ? CIA_BUS_ATN : 0u) |
                     (((pa_out & 0x10u) || !(pa_out & 0x40u)) ? CIA_BUS_CLK : 0u) |
                     (((pa_out & 0x20u) || !(pa_out & 0x80u)) ? CIA_BUS_DATA : 0u));
}

// The protocol of one batch.
typedef struct {
    // Drive side, in drive cycles.
    uint8_t poll;    // its wait loop: sees ATN 0 to poll - 1 cycles late
    uint8_t lead;    // from seeing ATN to the first pair
    uint8_t period;  // per pair
    uint8_t gap;     // from seeing ATN released to ready
    // C64 side (cia_cpu.c), in C64 cycles.
    uint8_t first;   // from the ATN write to the first read of $DD00 (4, or 6 and up)
    uint8_t space;   // between two reads (8, or 10 and up)
    uint8_t base;    // $DD00 bits 0 to 2 (VIC-II bank, PA2)
    bool offset;     // `first` moved by up to half a pair: reads near the edges
    bool ack;        // after a byte the C64 pulls CLK and reads it back
    uint8_t ack_wait;  // ... from that write to the read (4, or 6 and up)
    bool nmi;        // timer A NMIs, the handler reads ICR
    uint8_t nmi_latch;
} cia_drive_proto_t;

// Picks a protocol from seed. c64_cycle: a C64 cycle in drive cycles (1.015
// on PAL, 0.978 on NTSC); bus: the C64's delay to the bus in drive cycles.
void cia_drive_proto(uint32_t seed, float c64_cycle, float bus, cia_drive_proto_t *pr);

#define CIA_DRIVE_LOG 256u
#define CIA_DRIVE_QUEUE 16u

typedef struct {
    cia_drive_proto_t pr;
    uint32_t rng;
    // Clock: tick k at t0 + k * period.
    uint32_t t0;
    float period;
    uint32_t k, next;
    // The C64's pulls: now, and changes to come.
    uint8_t c64;
    uint32_t q_t[CIA_DRIVE_QUEUE];
    uint8_t q_v[CIA_DRIVE_QUEUE];
    unsigned q_head, q_n;
    uint8_t c64_last;   // the last one queued
    // Drive.
    uint8_t own;        // CLK and DATA it pulls
    uint8_t state, poll_ctr, wait, pair, byte;
    uint8_t low;        // CLK and DATA on the bus, as last reported
    uint32_t overflow;  // C64 changes lost: the queue was full
    // The bytes sent, in order, and when each started (its first pair).
    uint32_t sent;
    uint8_t log[CIA_DRIVE_LOG];
    uint32_t log_t[CIA_DRIVE_LOG];
} cia_drive_t;

// The drive starts busy, with DATA pulled, its clock's first tick at t0 and
// a tick every `period` ticks. c64: the C64's pulls before t0.
void cia_drive_init(cia_drive_t *d, const cia_drive_proto_t *pr, uint32_t seed, uint32_t t0, float period,
                    uint8_t c64);
// The C64 pulls `pulls` from tick t on (t not before the last call's).
void cia_drive_c64(cia_drive_t *d, uint32_t t, uint8_t pulls);
// Runs until tick `until` (not included). Returns true with the next change
// of CLK or DATA on the bus before it, its tick and the lines then low;
// false when there is none.
bool cia_drive_next(cia_drive_t *d, uint32_t until, uint32_t *t, uint8_t *low);
// CLK and DATA on the bus as reported so far.
static inline uint8_t cia_drive_low(const cia_drive_t *d) { return d->low; }

#ifdef __cplusplus
}
#endif

#endif
