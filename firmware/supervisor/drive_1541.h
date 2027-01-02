// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The emulated 1541 (#408) on the supervisor's pins: the model of its
// electronics and disk (Compact64Drive) in real time on core 1, and what it needs
// from the hardware. drive.cpp decides when it runs, and handles the requests from
// core 0.
//
// Time. A state machine samples ATN, CLK and DATA once per microsecond, and the DMA
// puts the samples into a ring of 256. The DMA's transfer count is the clock of
// the drive: cycle n is sample n. So the model always sees the bus as it was in the
// cycle that it is working on, also when it is behind, and it waits when it
// is ahead. Nothing in it depends on when core 1 gets to do it, except how late an
// output reaches the bus. It has nothing to do with the C64's clock, as
// the crystal of a real drive.
//
// Outputs. A 6522 changes its outputs at the end of the cycle of the write, which
// is also when it samples its inputs. So an output goes out as soon as the
// sample of that cycle is there.
//
// The gate that pulls DATA while ATN and ATNA differ is a state machine of its own,
// see drive_1541.pio.

#ifndef SV_DRIVE_1541_H
#define SV_DRIVE_1541_H

#include "drive.h"

#if SV_DRIVE

#include <stdbool.h>
#include <stdint.h>

// ---- Core 0 ----

// Claims two state machines of PIO1, a DMA channel and a few words of its program
// memory. False: not free, so there is no emulation.
bool d41_init(const drive_1541_disk_t *disk);

// For the `drive` command and the LED.
typedef struct {
    uint32_t cycles;     // of the drive
    uint32_t worst;      // us behind real time, at most. Up to 4 is normal: the model
                         // looks at ATN a few cycles late, in the samples
    uint32_t late;       // how often it got further behind than D41_LATE_US
    uint32_t worst_out;  // us that an output was late, at most
    uint32_t lost;       // looks at samples that were not in the ring any more
    uint16_t pc;
    uint8_t half;        // the head, in half tracks
    bool motor, led, jam;
} d41_status_t;
#define D41_LATE_US 5u
d41_status_t d41_status(void);

// ---- Core 1, all from RAM ----

// Takes the pins over, with the lines released and the drive in reset, without a
// disk. rom: 16 KB in RAM.
void d41_begin(const uint8_t *rom);
// Gives the pins back to the SIO, with the lines released.
void d41_end(void);
// It stands still. The lines are released: ~RESET is low, or the drive is off; or, with
// `pull`, CLK and DATA are low, as from a real drive in reset.
void d41_stop(bool pull);
// Reset goes high. As in a real drive, CLK and DATA are low until the ROM has
// set up the ports.
void d41_start(uint8_t device);
// Runs for D41_SLICE cycles, in real time.
void d41_run(void);
#define D41_SLICE 64u
// Around a time in which core 1 does nothing. The drive does not notice it.
uint32_t d41_pause(void);
void d41_resume(uint32_t paused);
// The disk of drive_1541_disk_t goes in (true), if there is one, or out.
void d41_insert(bool in);
// The light barrier of the write protect sensor.
void d41_cover(bool covered);
// The head is writing.
bool d41_writing(void);
bool d41_motor(void);
// Some of what it has written is not on the card.
bool d41_unsaved(void);

#endif

#endif
