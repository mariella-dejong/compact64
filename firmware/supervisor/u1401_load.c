// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Client of U1401's load registers, see u1401_load.h.

#include "u1401_load.h"

#include <string.h>

const char *ul_result_name(ul_result_t r) {
    switch (r) {
    case UL_OK:
        return "ok";
    case UL_PENDING:
        return "pending";
    case UL_ERR_ARGS:
        return "args";
    case UL_ERR_LINK:
        return "link";
    case UL_ERR_REFUSED:
        return "refused";
    case UL_ERR_RETRIES:
        return "retries";
    }
    return "unknown";
}

const char *ul_error_name(unsigned e) {
    static const char *const names[] = {"none",    "chunk-crc", "sequence", "range",   "file-crc",
                                        "no-ready", "pointers", "timeout",  "command", "verify",
                                        "ram-cleared"};
    return e < sizeof(names) / sizeof(names[0]) ? names[e] : "unknown";
}

uint16_t ul_crc16(uint16_t crc, const uint8_t *p, size_t n) {
    while (n--) {
        crc ^= (uint16_t)(*p++ << 8);
        for (unsigned b = 0; b < 8; b++) {
            crc = (uint16_t)((crc & 0x8000u) ? ((unsigned)crc << 1) ^ 0x1021u : (unsigned)crc << 1);
        }
    }
    return crc;
}

uint32_t ul_crc32(uint32_t crc, const uint8_t *p, size_t n) {
    crc = ~crc;
    while (n--) {
        crc ^= *p++;
        for (unsigned b = 0; b < 8; b++) {
            crc = crc & 1u ? (crc >> 1) ^ 0xEDB88320u : crc >> 1;
        }
    }
    return ~crc;
}

static ul_result_t put(const ul_link_t *l, const uint8_t *buf, size_t len) {
    return l->write(l->ctx, l->addr, buf, len) == 0 ? UL_OK : UL_ERR_LINK;
}

ul_result_t ul_read_status(const ul_link_t *l, ul_status_t *s) {
    const uint8_t reg = UL_REG_STATUS;
    uint8_t b[UL_STATUS_LEN];
    if (l->write_read(l->ctx, l->addr, &reg, 1, b, sizeof(b)) != 0) {
        return UL_ERR_LINK;
    }
    s->state = b[0];
    s->session = b[1];
    s->next_seq = (uint16_t)(b[2] | b[3] << 8);
    s->error = b[4];
    s->flags = b[5];
    s->req_seq = b[6];
    return UL_OK;
}

ul_result_t ul_peek(const ul_link_t *l, uint16_t addr, uint8_t *buf, unsigned n) {
    if (n == 0 || n > UL_PEEK_MAX) {
        return UL_ERR_ARGS;
    }
    const uint8_t w[4] = {UL_REG_PEEK, (uint8_t)addr, (uint8_t)(addr >> 8), (uint8_t)n};
    if (put(l, w, sizeof(w)) != UL_OK) {
        return UL_ERR_LINK;
    }
    const uint8_t reg = UL_REG_PEEK;
    return l->write_read(l->ctx, l->addr, &reg, 1, buf, n) == 0 ? UL_OK : UL_ERR_LINK;
}

ul_result_t ul_begin(const ul_link_t *l, uint8_t session, uint16_t base, uint32_t len) {
    if (len == 0 || len > UL_MAX_LEN || base + len > 0x10000u) {
        return UL_ERR_ARGS;
    }
    const uint8_t w[8] = {UL_REG_CMD, UL_CMD_BEGIN,      session,           (uint8_t)base, (uint8_t)(base >> 8),
                          (uint8_t)len, (uint8_t)(len >> 8), (uint8_t)(len >> 16)};
    return put(l, w, sizeof(w));
}

ul_result_t ul_chunk(const ul_link_t *l, uint16_t seq, const uint8_t *data, unsigned n) {
    if (n == 0 || n > UL_CHUNK) {
        return UL_ERR_ARGS;
    }
    uint8_t w[1 + 3 + UL_CHUNK + 2];
    w[0] = UL_REG_DATA;
    w[1] = (uint8_t)seq;
    w[2] = (uint8_t)(seq >> 8);
    w[3] = (uint8_t)n;  // 256 is sent as 0
    memcpy(&w[4], data, n);
    const uint16_t crc = ul_crc16(0xFFFFu, &w[1], 3u + n);
    w[4 + n] = (uint8_t)crc;
    w[5 + n] = (uint8_t)(crc >> 8);
    return put(l, w, 6u + n);
}

ul_result_t ul_commit(const ul_link_t *l, uint8_t session, ul_mode_t mode, uint16_t sys, uint32_t crc32) {
    const uint8_t w[10] = {UL_REG_CMD,          UL_CMD_COMMIT,        session,
                           (uint8_t)mode,       (uint8_t)sys,         (uint8_t)(sys >> 8),
                           (uint8_t)crc32,      (uint8_t)(crc32 >> 8), (uint8_t)(crc32 >> 16),
                           (uint8_t)(crc32 >> 24)};
    return put(l, w, sizeof(w));
}

