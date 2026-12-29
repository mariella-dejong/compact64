// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual Datasette (#101): timing, PIO words and the deck. See c64tape.h.

#include "c64tape.h"

#include <math.h>
#include <string.h>

#ifndef M_PI
#define M_PI 3.14159265358979323846
#endif

// ---- Clocks ---------------------------------------------------------------------

uint32_t c64tape_recording_hz(uint8_t platform, uint8_t video) {
    switch (platform) {
    case 0:  // C64
        switch (video) {
        case 1:
            return C64TAPE_NTSC_PHI2_HZ;
        case 2:
            return 1022730u;  // old NTSC (6567R56A)
        case 3:
            return 1023440u;  // PAL-N
        default:
            return C64TAPE_PAL_PHI2_HZ;
        }
    case 1:  // VIC-20
        return video == 1 ? 1022727u : 1108405u;
    case 2:  // C16, Plus/4
        return video == 1 ? 894886u : 886724u;
    default:
        return C64TAPE_PAL_PHI2_HZ;
    }
}

void c64tape_default_config(c64tape_config_t *cfg, uint32_t pio_hz, uint32_t target_phi2_hz) {
    memset(cfg, 0, sizeof(*cfg));
    cfg->pio_hz = pio_hz;
    cfg->target_phi2_hz = target_phi2_hz ? target_phi2_hz : C64TAPE_PAL_PHI2_HZ;
    cfg->timing = C64TAPE_REALTIME;
    cfg->max_low_us = C64TAPE_MAX_LOW_US;
}

// ---- Pulses ---------------------------------------------------------------------

void c64tape_pulses_init(c64tape_pulses_t *p, const c64img_tap_t *tap, uint32_t max_low) {
    memset(p, 0, sizeof(*p));
    c64img_tap_stream(tap, &p->stream);
    p->version = tap->version;
    p->max_low = max_low ? max_low : 1u;
}

void c64tape_pulses_seek(c64tape_pulses_t *p, uint32_t off, uint64_t t) {
    c64img_tap_seek(&p->stream, off);
    p->t = t;
    p->have_next = false;
    p->done = false;
}

bool c64tape_pulses_next(c64tape_pulses_t *p, c64tape_edge_t *e) {
    if (p->done) {
        return false;
    }
    if (p->version == 2) {
        // Half waves: released for the first, low for the second.
        const uint32_t off = c64img_tap_tell(&p->stream);
        const uint32_t h1 = c64img_tap_next(&p->stream);
        const uint32_t h2 = h1 ? c64img_tap_next(&p->stream) : 0;
        if (!h2) {
            p->done = true;  // the end; a single half wave left over is dropped
            return false;
        }
        e->start = p->t;
        e->start_off = off;
        e->fall = p->t + h1;
        e->low = h2;
        p->t = e->fall + h2;
        return true;
    }
    if (!p->have_next) {
        p->next_off = c64img_tap_tell(&p->stream);
        p->next = c64img_tap_next(&p->stream);
        p->have_next = true;
    }
    if (!p->next) {
        p->done = true;
        return false;
    }
    e->start = p->t;
    e->start_off = p->next_off;
    e->fall = p->t + p->next;
    // The low time belongs to the next pulse: half of it, at most max_low.
    const uint32_t off = c64img_tap_tell(&p->stream);
    const uint32_t n = c64img_tap_next(&p->stream);
    uint32_t low = n ? n / 2u : p->max_low;
    if (low > p->max_low) {
        low = p->max_low;
    }
    e->low = low ? low : 1u;
    p->t = e->fall;
    p->next = n;
    p->next_off = off;
    return true;
}

// Where the next pulse starts: its time and its offset in the data.
static void pulses_where(const c64tape_pulses_t *p, uint64_t *t, uint32_t *off) {
    *t = p->t;
    *off = p->have_next ? p->next_off : c64img_tap_tell(&p->stream);
}

// ---- PIO words -------------------------------------------------------------------

void c64tape_words_init(c64tape_words_t *w, uint64_t base, uint32_t rec_hz, uint32_t pio_hz) {
    w->base = base;
    w->rec_hz = rec_hz;
    w->pio_hz = pio_hz;
    // The program starts at its first pull: 2 m + 5 cycles to the first
    // falling edge, as if a rising edge had been one cycle earlier.
    w->rise = -1;
}

