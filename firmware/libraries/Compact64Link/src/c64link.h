// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's link to the controllers (#229): an I2C target on I2C0
// (GPIO40 SDA, GPIO41 SCL on U1401, U1501 and U1601), for #48, #53, #156
// and #97. Core 0 serves it, either polled (the CIA controllers, from the
// port pin watcher) or from the I2C0 interrupt (U1401, whose core 0 has
// interrupts on). Core 1 and its bus loop are not touched.
//
// Transactions: a write is [addr+W][reg][data...], a read is
// [addr+W][reg][Sr][addr+R][data...]. In a plain register the number goes
// up by one per byte. A block register (SINK, and 0x20 to 0x2F where the
// firmware has a handler, #97) takes the whole write, up to LINK_BLOCK_MAX
// bytes, and hands it to a handler on core 0 at the STOP. Reads of a block
// register go to the firmware's handler byte by byte (0xFF without one).
//
// Registers:
//
//   0x00 ID        r   0xC6 in every Compact 64 controller
//   0x01 UNIT      r   1: U1401 (RAM and ROM), 2: U1501 (CIA 1), 3: U1601 (CIA 2)
//   0x02 VERSION   r   firmware version, major
//   0x03 MINOR     r   firmware version, minor
//   0x04 PROTOCOL  r   version of this register map, 1
//   0x05 CAPS      r   bit 0: bulk load into RAM (#97); bit 1: USB keyboard (#12);
//                      bit 2: the launcher hotkey in EVENTS (#12, #97)
//   0x06 STATUS    r   bit 0: ready (the bus loop runs); bit 1: PHI2 ran
//                      since the last read of STATUS (always 0 on U1401,
//                      which does not count cycles); bit 2: the last write
//                      of SETTINGS was taken
//   0x07 ERROR     r   the last error (LINK_ERR_*), 0 once read
//   0x08 SETTINGS  rw  per unit. CIA: bit 0 NTSC (TOD reference 60 Hz,
//                      #156). A write with a bit the unit does not have is
//                      dropped whole, clears TAKEN and sets ERROR to 5.
//                      U1401 has no settings: read only there, reads as 0
//   0x09 EVENTS    rw  things that happened, each bit set by the firmware
//                      (link_set_event()) and kept until the supervisor
//                      writes a 1 to it (write 1 to clear; reads do not
//                      clear it, so several readers and a lost read are
//                      harmless). An event that happens again between the
//                      read and the clear is cleared with the first one, so
//                      a bit says "at least once", not how often. Bit 0:
//                      the launcher hotkey was pressed on U1501's USB
//                      keyboard (#12, #97); bit 1: the disk swap key (#99).
//                      Bits 2 to 7 are 0, so
//                      0xFF means a firmware without this register.
//   0x0A SOURCES   r   0x0A to 0x0D: build ID (#358, firmware/build_id.py), the
//                      hash of the firmware's sources, highest byte first.
//                      0: built without an ID; 0xFFFFFFFF: a firmware from
//                      before these registers. The version does not depend
//                      on it: it is for the log only
//   0x0F SCRATCH   rw  for tests of the link
//   0x10 CYCLES    r   0x10 to 0x13: PHI2 cycles so far, little endian, taken
//                      when 0x10 is read (0 on U1401, which does not count them)
//   0x14 OPTIONS   r   0x14 to 0x17: the second part of the build ID, the hash
//                      of the build options, as SOURCES
//   0x18 SINK_OK   r   0x18 and 0x19: SINK blocks that were right
//   0x1A SINK_BAD  r   0x1A and 0x1B: SINK blocks that were not
//   0x1C TARGET    r   what the firmware was built for (#386): LINK_TARGET_BOARD
//                      the main board, LINK_TARGET_BENCH a bench board, whose
//                      pins it drives differently. 0: not said; 0xFF: a
//                      firmware from before these registers
//   0x1D MHZ       r   0x1D and 0x1E: the clock it was built for, in MHz, highest
//                      byte first
//   0x1F SINK      w   block: LINK_SINK_LEN bytes whose sum is 0 mod 256, for
//                      tests of long writes (the bench, the supervisor's
//                      self-test)
//   0x20 to 0x2F       block registers of U1401 (link_config_t.bulk):
//                      0x20 to 0x27 are for the bulk load (#97)
//   0x28 ROMS      r   block, U1401 only: its ROM images (#52), LINK_ROMS_LEN
//                      bytes: LINK_ROMS_... flags, the flags inverted, the
//                      first 8 bytes of the SHA-256 of all three images, which
//                      images came from the EEPROM (bits as in the flags), and
//                      what U1401 found there (LINK_ROMS_EE_...)
//   0x29 CLEAR     rw  block, U1401 only: RAM and colour RAM back to their
//                      contents after U1401's power-on, for a cold reset
//                      (#88), while ~RESET is low. Write LINK_CLEAR_REQUEST,
//                      a number that differs from the last request's, and a
//                      byte that makes the sum 0 mod 256. Read
//                      LINK_CLEAR_LEN bytes: the state (LINK_CLEAR_...), the
//                      number of the request it is about, and the byte that
//                      makes the sum 0. The RAM must never be cleared while
//                      the 6510 runs, and U1401 does not see ~RESET. So it
//                      drops a request that it cannot begin within
//                      LINK_CLEAR_MAX_AGE_MS (LINK_CLEAR_EXPIRED; ask again
//                      with a new number), and the supervisor keeps ~RESET
//                      low for at least 100 ms after its last request
//   0x2A STORE     rw  block, U1401's board build only: writes the ROM images
//                      in the staging buffer of the bulk load (#97) into the
//                      EEPROM (#52), only on the supervisor's command, while
//                      ~RESET is low. First BEGIN with address 0 and 20 KB,
//                      and all chunks, but no COMMIT. Then write
//                      LINK_STORE_REQUEST, a number that differs from the last
//                      request's, the images that are there (bits as in
//                      ROMS), the CRC-32 of the 20 KB (4 bytes), and a byte
//                      that makes the sum 0 mod 256. Read LINK_STORE_READ_LEN
//                      bytes: the state (LINK_STORE_...), the number of the
//                      request, its error (c64rs_error_t or
//                      LINK_STORE_E_STAGE), 1 if the EEPROM had the same
//                      images already, and the byte that makes the sum 0
//
// Other registers read as 0xFF. A write to a register that does not exist
// or cannot be written is ACKed but dropped, and sets ERROR: RP2350's I2C
// target cannot NACK a single byte while a transaction runs (its
// SLV_DATA_NACK_ONLY may only change while it is idle), and a target cannot
// NACK a read at all. So the supervisor reads ERROR after a write it cares
// about. Only a wrong address is NACKed.
//
// Clock stretching: the target holds SCL low when a read request waits for
// core 0 and when its receive FIFO is full (IC_CON.RX_FIFO_FULL_HLD_CTRL). Nothing is lost, a transaction only
// takes longer. The upper bound is in the README of the bench (#229) for each
// controller; the supervisor's timeout should be 10 ms.