ul_result_t ul_abort(const ul_link_t *l, uint8_t session) {
    const uint8_t w[3] = {UL_REG_CMD, UL_CMD_ABORT, session};
    return put(l, w, sizeof(w));
}

ul_result_t ul_send_start(ul_send_t *s, const ul_link_t *l, uint8_t session, uint16_t base, const uint8_t *data,
                          uint32_t len) {
    memset(s, 0, sizeof(*s));
    s->link = l;
    s->data = data;
    s->len = len;
    s->base = base;
    s->session = session;
    s->chunks = (uint16_t)((len + UL_CHUNK - 1) / UL_CHUNK);
    s->crc32 = ul_crc32(0, data, len);
    s->result = ul_begin(l, session, base, len);
    if (s->result == UL_OK) {
        s->result = UL_PENDING;
        return UL_OK;
    }
    return s->result;
}

// Reads the status and decides where to go on.
static ul_result_t check(ul_send_t *s) {
    s->since_status = 0;
    if (ul_read_status(s->link, &s->status) != UL_OK) {
        return UL_ERR_LINK;
    }
    const ul_status_t *st = &s->status;
    if (st->session != s->session) {
        return UL_ERR_REFUSED;
    }
    if (st->state == UL_STATE_COMPLETE && s->seq >= s->chunks) {
        return UL_OK;
    }
    const bool resend = (st->state == UL_STATE_ERROR || st->state == UL_STATE_RECEIVING) &&
                        (st->error == UL_E_CHUNK_CRC || st->error == UL_E_SEQUENCE || st->error == UL_E_NONE);
    if (!resend || st->next_seq > s->seq || st->next_seq >= s->chunks) {
        return UL_ERR_REFUSED;
    }
    if (st->next_seq < s->seq) {
        // U1401 lost something: send again from where it is.
        if (++s->resends > UL_RETRIES) {
            return UL_ERR_RETRIES;
        }
        s->resends_total++;
        s->seq = st->next_seq;
    }
    return UL_PENDING;
}

ul_result_t ul_send_step(ul_send_t *s) {
    if (s->result != UL_PENDING) {
        return s->result;
    }
    if (s->seq < s->chunks) {
        const uint32_t off = (uint32_t)s->seq * UL_CHUNK;
        const uint32_t n = s->len - off < UL_CHUNK ? s->len - off : UL_CHUNK;
        if (ul_chunk(s->link, s->seq, s->data + off, (unsigned)n) != UL_OK) {
            s->result = UL_ERR_LINK;
            return s->result;
        }
        s->seq++;
        if (++s->since_status < UL_STATUS_EVERY && s->seq < s->chunks) {
            return UL_PENDING;
        }
    }
    const uint16_t before = s->seq;
    const ul_result_t r = check(s);
    if (r == UL_PENDING && s->seq == before && s->seq >= s->chunks) {
        // Everything sent and nothing to resend, but not complete.
        s->result = UL_ERR_REFUSED;
        return s->result;
    }
    if (r == UL_PENDING && s->seq == before) {
        s->resends = 0;  // a clean stretch
    }
    s->result = r;
    return r;
}

ul_result_t ul_write_raw(const ul_link_t *l, uint8_t session, uint16_t addr, const uint8_t *data, uint32_t len,
                         ul_status_t *status) {
    ul_send_t s;
    ul_result_t r = ul_send_start(&s, l, session, addr, data, len);
    while (r == UL_OK || r == UL_PENDING) {
        r = ul_send_step(&s);
        if (r != UL_PENDING) {
            break;
        }
    }
    if (status) {
        *status = s.status;
    }
    if (r != UL_OK) {
        return r;
    }
    if (ul_commit(l, session, UL_MODE_RAW, 0, s.crc32) != UL_OK) {
        return UL_ERR_LINK;
    }
    // U1401 checks and copies a RAW commit in its main loop, right after
    // the write (well under 1 ms for a page): WAITING until then. A pass of
    // that loop can take longer (a console command, a USB stall), so this
    // waits by time, not by a number of reads.
    for (unsigned waited = 0; waited <= UL_RAW_WAIT_MS; waited++) {
        if (waited) {
            l->wait_ms(l->ctx, 1);
        }
        ul_status_t st;
        if (ul_read_status(l, &st) != UL_OK) {
            return UL_ERR_LINK;
        }
        if (status) {
            *status = st;
        }
        if (st.session == session && st.state == UL_STATE_COMMITTED) {
            return UL_OK;
        }
        if (st.state != UL_STATE_WAITING || st.session != session) {
            return UL_ERR_REFUSED;
        }
    }
    return UL_ERR_REFUSED;
}
