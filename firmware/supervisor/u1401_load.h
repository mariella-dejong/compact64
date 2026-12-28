// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's side of the bulk load into U1401's RAM (#97): a client
// for U1401's load registers 0x20 to 0x23 on the I2C link of #229
// (Compact64Link, U1401 at 0x40). Plain C over a small transport, so that
// the host tests run it against a model of U1401.
//
// The protocol (also in README.md, "Direct RAM load"), all numbers little
// endian:
//
//   0x20 LOAD_CMD, write:
//     BEGIN   01 session base(2) length(3)      length 1 to 65536; drops
//                                                any older session
//     COMMIT  02 session mode sys(2) crc32(4)   crc32 of the whole file
//     ABORT   03 session
//   0x21 LOAD_DATA, write: seq(2) n(1, 0 = 256) data(n) crc16(2)
//     crc16 is CRC-16/CCITT-FALSE (poly 0x1021, init 0xFFFF) over seq, n
//     and the data. Chunk seq holds bytes seq * 256 on of the file; every
//     chunk but the last has 256 bytes.
//   0x22 LOAD_STATUS, read 8 bytes:
//     state session next_seq(2) error flags req_seq reserved
//   0x23 PEEK: write addr(2) n(1, 1 to 64), then read n bytes of RAM.
//
// U1401 keeps the file in a staging buffer and touches the C64's RAM only
// at COMMIT, after checking the CRC-32. In mode RAW it copies at once; in
// the other modes it waits until BASIC is idle at READY (at most 5 s),
// checks the BASIC pointers, copies, and then starts the program as the
// mode says (the design comment on #97, "Starting the program the way LOAD
// and RUN would"). It drops a session after 1 s without a chunk.

#ifndef U1401_LOAD_H
#define U1401_LOAD_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define UL_ADDR 0x40u  // U1401 on the supervisor's I2C0 (LINK_ADDR_U1401)

#define UL_REG_CMD 0x20u
#define UL_REG_DATA 0x21u
#define UL_REG_STATUS 0x22u
#define UL_REG_PEEK 0x23u

#define UL_CMD_BEGIN 0x01u
#define UL_CMD_COMMIT 0x02u
#define UL_CMD_ABORT 0x03u

#define UL_CHUNK 256u
#define UL_PEEK_MAX 64u
#define UL_MAX_LEN 65536u
#define UL_STATUS_LEN 8u
#define UL_RETRIES 3u        // resends of one chunk before giving up
#define UL_STATUS_EVERY 16u  // chunks between status reads
#define UL_RAW_WAIT_MS 50u   // longest wait for a RAW commit, which U1401 does in its main loop

// Start modes of COMMIT.
typedef enum {
    UL_MODE_RAW = 0,        // copy at once: no READY wait, no pointers (the launcher's mailbox)
    UL_MODE_NONE = 1,       // at READY: EAL, FA = 8; nothing typed
    UL_MODE_BASIC = 2,      // at READY: VARTAB, EAL, relink, FA = 8, types RUN and Return
    UL_MODE_SYS = 3,        // at READY: EAL, FA = 8, types SYS<sys> and Return
    UL_MODE_AUTOSTART = 4,  // at READY: EAL, FA = 8, types Return only
} ul_mode_t;

// LOAD_STATUS state.
typedef enum {
    UL_STATE_IDLE = 0,
    UL_STATE_RECEIVING = 1,
    UL_STATE_COMPLETE = 2,   // every byte is in, waiting for COMMIT
    UL_STATE_WAITING = 3,    // COMMIT taken, waiting for READY
    UL_STATE_COMMITTED = 4,  // copied (and started, as the mode says)
    UL_STATE_ERROR = 5,      // error says why; the C64's RAM is untouched
} ul_state_t;

// LOAD_STATUS error.
typedef enum {
    UL_E_NONE = 0,
    UL_E_CHUNK_CRC = 1,    // a chunk with a bad CRC-16 (resend from next_seq)
    UL_E_SEQUENCE = 2,     // a chunk out of order (resend from next_seq)
    UL_E_RANGE = 3,        // base + length past $FFFF, or a chunk past the end
    UL_E_FILE_CRC = 4,     // the CRC-32 of COMMIT does not match
    UL_E_NO_READY = 5,     // BASIC did not become idle at READY within 5 s
    UL_E_POINTERS = 6,     // TXTTAB is not $0801 or the keyboard buffer is not empty
    UL_E_TIMEOUT = 7,      // no chunk for 1 s: session dropped
    UL_E_COMMAND = 8,      // unknown command, wrong session or mode, or COMMIT too early
    UL_E_VERIFY = 9,       // the RAM did not read back right after the copy
    UL_E_CLEARED = 10,     // a cold reset cleared the RAM before the commit was done
} ul_error_t;