#ifndef C64LINK_H
#define C64LINK_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define LINK_GPIO_SDA 40
#define LINK_GPIO_SCL 41

#define LINK_ADDR_U1401 0x40  // 7-bit addresses on the supervisor's I2C0
#define LINK_ADDR_U1501 0x41
#define LINK_ADDR_U1601 0x42

#define LINK_REG_ID 0x00
#define LINK_REG_UNIT 0x01
#define LINK_REG_VERSION 0x02
#define LINK_REG_MINOR 0x03
#define LINK_REG_PROTOCOL 0x04
#define LINK_REG_CAPS 0x05
#define LINK_REG_STATUS 0x06
#define LINK_REG_ERROR 0x07
#define LINK_REG_SETTINGS 0x08
#define LINK_REG_EVENTS 0x09
#define LINK_REG_SOURCES 0x0A  // #358, 4 bytes
#define LINK_REG_SCRATCH 0x0F
#define LINK_REG_CYCLES 0x10
#define LINK_REG_OPTIONS 0x14  // #358, 4 bytes
#define LINK_REG_SINK_OK 0x18
#define LINK_REG_SINK_BAD 0x1A
#define LINK_REG_TARGET 0x1C
#define LINK_REG_MHZ 0x1D
#define LINK_REG_SINK 0x1F
#define LINK_REG_BULK_FIRST 0x20  // #97
#define LINK_REG_BULK_LAST 0x2F
#define LINK_REG_ROMS 0x28   // #52
#define LINK_REG_CLEAR 0x29  // #88
#define LINK_REG_STORE 0x2A  // #52