uint64_t c64tape_words_cycle(const c64tape_words_t *w, uint64_t t) {
    const uint64_t dt = t > w->base ? t - w->base : 0;
    // dt * pio_hz stays below 2^64 for 15 hours of tape at 300 MHz.
    return (dt * w->pio_hz + w->rec_hz / 2u) / w->rec_hz;
}

static uint32_t steps(int64_t d) {
    if (d <= 0) {
        return 0;
    }
    const int64_t n = (d + 1) / (int64_t)C64TAPE_PIO_STEP;  // to the nearest step
    return n > (int64_t)UINT32_MAX ? UINT32_MAX : (uint32_t)n;
}

uint64_t c64tape_words_edge(c64tape_words_t *w, const c64tape_edge_t *e, uint32_t out[2]) {
    const int64_t f = (int64_t)c64tape_words_cycle(w, e->fall);
    const int64_t r = (int64_t)c64tape_words_cycle(w, e->fall + e->low);
    const uint32_t m = steps(f - w->rise - (int64_t)C64TAPE_PIO_HIGH_MIN);
    const int64_t fall = w->rise + (int64_t)C64TAPE_PIO_HIGH_MIN + (int64_t)C64TAPE_PIO_STEP * m;
    const uint32_t n = steps(r - fall - (int64_t)C64TAPE_PIO_LOW_MIN);
    w->rise = fall + (int64_t)C64TAPE_PIO_LOW_MIN + (int64_t)C64TAPE_PIO_STEP * n;
    out[0] = m;
    out[1] = n;
    return (uint64_t)fall;
}

// ---- Counter --------------------------------------------------------------------------

// Turns of the take-up reel after a length of tape: the wound tape's area
// is length * thickness = pi * ((hub + turns * thickness)^2 - hub^2).
double c64tape_counter(double seconds) {
    if (seconds <= 0) {
        return 0;
    }
    const double len = seconds * C64TAPE_COUNTER_SPEED;
    const double r = sqrt(C64TAPE_COUNTER_HUB * C64TAPE_COUNTER_HUB + len * C64TAPE_COUNTER_THICKNESS / M_PI);
    return C64TAPE_COUNTER_GEAR * (r - C64TAPE_COUNTER_HUB) / C64TAPE_COUNTER_THICKNESS;
}

double c64tape_counter_seconds(double counter) {
    if (counter <= 0) {
        return 0;
    }
    const double r = C64TAPE_COUNTER_HUB + counter / C64TAPE_COUNTER_GEAR * C64TAPE_COUNTER_THICKNESS;
    const double len = M_PI * (r * r - C64TAPE_COUNTER_HUB * C64TAPE_COUNTER_HUB) / C64TAPE_COUNTER_THICKNESS;
    return len / C64TAPE_COUNTER_SPEED;
}

// ---- Deck ------------------------------------------------------------------------------

const char *c64tape_status_name(c64tape_status_t s) {
    switch (s) {
    case C64TAPE_OK:
        return "ok";
    case C64TAPE_ERR_NO_TAPE:
        return "no tape";
    case C64TAPE_ERR_BUSY:
        return "PLAY already pressed (real Datasette?)";
    case C64TAPE_ERR_FORMAT:
        return "not a playable .tap";
    case C64TAPE_ERR_IO:
        return "read error";
    case C64TAPE_ERR_ARGS:
        return "bad arguments";
    case C64TAPE_ERR_CANCELLED:
        return "cancelled";
    }
    return "?";
}

void c64tape_deck_init(c64tape_deck_t *d, const c64tape_port_t *port, const c64tape_config_t *cfg, uint32_t *ring,
                       c64tape_mark_t *marks, uint32_t ring_words) {
    memset(d, 0, sizeof(*d));
    d->port = port;
    d->cfg = *cfg;
    if (!d->cfg.max_low_us) {
        d->cfg.max_low_us = C64TAPE_MAX_LOW_US;
    }
    d->ring = ring;
    d->marks = marks;
    d->ring_words = ring_words;
    d->state = C64TAPE_EMPTY;
}

static uint32_t max_low_cycles(const c64tape_deck_t *d) {
    return (uint32_t)(((uint64_t)d->cfg.max_low_us * d->rec_hz + 500000u) / 1000000u);
}

