// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// U1401's side of the direct RAM load (#97): the load registers 0x20 to
// 0x23 on the supervisor's I2C link (Compact64Link, #229), as the
// supervisor's client firmware/supervisor/u1401_load.h defines them (the
// protocol is there and in firmware/supervisor/README.md, "Protocol with
// U1401").
//
// Plain C. The C64's RAM is reached through two hooks (on U1401:
// bus_ram[] to read, bus_poke() to write both copies of a byte), so the
// host tests (tools/load/test) run it against a byte array and the real
// supervisor client over a fake link.
//
// Where it runs, on U1401:
//   - c64load_block() and c64load_read() are the link's bulk handlers,
//     called from the I2C0 interrupt on core 0. They stay short: a chunk is
//     checked (CRC-16 from a table, a few thousand clocks) and copied into the
//     staging buffer, and a COMMIT is only recorded.
//   - c64load_poll() runs in core 0's main loop: timeouts, the READY
//     detector (a few RAM reads every 10 ms), the CRC-32 and the copy into
//     the RAM image of a commit. All of the long work runs with interrupts
//     on, so that the link answers meanwhile (the supervisor's transfers
//     time out after 25 ms): a BEGIN during the CRC-32 is noticed and ends
//     the commit, and while the staging buffer is relinked or copied
//     (`busy`), commands and chunks are dropped and counted
//     (stats.refused), so that nothing changes it. A supervisor that sends
//     a BEGIN then sees another session in the status and reports it; it
//     never does while it waits for a commit. Only the short state changes
//     take the lock hooks (interrupts off on core 0). The status reads
//     WAITING until the copy is done. stats.commit_us and copy_us have the
//     times.
//   - Core 1 and its bus loop are not touched: the READY detector reads
//     RAM contents, it does not watch the bus.
//
// READY detection (differs from the design comment on #97, which had core
// 1 store the address of every RAM write): the screen editor waits for a
// key at READY with BLNSW ($CC) = 0 and NDX ($C6) = 0, the cursor in
// column 0 (PNTR, $D3), and "READY." on the screen row above the cursor
// (TBLX, $D6; screen page HIBASE, $0288). These locations are the same in
// all stock KERNAL revisions. All of it must hold for ready_ms in a row,
// and only after the detector has seen it not hold once since BEGIN: an
// old READY left in RAM while the C64 is held in reset does not count,
// because the KERNAL's RAMTAS clears pages 0 and 2 right after the reset.
// So a commit at READY needs a reset of the C64 after BEGIN, which the
// supervisor always gives.
//
// Concurrent writes. The 6510 keeps running during a commit. At READY it
// waits for a key in the editor's loop, which writes BLNSW ($CC) and
// $0292 and nothing else, and every 1/60 s or 1/50 s the KERNAL's
// interrupt writes the zero page, pages 2 and 3 (keyboard), the stack and
// the cursor's screen and colour RAM bytes. The commit therefore copies in
// the quiet time right after an interrupt (tick_delay_ms, tick_late_ms).
// The next one comes 16.4 ms after it, so the copy into RAM must take less
// than about 8 ms (stats.copy_us_max); the line links are set before, and
// the read back comes after it. A file that covers $CC or $0292 has those bytes overwritten by the
// editor's loop; no normal program loads there. RAW commits (the
// launcher's mailbox) copy at once: the launcher does not write its answer
// area while it waits for the answer.

#ifndef C64LOAD_H
#define C64LOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

// The protocol (the same values as firmware/supervisor/u1401_load.h).
#define C64LOAD_REG_CMD 0x20u
#define C64LOAD_REG_DATA 0x21u
#define C64LOAD_REG_STATUS 0x22u
#define C64LOAD_REG_PEEK 0x23u
#define C64LOAD_CMD_BEGIN 0x01u
#define C64LOAD_CMD_COMMIT 0x02u
#define C64LOAD_CMD_ABORT 0x03u
#define C64LOAD_CHUNK 256u
#define C64LOAD_PEEK_MAX 64u
#define C64LOAD_STATUS_LEN 8u
#define C64LOAD_STAGE_SIZE 65536u

enum {
    C64LOAD_MODE_RAW = 0,
    C64LOAD_MODE_NONE = 1,
    C64LOAD_MODE_BASIC = 2,
    C64LOAD_MODE_SYS = 3,
    C64LOAD_MODE_AUTOSTART = 4,
};

enum {
    C64LOAD_IDLE = 0,
    C64LOAD_RECEIVING = 1,
    C64LOAD_COMPLETE = 2,
    C64LOAD_WAITING = 3,   // COMMIT taken: checking, waiting for READY, copying
    C64LOAD_COMMITTED = 4,
    C64LOAD_ERROR = 5,
};

enum {
    C64LOAD_E_NONE = 0,
    C64LOAD_E_CHUNK_CRC = 1,
    C64LOAD_E_SEQUENCE = 2,
    C64LOAD_E_RANGE = 3,
    C64LOAD_E_FILE_CRC = 4,
    C64LOAD_E_NO_READY = 5,
    C64LOAD_E_POINTERS = 6,
    C64LOAD_E_TIMEOUT = 7,
    C64LOAD_E_COMMAND = 8,
    C64LOAD_E_VERIFY = 9,
    C64LOAD_E_CLEARED = 10,
};

#define C64LOAD_FLAG_READY 0x01u
#define C64LOAD_FLAG_REQUEST 0x02u
#define C64LOAD_FLAG_LAUNCHER 0x04u
#define C64LOAD_FLAG_STARTED 0x08u

// The launcher's mailbox (firmware/launcher/mailbox.inc).
#define C64LOAD_MB_REQ 0xCF00u
#define C64LOAD_MB_MAGIC (C64LOAD_MB_REQ + 4u)

