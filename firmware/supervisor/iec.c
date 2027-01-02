// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The device side of the CBM serial bus, see iec.h.

#include "iec.h"

// The bus loop runs from RAM on the board, so that a miss in the XIP cache
// (core 0's code and data compete for it) cannot eat into the 20 us
// budget. The DOS stays in flash: it is called only at byte boundaries,
// while the device holds CLK or DATA.
#if defined(ARDUINO_ARCH_RP2040) || defined(PICO_ON_DEVICE)
#include "pico.h"
#define IEC_FAST(f) __not_in_flash_func(f)
#else
#define IEC_FAST(f) f
#endif

const iec_timing_t iec_timing_default = {
    .setup_us = 70,      // Ts typical
    .valid_us = 70,      // Tv: 60 or more for a talker; 70 leaves 10 us for late calls
    .between_us = 100,   // Tbb minimum
    .respond_us = 40,    // Tne typical; also within Try (60 max) after EOI
    .turn_us = 30,       // Ttk typical
    .turn_hold_us = 100, // Tda: 80 or more
    .eoi_us = 250,       // Tye typical; the C64 waits 256 cycles before EOI
    .eoi_hold_us = 80,   // Tei: 60 or more
    .frame_us = 1000,    // Tf maximum
};

// Byte-level states.
enum {
    // Receiving (ATN commands and data).
    R_ATN,        // ATN: DATA pulled; waits for the C64 to pull CLK as talker
    R_HOLD,       // DATA pulled: busy, or the last byte acknowledged; waits for CLK released
    R_READY,      // DATA released: ready for data; waits for CLK pulled, or EOI
    R_EOI,        // DATA pulled for eoi_hold_us: EOI acknowledged
    R_READY_EOI,  // DATA released again; waits for CLK pulled
    R_BIT_LOW,    // waits for CLK released: the bit is valid
    R_BIT_HIGH,   // waits for CLK pulled: the end of the bit
    R_IGNORE,     // ATN for another device: the byte acknowledged, then released
    // Turnaround to talker.
    T_TURN,       // DATA pulled; waits for the C64 to release CLK
    T_TAKE,       // CLK released for turn_us; then takes CLK
    // Sending.
    T_HOLD,       // CLK pulled, waits `hold` us, then asks the DOS for a byte
    T_READY,      // CLK released: ready to send; waits for DATA released
    T_EOI_WAIT,   // the last byte: waits for the listener's EOI acknowledge
    T_EOI_ACK,    // DATA pulled by the listener; waits for it released
    T_RESPOND,    // waits respond_us, then pulls CLK
    T_SETUP,      // CLK pulled, the bit on DATA
    T_VALID,      // CLK released: the bit is valid
    T_FRAME,      // all bits sent; waits for the listener to pull DATA
};

// Settle time between a CLK change and a DATA change in the same direction
// of the handshake, so that the C64 never reads a new bit with the old
// clock level (the two lines go through separate gates of U1602).
#define IEC_SKEW_US 2u

// After the device releases DATA at the end of a byte, the line rises
// through the 1k pull-ups into the cable, the TVS diodes and the drives'
// inputs: tens to hundreds of nanoseconds. A low DATA counts as the
// listener's acknowledge only this long after the release, so that the
// device never takes its own pull for it.
#define IEC_RELEASE_US 3u

// A device that is not addressed by a LISTEN or TALK under ATN acknowledges
// that byte, then lets go of the bus until ATN ends, as the 1541 does. So
// if nobody has the number, the C64 finds DATA released at the secondary
// address and reports DEVICE NOT PRESENT. The acknowledge is held long
// enough for the C64's 1 ms frame handshake loop to see it, through a bad
// line, and released well before its next look at DATA, 1 ms later.
#define IEC_IGNORE_HOLD_US 200u

const char *iec_mode_name(iec_mode_t mode) {
    switch (mode) {
    case IEC_IDLE:
        return "idle";
    case IEC_ATN_RX:
        return "atn";
    case IEC_RX:
        return "listening";
    case IEC_TURN:
        return "turnaround";
    case IEC_TX:
        return "talking";
    case IEC_TX_DONE:
        return "talked";
    default:
        return "?";
    }
}

void iec_init(iec_t *d, dos_t *dos, const iec_timing_t *t) {
    *d = (iec_t){0};
    d->t = t ? *t : iec_timing_default;
    d->dos = dos;
    d->device = dos ? dos->device : 0;
    d->mode = IEC_IDLE;
}

static void IEC_FAST(go)(iec_t *d, uint8_t state, uint32_t now) {
    d->state = state;
    d->t0 = now;
}