c64tape_status_t c64tape_insert(c64tape_deck_t *d, const c64img_tap_t *tap) {
    c64tape_eject(d);
    if (!tap || !tap->reader || tap->version > 2) {
        return C64TAPE_ERR_FORMAT;
    }
    if (!d->ring || d->ring_words < 4 || (d->ring_words & (d->ring_words - 1))) {
        return C64TAPE_ERR_ARGS;
    }
    d->tap = tap;
    d->rec_hz = d->cfg.timing == C64TAPE_TARGET_CYCLES ? d->cfg.target_phi2_hz
                                                       : c64tape_recording_hz(tap->platform, tap->video);
    d->state = C64TAPE_STOPPED;
    d->pos = 0;
    d->pos_off = 0;
    d->end = 0;
    d->at_end = false;
    d->error = C64TAPE_OK;
    return C64TAPE_OK;
}

void c64tape_eject(c64tape_deck_t *d) {
    c64tape_stop(d);
    d->tap = NULL;
    d->state = C64TAPE_EMPTY;
}

// Writes up to max edges (0: as many as fit) into the ring.
static void fill(c64tape_deck_t *d, uint32_t max) {
    const uint32_t played = d->port->played(d->port->ctx);
    const uint32_t mask = d->ring_words - 1u;
    uint32_t pairs = (d->ring_words - (d->written - played)) / 2u;
    if (max && pairs > max) {
        pairs = max;
    }
    bool any = false;
    while (pairs-- && !d->source_done) {
        c64tape_edge_t e;
        if (!c64tape_pulses_next(&d->pulses, &e)) {
            d->source_done = true;
            if (d->pulses.stream.status != C64IMG_OK) {
                d->error = C64TAPE_ERR_IO;
            }
            d->end = d->pulses.t;
            break;
        }
        d->marks[(d->written / 2u) & (mask >> 1)] = (c64tape_mark_t){e.start, e.start_off};
        uint32_t w[2];
        (void)c64tape_words_edge(&d->words, &e, w);
        d->ring[d->written & mask] = w[0];
        d->ring[(d->written + 1u) & mask] = w[1];
        d->written += 2u;
        any = true;
    }
    if (any) {
        d->port->written(d->port->ctx, d->written);
    }
}

c64tape_status_t c64tape_play(c64tape_deck_t *d) { return c64tape_play_unless(d, NULL, NULL); }

c64tape_status_t c64tape_play_unless(c64tape_deck_t *d, bool (*cancelled)(void *ctx), void *ctx) {
    if (d->state == C64TAPE_EMPTY) {
        return C64TAPE_ERR_NO_TAPE;
    }
    if (d->state == C64TAPE_PLAYING) {
        return C64TAPE_OK;
    }
    // Someone else holds PLAY down: a real Datasette is playing.
    if (d->port->sense_low(d->port->ctx)) {
        return C64TAPE_ERR_BUSY;
    }
    c64tape_pulses_init(&d->pulses, d->tap, max_low_cycles(d));
    c64tape_pulses_seek(&d->pulses, d->pos_off, d->pos);
    c64tape_words_init(&d->words, d->pos, d->rec_hz, d->cfg.pio_hz);
    d->written = 0;
    d->source_done = false;
    d->at_end = false;
    d->error = C64TAPE_OK;
    d->port->start(d->port->ctx);
    fill(d, 0);
    if (cancelled && cancelled(ctx)) {
        d->port->stop(d->port->ctx);
        return C64TAPE_ERR_CANCELLED;
    }
    d->port->sense_drive(d->port->ctx, true);
    d->state = C64TAPE_PLAYING;
    return C64TAPE_OK;
}

// The first pair in the ring that the state machine has not finished: the
// one it took last (it takes a pair's two words before it plays it).
static bool resume_point(const c64tape_deck_t *d, uint32_t played, uint64_t *t, uint32_t *off) {
    const uint32_t pair = played ? (played - 1u) / 2u : 0u;
    if (pair < d->written / 2u) {
        const c64tape_mark_t *m = &d->marks[pair & ((d->ring_words - 1u) >> 1)];
        *t = m->start;
        *off = m->start_off;
        return true;
    }
    return false;
}

void c64tape_stop(c64tape_deck_t *d) {
    if (d->state != C64TAPE_PLAYING) {
        return;
    }
    d->port->stop(d->port->ctx);
    d->port->sense_drive(d->port->ctx, false);
    const uint32_t played = d->port->played(d->port->ctx);
    if (!resume_point(d, played, &d->pos, &d->pos_off)) {
        if (d->source_done) {
            d->pos = d->end;
            d->pos_off = d->tap->data_size;
        } else {
            pulses_where(&d->pulses, &d->pos, &d->pos_off);
        }
    }
    d->state = C64TAPE_STOPPED;
}

