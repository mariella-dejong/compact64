// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Bus loop of the RAM and ROM controller (U1401). The reads run in PIO
// state machines fed by DMA (bus.pio); core 1 runs with interrupts off and
// serves the rest of the accesses of the 6510 and the VIC-II (bus.c).

#ifndef U1401_BUS_H
#define U1401_BUS_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// Where the VIC-II bank comes from (#241, an option for a decision; build
// with DEFS=BUS_BANK_SOURCE=n):
//   0  the ~VA14 and ~VA15 pins, which CIA 2 (U1601) drives (the default)
//   1  the 6510's writes to CIA 2's PRA and DDRA ($DD00 and $DD02 and their
//      mirrors up to $DDFF), which U1401 sees on the bus: the bank is ready
//      when PHI2 falls at the end of the write, whatever the pull-ups do
//   2  the pins, as 0, and the writes worked out as 1, to compare them
// Modes 1 and 2 count the writes and the mismatches with the pins (stats).
#ifndef BUS_BANK_SOURCE
#define BUS_BANK_SOURCE 0
#endif
#if BUS_BANK_SOURCE < 0 || BUS_BANK_SOURCE > 2
#error "BUS_BANK_SOURCE: 0, 1 or 2"
#endif

// Counters of the accesses core 1 serves, written by core 1 only, except
// bank_fixes. Reads served by the state machines are not counted.
typedef struct {
    uint32_t ram_write;
    uint32_t rom_read;     // BASIC and KERNAL
    uint32_t color_read;
    uint32_t color_write;
    // BUS_BANK_SOURCE 1 and 2:
    uint32_t bank_writes;    // writes to CIA 2's PRA or DDRA
    uint32_t bank_mismatch;  // ... at which the pins did not show the bank worked out before it
    uint32_t bank_fixes;     // CIA 2 resets seen on the pins (bus_bank_poll(), core 0)
    uint32_t bank_vectors;   // resets seen as reads of the reset vector, $FFFC and $FFFD
} bus_stats_t;

extern volatile bus_stats_t bus_stats;

// Memory served on the bus (layout in c64bus_pins.h).
extern uint8_t bus_ram[];
extern uint8_t *const bus_color;
extern uint8_t *const bus_rom;

// aec_settle: delay loops (about 3 clocks each) after AEC is seen high
// before a low ~COLORAM counts as a 6510 colour RAM access, so that the
// CPLD's ~COLORAM of the VIC-II cycle, which rises after AEC, is not taken
// for one.
extern volatile uint32_t bus_aec_settle;

// Debug build (BUS_TRACE_PINS=1, firmware/build.sh TRACE_PINS=1): GPIO45 is
// high while core 1 serves an access, from seeing the select to letting go
// of the bus. The exerciser's trace shows it. The heartbeat is off in this
// build.
#ifndef BUS_TRACE_PINS
#define BUS_TRACE_PINS 0
#endif

// Drive strength of D0 to D7 and COLORD0 to COLORD3 at start. The bench
// build uses 2 mA with slow edges: faster ones glitched the address lines
// that the watchers sample over the bench's ribbon cable (0.03 to 4 % wrong
// VIC-II bytes), and the light load there makes these cost no measurable
// time. The board build (U1401_BOARD) uses 4 mA with slow edges: 12 mA with
// fast edges had read errors on the bench, and 4 mA reaches the levels in
// time up to about 100 pF (#323). If the prototype's data bus is too slow
// (#158), try 8 mA next, at build time or over SWD (u1401_board.drive_* in
// u1401.ino).
#ifndef U1401_BOARD
#define U1401_BOARD 0
#endif
#ifndef U1401_DRIVE_MA
#define U1401_DRIVE_MA (U1401_BOARD ? 4u : 2u)
#endif
#ifndef U1401_DRIVE_FAST
#define U1401_DRIVE_FAST 0
#endif

// Rebuilds the tables derived from bus_ram and bus_rom (the VIC-II's view
// of RAM, the character ROM table), after `fill`.
void bus_rebuild_tables(void);

// Writes one byte of RAM from core 0 (the direct RAM load, #97): bus_ram
// and the VIC-II's table, as a 6510 write does. Core 1's bus loop is not
// involved; its accesses take priority on the bus fabric. If the 6510
// writes the same byte at the same moment, one of the two values wins, and
// both copies hold that one (bus_poke reads bus_ram back until it stays).
void bus_poke(uint32_t addr, uint8_t value);
// The same for n bytes from src, from RAM so that no flash miss slows it.
// It stops at $FFFF.
void bus_poke_block(uint32_t addr, const uint8_t *src, uint32_t n);
// Bytes where the VIC-II's table differs from bus_ram (a check for the
// bench); `repair` copies bus_ram over them.
uint32_t bus_vic_mismatches(bool repair);

// Sets up the pins, state machines and DMA. D0 to D7 and COLORD0 to
// COLORD3 stay inputs until bus_set_drivers(true).
void bus_init_pins(void);
// Hands D0 to D7 and COLORD0 to COLORD3 to the PIO drivers (true), or makes
// them plain inputs (false). Safe to call from core 0 while bus_run() runs.
void bus_set_drivers(bool on);
// Drive strength (2, 4, 8 or 12 mA, rounded down) and slew of the pins in
// `mask`: bits 0 to 7 for D0 to D7, bits 8 to 11 for COLORD0 to COLORD3.
void bus_set_drive(unsigned ma, bool fast, uint32_t mask);
void bus_set_sync_bypass(bool on);
void bus_run(void);  // never returns

// BUS_BANK_SOURCE 1 and 2: U1401 does not see ~RESET, and a reset sets
// CIA 2's PRA and DDRA to 0 (bank 0, both lines released) without a write.
// Two rules take up a reset:
// - Core 1: a KERNAL read of $FFFD in the cycle after one of $FFFC (the 6510
//   fetching its reset vector; also a JMP ($FFFC), after which the KERNAL
//   writes both registers anyway). A program that copies or adds up the
//   KERNAL reads the two at least four cycles apart, and U1401 may see
//   nothing of the cycles between. So the time decides: one cycle is at most
//   BUS_VECTOR_US on a microsecond timer, four are more, also at 110 % speed.
//   A cartridge that reads the KERNAL by DMA, a byte in every cycle, still
//   looks like a reset. This rule sees every reset that starts from
//   the KERNAL, also one in bank 0, after which the copies would otherwise
//   keep the old values: a later write of only PRA or only DDRA would then
//   give the wrong bank.
// - Core 0, bus_bank_poll(), as often as it can: when both lines have been
//   high for BUS_BANK_RESET_US without a write to port A while the bank
//   worked out from the writes is another. This also sees a reset whose
//   vector comes from a cartridge (Ultimax), but not one in bank 0.
// Not seen: a reset in bank 0 with an Ultimax cartridge. Before mode 1 can
// be the default, the supervisor should tell U1401 of each reset (#229).
#define BUS_BANK_RESET_US 20u
#define BUS_VECTOR_US 2u
void bus_bank_poll(void);
// BUS_BANK_SOURCE 1 and 2, core 0: CIA 2's port A as after a reset, for
// `fill` (the bench's exerciser starts its own the same way).
void bus_bank_reset(void);

#ifdef __cplusplus
}
#endif

#endif