static void IEC_FAST(command)(iec_t *d, uint8_t b) {
    dos_t *dos = d->dos;
    if (b == 0x3F) {  // UNLISTEN
        if (d->listener) {
            dos_unlisten(dos);
        }
        d->listener = false;
    } else if (b == 0x5F) {  // UNTALK
        d->talker = false;
    } else if ((b & 0xE0) == 0x20) {  // LISTEN n
        if (d->listener) {
            dos_unlisten(dos);
        }
        d->listener = (b & 0x1F) == d->device;
        dos->refuse = false;
        if (d->listener) {
            d->talker = false;
        } else {
            d->ignore = true;
        }
    } else if ((b & 0xE0) == 0x40) {  // TALK n: there is one talker
        if ((b & 0x1F) == d->device) {
            if (d->listener) {
                dos_unlisten(dos);
            }
            d->listener = false;
            d->talker = true;
            d->talk_sa = 0;
        } else {
            d->talker = false;
            d->ignore = true;
        }
    } else if ((b & 0x60) == 0x60) {  // secondary: $60 data, $E0 CLOSE, $F0 OPEN
        if (d->listener) {
            dos_listen(dos, b);
        } else if (d->talker) {
            d->talk_sa = b & 0x0F;
        }
    }
}

// The device has received a byte.
static void IEC_FAST(received)(iec_t *d) {
    d->stats.rx++;
    if (d->eoi) {
        d->stats.eoi_rx++;
    }
    if (d->mode == IEC_ATN_RX) {
        command(d, d->byte);
    } else if (d->mode == IEC_RX) {
        dos_byte_in(d->dos, d->byte, d->eoi);
        if (d->dos->refuse) {  // the disk is full
            d->listener = false;
            d->pulls = 0;
            d->mode = IEC_IDLE;
        }
    }
}

static void IEC_FAST(release_all)(iec_t *d, iec_mode_t mode) {
    d->pulls = 0;
    d->mode = mode;
}

static void IEC_FAST(atn_start)(iec_t *d, uint32_t now) {
    if (d->mode == IEC_TX && d->state != T_HOLD) {
        d->stats.aborts++;  // a byte cut off; the DOS sends it again
    }
    d->stats.atn++;
    d->ignore = false;
    d->device = d->dos->device;  // "U0>" takes effect at the next ATN
    d->mode = IEC_ATN_RX;
    d->pulls = IEC_DATA;  // "I am here", within Tat (1 ms)
    go(d, R_ATN, now);
}

static void IEC_FAST(atn_end)(iec_t *d, uint32_t now) {
    if (d->listener && d->dos->refuse) {  // DEVICE NOT PRESENT for the C64, see dos.c
        d->listener = false;
        release_all(d, IEC_IDLE);
    } else if (d->listener) {
        d->mode = IEC_RX;
        d->pulls = IEC_DATA;
        go(d, R_HOLD, now);
    } else if (d->talker) {
        d->mode = IEC_TURN;
        d->pulls = IEC_DATA;
        go(d, T_TURN, now);
    } else {
        release_all(d, IEC_IDLE);
    }
}

// Receiving one byte; `low` as seen before this call's change.
static void IEC_FAST(rx_step)(iec_t *d, uint32_t now, uint8_t low) {
    const uint32_t dt = now - d->t0;
    switch (d->state) {
    case R_ATN:
        if (low & IEC_CLK) {
            go(d, R_HOLD, now);
        }
        break;
    case R_HOLD:
        if (!(low & IEC_CLK) && !d->dos->busy) {  // the talker is ready to send
            d->pulls &= (uint8_t)~IEC_DATA;
            d->eoi = false;
            d->byte = 0;
            d->bits = 0;
            go(d, R_READY, now);
        }
        break;
    case R_READY:
        if (low & IEC_CLK) {
            go(d, R_BIT_LOW, now);
        } else if (dt >= d->t.eoi_us) {
            d->eoi = true;
            d->pulls |= IEC_DATA;
            go(d, R_EOI, now);
        }
        break;
    case R_EOI:
        if (dt >= d->t.eoi_hold_us) {
            d->pulls &= (uint8_t)~IEC_DATA;
            go(d, R_READY_EOI, now);
        }
        break;
    case R_READY_EOI:
        if (low & IEC_CLK) {
            go(d, R_BIT_LOW, now);
        }
        break;
    case R_BIT_LOW:
        if (!(low & IEC_CLK)) {  // valid: a released DATA is a 1, low bit first
            d->byte = (uint8_t)((d->byte >> 1) | ((low & IEC_DATA) ? 0x00 : 0x80));
            go(d, R_BIT_HIGH, now);
        }
        break;
    case R_BIT_HIGH:
        if (low & IEC_CLK) {
            if (++d->bits == 8) {
                d->pulls |= IEC_DATA;  // frame handshake, within Tf
                go(d, R_HOLD, now);
                d->rx_pending = true;  // to the DOS in the next call, after the handshake is out
            } else {
                go(d, R_BIT_LOW, now);
            }
        }
        break;
    case R_IGNORE:
        if (dt >= IEC_IGNORE_HOLD_US) {
            d->pulls = 0;
        }
        break;
    default:
        go(d, R_HOLD, now);
        break;
    }
}