typedef struct {
    // The C64's RAM. poke writes every copy of the byte (U1401: bus_ram and
    // the VIC-II's table, bus_poke()).
    uint8_t (*peek)(void *ctx, uint16_t addr);
    void (*poke)(void *ctx, uint16_t addr, uint8_t value);
    // The same for n bytes from src, for the copy of a commit (U1401:
    // bus_poke_block(), which runs from RAM). NULL: poke for each byte.
    void (*poke_block)(void *ctx, uint16_t addr, const uint8_t *src, uint32_t n);
    // A microsecond clock for the times in the stats, or NULL.
    uint32_t (*micros)(void *ctx);
    // Around poll's changes: no bulk handler may run in between (U1401:
    // interrupts off on core 0). NULL if the handlers cannot interrupt poll.
    uint32_t (*lock)(void *ctx);
    void (*unlock)(void *ctx, uint32_t saved);
    void *ctx;
    uint8_t *stage;            // C64LOAD_STAGE_SIZE bytes
    uint32_t chunk_timeout_ms; // receiving: no chunk for this long drops the session (1000)
    uint32_t ready_timeout_ms; // a commit gives up if READY does not come (5000)
    uint32_t ready_ms;         // READY must hold this long (200)
    uint32_t sample_ms;        // READY detector period (10)
    // The commit at READY waits for the KERNAL's interrupt (TIME, $A0 to
    // $A2, counts at its start) and copies tick_delay_ms to tick_late_ms
    // after it: the interrupt, which writes pages 0 to 3 and the screen, is
    // over by then, and the next one is 16 ms or more away. 0: no wait.
    uint32_t tick_delay_ms;    // 4
    uint32_t tick_late_ms;     // 8
    uint32_t tick_timeout_ms;  // no tick for this long: copy without it (100)
} c64load_config_t;

typedef struct {
    uint32_t begins, chunks, chunk_errors, commits, raw_commits, errors, peeks, status_reads;
    uint32_t refused;          // commands and chunks dropped while a commit was busy
    // The last commit and the longest: from its start (READY held, or at
    // once for RAW) to COMMITTED, and the copy of the file into RAM alone.
    uint32_t commit_us, commit_us_max, copy_us, copy_us_max;
    uint32_t commit_tick_ms;   // the last commit at READY: ms after the interrupt (or ~0u: none seen)
} c64load_stats_t;

typedef struct {
    c64load_config_t cfg;
    // The session; written by the handlers and by poll under the lock.
    volatile uint8_t state, session, error;
    volatile uint16_t next;
    uint16_t base;
    uint32_t len;
    volatile bool commit_pending;
    bool crc_checked;            // the CRC-32 of the pending commit was right
    volatile bool busy;          // poll works on the staging buffer: the handlers leave the session alone
    volatile uint32_t generation; // counts BEGINs: poll's CRC-32 outside the lock checks it
    uint8_t mode;
    uint16_t sys;
    uint32_t crc32;
    volatile uint32_t t_chunk;   // ms of the last good chunk (from the handler's clock)
    uint32_t t_commit;
    // READY detector
    bool ready, was_not_ready;
    uint32_t t_ready, t_sample;
    // The KERNAL's interrupt: the last value of $A2 and when it changed
    uint8_t jiffy;
    bool tick_seen;
    uint32_t t_tick;
    // After a start mode: the typed keys were taken
    bool typed, started;
    // PEEK
    uint16_t peek_addr;
    uint8_t peek_n;
    // STATUS snapshot of the read in progress
    uint8_t snap[C64LOAD_STATUS_LEN];
    uint8_t seen_req;
    c64load_stats_t stats;
} c64load_t;

void c64load_default_config(c64load_config_t *cfg);
void c64load_init(c64load_t *t, const c64load_config_t *cfg);

// The link's bulk write handler for 0x20 to 0x2F (reg, data, len), at the
// STOP of a write; now_ms is the time. Short; from an interrupt.
void c64load_block(c64load_t *t, uint8_t reg, const uint8_t *data, size_t len, uint32_t now_ms);
// The link's bulk read handler: byte `index` of a read of `reg`. Index 0
// takes a snapshot of the status (and clears the request flag).
uint8_t c64load_read(c64load_t *t, uint8_t reg, uint32_t index);
// Core 0's main loop, often (every pass): the work of a commit, the READY
// detector, the timeouts.
void c64load_poll(c64load_t *t, uint32_t now_ms);

// The C64's RAM has been cleared, for a cold reset (#88): drops a commit that
// has not been done yet, with C64LOAD_E_CLEARED. It would write its file
// into the clean RAM: a RAW commit at the next poll, any other one at the
// READY after the reset. A file that is only staged stays, and may be
// committed later. Call it from the loop that calls c64load_poll(), right
// after the clearing, so that it also catches a COMMIT that came during it.
void c64load_ram_cleared(c64load_t *t);

// For another use of a file that is staged: the ROM images on their way to the
// EEPROM (#52). Returns the staging buffer if a session of `len` bytes is
// complete, without a COMMIT, and has this CRC-32; else NULL. Until
// c64load_release(), the handlers then leave the buffer alone (`busy`).
// c64load_release() ends the session. Both from the loop that calls
// c64load_poll().
const uint8_t *c64load_take(c64load_t *t, uint32_t len, uint32_t crc32);
void c64load_release(c64load_t *t);

// The READY signature in RAM now (see above).
bool c64load_ready_now(const c64load_t *t);

uint16_t c64load_crc16(uint16_t crc, const uint8_t *p, size_t n);  // CCITT-FALSE, from 0xFFFF
uint32_t c64load_crc32(uint32_t crc, const uint8_t *p, size_t n);  // IEEE, from 0

#ifdef __cplusplus
}
#endif

#endif