#define LINK_ID 0xC6
#define LINK_TARGET_BENCH 1  // TARGET
#define LINK_TARGET_BOARD 2
#define LINK_PROTOCOL 1
#define LINK_UNIT_U1401 1
#define LINK_UNIT_U1501 2
#define LINK_UNIT_U1601 3
#define LINK_CAPS_BULK_LOAD 0x01u
#define LINK_CAPS_USB_KEYBOARD 0x02u
#define LINK_CAPS_HOTKEY 0x04u
#define LINK_STATUS_READY 0x01u
#define LINK_STATUS_PHI2 0x02u
#define LINK_STATUS_TAKEN 0x04u
#define LINK_ROMS_LEN 12u
#define LINK_ROMS_BASIC 0x01u  // the image is there and its checksum is right
#define LINK_ROMS_KERNAL 0x02u
#define LINK_ROMS_CHAR 0x04u
#define LINK_ROMS_ALL 0x07u
#define LINK_ROMS_STUB_BASIC 0x10u  // it is a stub of rom_image.py
#define LINK_ROMS_STUB_KERNAL 0x20u
#define LINK_ROMS_STUB_CHAR 0x40u
#define LINK_ROMS_EE_OK 0u         // a whole set
#define LINK_ROMS_EE_EMPTY 1u      // no set
#define LINK_ROMS_EE_DAMAGED 2u    // the header or an image is damaged
#define LINK_ROMS_EE_NO_ANSWER 3u  // the EEPROM does not answer, or its bus is stuck
#define LINK_ROMS_EE_PARTIAL 4u    // a set without some of the images
#define LINK_CLEAR_LEN 3u
#define LINK_CLEAR_REQUEST 0xC1u
#define LINK_CLEAR_IDLE 0u  // no request since power-on
#define LINK_CLEAR_WORKING 1u
#define LINK_CLEAR_DONE 2u
#define LINK_CLEAR_EXPIRED 3u  // dropped: U1401 came to it too late
// U1401 begins a clear within this time of the request, or not at all.
#define LINK_CLEAR_MAX_AGE_MS 20u
#define LINK_STORE_WRITE_LEN 8u
#define LINK_STORE_READ_LEN 5u
#define LINK_STORE_REQUEST 0xE5u
#define LINK_STORE_IDLE 0u  // no request since power-on
#define LINK_STORE_WORKING 1u
#define LINK_STORE_DONE 2u
#define LINK_STORE_FAILED 3u
#define LINK_STORE_E_STAGE 0x40u  // no complete 20 KB in the staging buffer, or another CRC-32
#define LINK_SETTINGS_NTSC 0x01u
#define LINK_EVENT_HOTKEY 0x01u  // the launcher hotkey (firmware/cia/launch_hotkey.h)
#define LINK_EVENT_SWAP 0x02u    // the disk swap key, there too

#define LINK_ERR_UNKNOWN 1    // write to a register that does not exist
#define LINK_ERR_READ_ONLY 2  // write to a register that cannot be written
#define LINK_ERR_TOO_LONG 3   // block longer than LINK_BLOCK_MAX
#define LINK_ERR_ABORT 4      // the master stopped a read early (TX_ABRT)
#define LINK_ERR_VALUE 5      // SETTINGS with a bit this unit does not have

#define LINK_BLOCK_MAX 320
#define LINK_SINK_LEN 256

// A block for one of 0x20 to 0x2F, on core 0, from link_service() or the
// interrupt, at the end of the write. `sum` is the sum of the bytes mod 256.
// The buffer is free again when the handler returns. While it runs the
// target holds SCL at the next byte, so it may take a while on U1401 (its
// time adds to the stretch), but only a few hundred clocks on the CIA
// controllers, whose port pins wait meanwhile.
// A handler says with link_reject() that it did not take a write.
typedef void (*link_block_fn)(uint8_t reg, const uint8_t *data, size_t len, uint8_t sum);
// A read of one of 0x20 to 0x2F: byte `index` of the answer, on core 0.
typedef uint8_t (*link_read_fn)(uint8_t reg, uint32_t index);

typedef struct {
    uint8_t addr, unit, version, minor, caps;
    uint8_t settings;          // the LINK_SETTINGS_* bits this unit takes; 0: none, SETTINGS is read only
    uint32_t (*cycles)(void);  // PHI2 cycles so far, or NULL; not from flash
    link_block_fn bulk;        // handlers for 0x20 to 0x2F (#97), or NULL
    link_read_fn bulk_read;
    // The interrupt of I2C0 on this core (U1401), or false: the caller
    // calls link_service() (the CIA controllers).
    bool irq;
} link_config_t;

typedef struct {
    uint32_t services, reads, writes, stops, aborts, rejected, blocks;
} link_stats_t;

// Core 0: I2C0 as the target, with the pull-ups on (2.2k on the board).
void link_start(const link_config_t *cfg);
// Core 0, polled builds: serves the target. Short (about 100 clocks a byte,
// plus a block's handler); call it whenever SCL is low or link_busy is set.
void link_service(void);
extern volatile bool link_busy;  // in a transaction: call link_service()

// The build ID (c64build.h), after link_start() and before the firmware
// reports that it is ready. Not in link_config_t, whose copy would then move
// the variables of the bus loops in RAM.
void link_set_build(uint32_t sources, uint32_t options);
// What the firmware was built for (LINK_TARGET_*) and F_CPU in MHz; at the
// same place as link_set_build().
void link_set_target(uint8_t target, uint32_t mhz);
void link_set_status(uint8_t bits, bool on);
// Sets bits of EVENTS (LINK_EVENT_*); the supervisor clears them. From
// core 0, also with the I2C0 interrupt on. Runs from flash, as
// link_set_status() does: not for the port pin watcher's quick path.
void link_set_event(uint8_t bits);
// From the handler of a block (link_config_t.bulk): the write was not taken.
// Sets ERROR (LINK_ERR_*), as for every other register, and counts it.
void link_reject(uint8_t err);
// Core 0: true once after the supervisor wrote SETTINGS, with the value.
// The caller sets LINK_STATUS_TAKEN when it has applied it.
bool link_settings(uint8_t *v);
void link_stats(link_stats_t *out);
void link_clear(void);

#ifdef __cplusplus
}
#endif

#endif