c64tape_status_t c64tape_rewind(c64tape_deck_t *d) {
    if (d->state == C64TAPE_EMPTY) {
        return C64TAPE_ERR_NO_TAPE;
    }
    c64tape_stop(d);
    d->pos = 0;
    d->pos_off = 0;
    d->at_end = false;
    return C64TAPE_OK;
}

c64tape_status_t c64tape_wind_seconds(c64tape_deck_t *d, double seconds) {
    if (d->state == C64TAPE_EMPTY) {
        return C64TAPE_ERR_NO_TAPE;
    }
    if (!(seconds >= 0)) {
        return C64TAPE_ERR_ARGS;
    }
    c64tape_stop(d);
    const uint64_t target = (uint64_t)(seconds * d->rec_hz + 0.5);
    c64tape_pulses_t p;
    c64tape_pulses_init(&p, d->tap, max_low_cycles(d));
    c64tape_edge_t e;
    // Stop at the pulse that holds the target: the next edge is after it.
    while (c64tape_pulses_next(&p, &e)) {
        if (e.fall > target) {
            d->pos = e.start;
            d->pos_off = e.start_off;
            d->at_end = false;
            return C64TAPE_OK;
        }
    }
    if (p.stream.status != C64IMG_OK) {
        return C64TAPE_ERR_IO;
    }
    // Past the end: wound to the end.
    d->end = p.t;
    d->pos = p.t;
    d->pos_off = d->tap->data_size;
    d->at_end = true;
    return C64TAPE_OK;
}

c64tape_status_t c64tape_wind_counter(c64tape_deck_t *d, double counter) {
    return c64tape_wind_seconds(d, c64tape_counter_seconds(counter));
}

void c64tape_poll(c64tape_deck_t *d, uint32_t max_edges) {
    if (d->state != C64TAPE_PLAYING) {
        return;
    }
    const bool idle = d->port->idle(d->port->ctx);
    if (idle && d->source_done) {
        // Played to the end: the PLAY key comes up, as on a Datasette
        // that reaches the end of the tape.
        c64tape_stop(d);
        d->pos = d->end;
        d->pos_off = d->tap->data_size;
        d->at_end = true;
        return;
    }
    if (idle && d->written) {
        d->underruns++;
    }
    fill(d, max_edges);
}

uint32_t c64tape_unattended_us(const c64tape_deck_t *d) {
    if (d->state != C64TAPE_PLAYING || !d->rec_hz) {
        return UINT32_MAX;
    }
    const uint32_t given = d->port->given ? d->port->given(d->port->ctx) : d->written;
    if (d->source_done && given == d->written) {
        return UINT32_MAX;
    }
    // The output is at most at the falling edge of pair `now` (the pair
    // after the one it has taken words of), and it runs dry no earlier
    // than the falling edge of the last pair handed over, which comes
    // after that pair's start mark.
    const uint32_t now = d->port->played(d->port->ctx) / 2u + 1u;
    if (given < 2u) {
        return 0;
    }
    const uint32_t last = given / 2u - 1u;
    if (last <= now) {
        return 0;
    }
    const uint32_t half = (d->ring_words - 1u) >> 1;
    const uint64_t cycles = d->marks[last & half].start - d->marks[now & half].start;
    const uint64_t us = cycles * 1000000u / d->rec_hz;
    return us >= UINT32_MAX ? UINT32_MAX - 1u : (uint32_t)us;
}

uint64_t c64tape_position(const c64tape_deck_t *d) {
    if (d->state != C64TAPE_PLAYING) {
        return d->pos;
    }
    uint64_t t;
    uint32_t off;
    if (resume_point(d, d->port->played(d->port->ctx), &t, &off)) {
        return t;
    }
    return d->source_done ? d->end : d->pulses.t;
}

double c64tape_position_seconds(const c64tape_deck_t *d) {
    return d->rec_hz ? (double)c64tape_position(d) / d->rec_hz : 0.0;
}

unsigned c64tape_position_counter(const c64tape_deck_t *d) {
    return (unsigned)c64tape_counter(c64tape_position_seconds(d)) % 1000u;
}