// LOAD_STATUS flags.
#define UL_FLAG_READY 0x01u     // BASIC is idle at READY now
#define UL_FLAG_REQUEST 0x02u   // REQ_SEQ of the launcher changed since the last status read
#define UL_FLAG_LAUNCHER 0x04u  // the launcher's REQ_MAGIC is "LNCH"
#define UL_FLAG_STARTED 0x08u   // after a start mode: the input loop stopped, the program runs

typedef struct {
    uint8_t state, session, error, flags, req_seq;
    uint16_t next_seq;
} ul_status_t;

// The transport: 7-bit address, 0 on success, negative on a bus error (no
// ACK, timeout, bus held). write_read is a write, a repeated start and a
// read.
typedef struct {
    int (*write)(void *ctx, uint8_t addr, const uint8_t *buf, size_t len);
    int (*write_read)(void *ctx, uint8_t addr, const uint8_t *w, size_t wlen, uint8_t *r, size_t rlen);
    void *ctx;
    uint8_t addr;
    // Waits; used between the status reads after a RAW commit.
    void (*wait_ms)(void *ctx, uint32_t ms);
} ul_link_t;

typedef enum {
    UL_OK = 0,
    UL_PENDING,      // ul_send_step(): more to send
    UL_ERR_ARGS,
    UL_ERR_LINK,     // the transport failed
    UL_ERR_REFUSED,  // U1401 reports an error (ul_status_t.error)
    UL_ERR_RETRIES,  // a chunk was refused UL_RETRIES times
} ul_result_t;

const char *ul_result_name(ul_result_t r);
const char *ul_error_name(unsigned e);

uint16_t ul_crc16(uint16_t crc, const uint8_t *p, size_t n);  // start with 0xFFFF
uint32_t ul_crc32(uint32_t crc, const uint8_t *p, size_t n);  // start with 0, IEEE 802.3

ul_result_t ul_read_status(const ul_link_t *l, ul_status_t *s);
ul_result_t ul_peek(const ul_link_t *l, uint16_t addr, uint8_t *buf, unsigned n);
ul_result_t ul_begin(const ul_link_t *l, uint8_t session, uint16_t base, uint32_t len);
ul_result_t ul_chunk(const ul_link_t *l, uint16_t seq, const uint8_t *data, unsigned n);
ul_result_t ul_commit(const ul_link_t *l, uint8_t session, ul_mode_t mode, uint16_t sys, uint32_t crc32);
ul_result_t ul_abort(const ul_link_t *l, uint8_t session);

// Sending a file in steps, so that the main loop keeps running: one chunk
// per ul_send_step() (about 6.5 ms at 400 kHz). It reads the status every
// UL_STATUS_EVERY chunks and after the last, and resends from next_seq
// when U1401 asks for it.
typedef struct {
    const ul_link_t *link;
    const uint8_t *data;
    uint32_t len, crc32;
    uint16_t base, seq, chunks;
    uint8_t session;
    unsigned since_status, resends, resends_total;
    ul_status_t status;  // the last one read
    ul_result_t result;
} ul_send_t;

// Sends BEGIN. UL_OK: go on with ul_send_step().
ul_result_t ul_send_start(ul_send_t *s, const ul_link_t *l, uint8_t session, uint16_t base, const uint8_t *data,
                          uint32_t len);
// UL_PENDING while there is more; UL_OK once U1401 has every byte (state
// COMPLETE); otherwise the error.
ul_result_t ul_send_step(ul_send_t *s);

// A short write that is copied at once (mode RAW), whole: BEGIN, the
// chunks, COMMIT, then the status until COMMITTED: U1401 reports WAITING
// until its main loop has checked and copied it, at most UL_RAW_POLLS
// reads. For the launcher's mailbox.
ul_result_t ul_write_raw(const ul_link_t *l, uint8_t session, uint16_t addr, const uint8_t *data, uint32_t len,
                         ul_status_t *status);

#ifdef __cplusplus
}
#endif

#endif