static void IEC_FAST(tx_step)(iec_t *d, uint32_t now, uint8_t low) {
    const uint32_t dt = now - d->t0;
    switch (d->state) {
    case T_TURN:
        if (!(low & IEC_CLK)) {
            go(d, T_TAKE, now);
        }
        break;
    case T_TAKE:
        if (dt >= d->t.turn_us) {
            d->pulls = IEC_CLK;
            d->mode = IEC_TX;
            d->hold = d->t.turn_hold_us;
            go(d, T_HOLD, now);
        }
        break;
    case T_HOLD: {
        if (dt < d->hold || d->hold_dos) {
            break;  // CLK stays pulled: not ready to send
        }
        bool eoi = false;
        switch (dos_peek(d->dos, d->talk_sa, &d->byte, &eoi)) {
        case DOS_READY:
            d->eoi = eoi;
            d->pulls = 0;  // ready to send
            go(d, T_READY, now);
            break;
        case DOS_NONE:
            release_all(d, IEC_TX_DONE);  // the C64 times out: ST bit 1
            break;
        case DOS_PENDING:
            break;
        }
        break;
    }
    case T_READY:
        if (!(low & IEC_DATA)) {  // every listener is ready for data
            go(d, d->eoi ? T_EOI_WAIT : T_RESPOND, now);
        }
        break;
    case T_EOI_WAIT:
        if (low & IEC_DATA) {
            go(d, T_EOI_ACK, now);
        }
        break;
    case T_EOI_ACK:
        if (!(low & IEC_DATA)) {
            go(d, T_RESPOND, now);
        }
        break;
    case T_RESPOND:
        if (dt >= d->t.respond_us) {
            d->pulls = IEC_CLK;
            d->bits = 0;
            go(d, T_SETUP, now);
        }
        break;
    case T_SETUP:
        if (dt >= IEC_SKEW_US) {
            if ((d->byte >> d->bits) & 1u) {
                d->pulls &= (uint8_t)~IEC_DATA;
            } else {
                d->pulls |= IEC_DATA;
            }
        }
        if (dt >= d->t.setup_us && dt >= IEC_SKEW_US) {
            d->pulls &= (uint8_t)~IEC_CLK;
            go(d, T_VALID, now);
        }
        break;
    case T_VALID:
        if (dt >= d->t.valid_us) {
            d->pulls |= IEC_CLK;
            go(d, ++d->bits == 8 ? T_FRAME : T_SETUP, now);
        }
        break;
    case T_FRAME:
        // Released at IEC_SKEW_US; a low DATA from IEC_SKEW_US + IEC_RELEASE_US
        // on is the listener's.
        if (!(d->pulls & IEC_DATA) && dt >= IEC_SKEW_US + IEC_RELEASE_US && (low & IEC_DATA)) {  // acknowledged
            d->stats.tx++;
            if (d->eoi) {
                d->stats.eoi_tx++;
            }
            if (d->hold_dos) {
                d->advance_pending = true;  // done at the next step without hold_dos
            } else {
                dos_advance(d->dos, d->talk_sa);
            }
            if (d->eoi) {
                release_all(d, IEC_TX_DONE);
            } else {
                d->hold = d->t.between_us;
                go(d, T_HOLD, now);
            }
        } else if (dt >= IEC_SKEW_US) {
            d->pulls &= (uint8_t)~IEC_DATA;
            if (dt >= d->t.frame_us) {
                d->stats.frame_errors++;
                release_all(d, IEC_TX_DONE);
            }
        }
        break;
    default:
        break;
    }
}

bool IEC_FAST(iec_idle)(const iec_t *d, uint32_t now, uint32_t us) {
    return (d->mode == IEC_IDLE || d->mode == IEC_TX_DONE) && !d->rx_pending && !d->advance_pending && now - d->t0 >= us;
}

uint8_t IEC_FAST(iec_step)(iec_t *d, uint32_t now, uint8_t low) {
    if (d->started && now - d->last_now > d->stats.gap_max_us) {
        d->stats.gap_max_us = now - d->last_now;
    }
    d->last_now = now;
    d->started = true;
    if (!d->dos || d->dos->device == 0) {  // switched off
        release_all(d, IEC_IDLE);
        d->listener = d->talker = d->rx_pending = d->advance_pending = false;
        return 0;
    }
    if (d->hold_dos) {
        if (d->rx_pending) {
            return d->pulls;  // DATA stays pulled: busy, which also answers ATN
        }
    } else if (d->advance_pending) {
        d->advance_pending = false;
        dos_advance(d->dos, d->talk_sa);
    }
    if (d->rx_pending) {
        d->rx_pending = false;
        received(d);
        if (d->ignore && d->mode == IEC_ATN_RX) {
            go(d, R_IGNORE, now);
        }
        return d->pulls;
    }
    const bool atn = (low & IEC_ATN) != 0;
    if (atn && d->mode != IEC_ATN_RX) {
        atn_start(d, now);
        return d->pulls;
    }
    if (!atn && d->mode == IEC_ATN_RX) {
        atn_end(d, now);
        return d->pulls;
    }
    switch (d->mode) {
    case IEC_ATN_RX:
    case IEC_RX:
        rx_step(d, now, low);
        break;
    case IEC_TURN:
    case IEC_TX:
        tx_step(d, now, low);
        break;
    default:
        d->pulls = 0;
        break;
    }
    return d->pulls;
}
