// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The device side of the CBM serial bus (IEC) for the virtual drive (#99):
// ATN, LISTEN, TALK, UNLISTEN, UNTALK, secondary addresses, the byte
// handshake with EOI, and the turnaround to talker. Plain C without pins or
// clocks: the caller passes the time and the lines, and gets back the lines
// the device pulls. The supervisor calls iec_step() in a tight loop on core
// 1 (hw.cpp, drive.cpp); the host test calls it from a model of the C64.
//
// Sources for the protocol and its timing:
// - Commodore 64 Programmer's Reference Guide (1982), chapter 6, "Serial
//   bus", the timing chart and its table of minimum, typical and maximum
//   times (Tat, Th, Tne, Ts, Tv, Tf, Tr, Tbb, Tye, Tei, Try, Tpr, Ttk, Tdc,
//   Tda, Tfr), with the note that Tv and Tpr must be at least 60 us for an
//   external device to be a talker.
// - Jim Butterfield, "How the VIC/64 serial bus works", Compute! issue 38,
//   July 1983, page 178: the sequence of the handshake, EOI and turnaround.
// - The C64 KERNAL serial routines (LISTN, TALK, SECND, TKSA, CIOUT, ACPTR,
//   UNTLK, UNLSN at $ED09 to $EE13), for what the C64 actually does:
//   timeouts of 256 cycles for EOI and 1 ms for the frame handshake, and no
//   timeout while it waits for a talker.
//
// The device's own times, iec_timing_t, default to the typical values of
// the chart, and to 60 us or more where the note asks for it.

#ifndef VD_IEC_H
#define VD_IEC_H

#include <stdbool.h>
#include <stdint.h>

#include "dos.h"

#ifdef __cplusplus
extern "C" {
#endif

// Bus lines, as bits: 1 = pulled low. The same bits as the CIA bench's
// drive model (firmware/bench/exerciser/cia_drive.h).
#define IEC_ATN 1u
#define IEC_CLK 2u
#define IEC_DATA 4u

typedef struct {
    uint16_t setup_us;     // Ts, talker: bit on DATA while CLK is pulled (typ 70)
    uint16_t valid_us;     // Tv, talker: CLK released, bit valid (60 or more)
    uint16_t between_us;   // Tbb, talker: frame handshake to the next byte (100 or more)
    uint16_t respond_us;   // Tne, talker: ready for data to the first bit (typ 40, max 200)
    uint16_t turn_us;      // Ttk, turnaround: CLK released to CLK taken over (20 to 100)
    uint16_t turn_hold_us; // Tda, turnaround: CLK held before the first byte (80 or more)
    uint16_t eoi_us;       // Tye, listener: no bit for this long means EOI (200 or more)
    uint16_t eoi_hold_us;  // Tei, listener: DATA pulled to acknowledge EOI (60 or more)
    uint16_t frame_us;     // Tf, talker: longest wait for the listener's frame handshake
} iec_timing_t;

extern const iec_timing_t iec_timing_default;

typedef enum {
    IEC_IDLE,         // released; waits for ATN
    IEC_ATN_RX,       // ATN: listening for command bytes
    IEC_RX,           // listener: receiving data bytes
    IEC_TURN,         // talker: waiting for the C64 to hand over CLK
    IEC_TX,           // talker: sending bytes
    IEC_TX_DONE,      // talker with nothing (more) to send: released
} iec_mode_t;

typedef struct {
    // Counters, for the `drive` command and the tests.
    uint32_t atn;         // ATN sequences seen
    uint32_t rx, tx;      // bytes received (with and without ATN), bytes sent
    uint32_t eoi_rx, eoi_tx;
    uint32_t frame_errors;  // a listener that did not acknowledge a byte
    uint32_t aborts;      // bytes cut off by ATN
    // The longest time between two calls of iec_step(): the time the device
    // may answer late. The real-time budget of the loop that calls it.
    uint32_t gap_max_us;
} iec_stats_t;

typedef struct {
    iec_timing_t t;
    dos_t *dos;
    uint8_t device;     // from dos->device; 0: switched off
    iec_mode_t mode;
    bool listener, talker;  // addressed
    bool ignore;        // this ATN is for another device
    bool rx_pending;    // a byte received, for the DOS in the next call
    uint8_t talk_sa;    // secondary address of the talk channel
    // The byte level, one of the states in iec.c.
    uint8_t state;
    uint32_t t0;        // when the state began
    uint8_t byte, bits;
    uint16_t hold;      // T_HOLD: its length
    bool eoi;           // receiving: EOI seen; sending: this byte is the last
    uint8_t pulls;      // IEC_CLK and IEC_DATA as pulled now
    uint32_t last_now;
    bool started;
    // While true, iec_step() calls nothing of the DOS (which runs from
    // flash, while the flash is being written, #111): it holds the line it
    // holds, which the C64 waits for without a timeout, and answers ATN.
    // The caller sets it; the deferred work is done once it is false again.
    bool hold_dos;
    bool advance_pending;  // a byte acknowledged while hold_dos was set
    iec_stats_t stats;
} iec_t;

// Power-on or bus reset: lines released, DOS reset by the caller.
void iec_init(iec_t *d, dos_t *dos, const iec_timing_t *t);
// The lines are `low` at `now` (us, may wrap). Returns IEC_CLK and IEC_DATA
// to pull from now on. Call it at least every few us; the timing above has
// a margin of about 10 us for late calls.
uint8_t iec_step(iec_t *d, uint32_t now, uint8_t low);

// Nothing is under way on the bus for this device, and nothing has been for
// at least `us`: the time to change the disk. A talker that has sent its last
// byte counts too, as the KERNAL sends no UNTALK after FILE NOT FOUND.
bool iec_idle(const iec_t *d, uint32_t now, uint32_t us);

const char *iec_mode_name(iec_mode_t mode);

#ifdef __cplusplus
}
#endif

#endif
