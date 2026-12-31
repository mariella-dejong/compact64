// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The virtual Datasette of the supervisor (#101): plays a .tap image into
// the cassette port, as a real Datasette would.
//
// Plain C, so that the host tests (tools/tape) run the same code. Three
// parts:
//
//   - Timing: the pulses of a .tap image (c64img.h, Compact64Sd) become the
//     falling edges of CASS_RD, which is what CIA 1's ~FLAG input sees. A
//     pulse is the time from one falling edge to the next, in cycles of the
//     recording machine's clock, which the header names (platform and video
//     standard). By default the tape plays in real time, like a real
//     Datasette: a PAL tape on an NTSC Compact 64 takes as long as on a PAL
//     C64, and the C64's loader measures the pulses with its own PHI2.
//   - Words: each edge becomes two 32-bit words for the PIO program
//     c64tape.pio (C64TAPE_PIO_*): the time to wait with the line released,
//     then the time to hold it low. Edge times are computed from the start
//     of the tape, not edge by edge, so the rounding never adds up.
//   - Deck: insert, play, stop, rewind, wind to a counter position and
//     eject, the PLAY key (CASS_SENSE), and a ring of words that the output
//     (PIO and DMA on the RP2350, c64tape_rp2350.h; a simulator in the
//     tests) plays. The motor (CASS_MOTOR) pauses and resumes playback in
//     the PIO program itself, to the cycle, so a pause keeps the position
//     exactly.
//
// The deck never drives a line high: CASS_RD and CASS_SENSE are open drain
// (low or released), and both are released when the tape stops.

#ifndef C64TAPE_H
#define C64TAPE_H

#include <stdbool.h>
#include <stdint.h>

#include "c64img.h"

#ifdef __cplusplus
extern "C" {
#endif

// ---- Clocks ---------------------------------------------------------------------

// PHI2 of the two standards of the Compact 64 (#156) and of other machines
// that write .tap files, in Hz, rounded to whole hertz as in the clock
// library (C64CLOCK_PAL_PHI0_HZ, C64CLOCK_NTSC_PHI0_HZ). PAL: 17734475 / 18
// = 985248.6 Hz; NTSC: 11250000 / 11 = 1022727.3 Hz. The rounding is below
// 0.6 ppm, far less than a Datasette's speed varies.
#define C64TAPE_PAL_PHI2_HZ 985249u
#define C64TAPE_NTSC_PHI2_HZ 1022727u

// The clock of the machine that recorded the tape, from the header's
// platform and video standard: C64 PAL 985249, NTSC 1022727, old NTSC
// 1022730, PAL-N 1023440; VIC-20 PAL 1108405, NTSC 1022727; C16 and Plus/4
// PAL 886724, NTSC 894886. Anything else: C64 PAL.
uint32_t c64tape_recording_hz(uint8_t platform, uint8_t video);

typedef enum {
    // Real time from the recording's clock, as a real Datasette (default).
    C64TAPE_REALTIME = 0,
    // The tape's cycles as cycles of this C64's PHI2: a PAL tape on an NTSC
    // machine plays 3.8 % faster, so every pulse has the length in cycles
    // that the recording machine saw. For loaders that time pulses with
    // fixed cycle counts and fail on the other standard.
    C64TAPE_TARGET_CYCLES = 1,
} c64tape_timing_t;

// ---- PIO words -------------------------------------------------------------------

// The PIO program (c64tape.pio) counts in steps of 2 state machine cycles.
// From a falling edge to the rising edge it takes 3 + 2 n cycles, from the
// rising edge to the next falling edge 6 + 2 m cycles, for the words m and n.
#define C64TAPE_PIO_STEP 2u
#define C64TAPE_PIO_LOW_MIN 3u
#define C64TAPE_PIO_HIGH_MIN 6u

typedef struct {
    uint32_t pio_hz;          // state machine cycles per second
    uint32_t target_phi2_hz;  // PHI2 of this C64: C64TAPE_PAL_PHI2_HZ or C64TAPE_NTSC_PHI2_HZ
    c64tape_timing_t timing;
    uint32_t max_low_us;      // longest low time of an edge (0: C64TAPE_MAX_LOW_US)
} c64tape_config_t;

// A real Datasette's output is low for about half of each pulse; the low
// time is half the pulse, but never longer than this, so that a long gap
// on the tape is a released line.
#define C64TAPE_MAX_LOW_US 500u

void c64tape_default_config(c64tape_config_t *cfg, uint32_t pio_hz, uint32_t target_phi2_hz);

// One falling edge of CASS_RD, in cycles of the recording's clock, counted
// from the start of the tape's data.
typedef struct {
    uint64_t start;       // where the pulse that ends with this edge starts (the previous edge)
    uint32_t start_off;   // offset in the .tap data of that pulse
    uint64_t fall;        // the falling edge
    uint32_t low;         // cycles the line stays low after it
} c64tape_edge_t;

// Turns the pulses of a .tap stream into edges. Versions 0 and 1: one pulse
// per edge; the low time after an edge is half of the next pulse (at most
// max_low). Version 2 (half waves): the first half wave is released, the
// second low.
typedef struct {
    c64img_tap_stream_t stream;
    uint8_t version;
    uint32_t max_low;    // in recording cycles
    uint64_t t;          // where the next pulse starts
    uint32_t next, next_off;
    bool have_next;
    bool done;
} c64tape_pulses_t;

void c64tape_pulses_init(c64tape_pulses_t *p, const c64img_tap_t *tap, uint32_t max_low);
// Continues at a pulse that starts at offset off of the data, at time t.
void c64tape_pulses_seek(c64tape_pulses_t *p, uint32_t off, uint64_t t);
// The next edge; false at the end of the data (or on a read error: then
// p->stream.status says which).
bool c64tape_pulses_next(c64tape_pulses_t *p, c64tape_edge_t *e);

// Converts edges to PIO words, from a start point (time `base` of the tape
// is the moment the state machine starts).
typedef struct {
    uint64_t base;      // recording cycles
    uint32_t rec_hz;    // the tape's cycles per second as played
    uint32_t pio_hz;
    int64_t rise;       // PIO cycle of the last rising edge (-1 at the start)
} c64tape_words_t;

void c64tape_words_init(c64tape_words_t *w, uint64_t base, uint32_t rec_hz, uint32_t pio_hz);
// Writes the two words of an edge (wait m, low n) and returns the PIO cycle
// of its falling edge, from the start.
uint64_t c64tape_words_edge(c64tape_words_t *w, const c64tape_edge_t *e, uint32_t out[2]);
// The PIO cycle (from the start) of tape time t, rounded.
uint64_t c64tape_words_cycle(const c64tape_words_t *w, uint64_t t);

// ---- Datasette counter -------------------------------------------------------------

// The Datasette's three-digit counter counts turns of the take-up reel, so
// it runs slower as the reel fills. An approximation: tape speed 4.76 cm/s,
// tape 18 um thick (C60), hub radius 11 mm, and a counter gear of 0.6
// counts per turn, which is a guess to calibrate on a real Datasette. 0 at
// the start; a 30-minute side ends near 458. Winding to a counter value
// and back gives the same place, which is what multi-load games need.
#define C64TAPE_COUNTER_SPEED 0.0476      // m/s
#define C64TAPE_COUNTER_THICKNESS 18e-6   // m
#define C64TAPE_COUNTER_HUB 0.011         // m
#define C64TAPE_COUNTER_GEAR 0.6          // counts per turn of the take-up reel
double c64tape_counter(double seconds);
double c64tape_counter_seconds(double counter);

// ---- Deck ---------------------------------------------------------------------------

// What the deck needs from the hardware (c64tape_rp2350.h) or a test.
typedef struct {
    void *ctx;
    // Output. start: the state machine starts with CASS_RD released and
    // plays words from index 0 of the ring as they are written. stop: at
    // once, flush everything, release CASS_RD.
    void (*start)(void *ctx);
    void (*stop)(void *ctx);
    // Words written so far (since start); the output plays up to there.
    void (*written)(void *ctx, uint32_t words);
    // Words the state machine has taken (since start), and whether it has
    // played everything written so far.
    uint32_t (*played)(void *ctx);
    bool (*idle)(void *ctx);
    // CASS_SENSE: whether it is low (PLAY pressed, on any Datasette), and
    // pull it low (true) or release it (false).
    bool (*sense_low)(void *ctx);
    void (*sense_drive)(void *ctx, bool low);
    // CASS_MOTOR low: the 6510 runs the motor. For the status only; the
    // output pauses by itself.
    bool (*motor_on)(void *ctx);
    // Words handed to the part of the output that runs without the CPU
    // (the DMA on the RP2350), since start; at most what is written. NULL:
    // everything written.
    uint32_t (*given)(void *ctx);
} c64tape_port_t;

typedef enum {
    C64TAPE_OK = 0,
    C64TAPE_ERR_NO_TAPE,   // nothing inserted
    C64TAPE_ERR_BUSY,      // CASS_SENSE is already low: a real Datasette is playing
    C64TAPE_ERR_FORMAT,    // not a .tap the deck can play
    C64TAPE_ERR_IO,        // the image could not be read
    C64TAPE_ERR_ARGS,
    C64TAPE_ERR_CANCELLED,  // c64tape_play_unless() was told not to press PLAY
} c64tape_status_t;

const char *c64tape_status_name(c64tape_status_t s);

typedef enum {
    C64TAPE_EMPTY = 0,  // no tape
    C64TAPE_STOPPED,    // a tape, PLAY not pressed
    C64TAPE_PLAYING,    // PLAY pressed (CASS_SENSE low); moves while the motor runs
} c64tape_state_t;

// Where a pair of words in the ring starts on the tape, so that stop can
// continue at the first edge not played.
typedef struct {
    uint64_t start;
    uint32_t start_off;
} c64tape_mark_t;

typedef struct {
    const c64tape_port_t *port;
    c64tape_config_t cfg;
    uint32_t *ring;          // ring_words words (a power of two, at least 4)
    c64tape_mark_t *marks;   // ring_words / 2 entries
    uint32_t ring_words;

    const c64img_tap_t *tap;
    uint32_t rec_hz;         // the tape's clock as played
    c64tape_state_t state;
    c64tape_pulses_t pulses;
    c64tape_words_t words;
    uint32_t written;        // words written since start
    bool source_done;        // the last edge is in the ring
    uint64_t pos;            // the position while stopped, recording cycles
    uint32_t pos_off;
    uint64_t end;            // the length of the tape, recording cycles (0: not known yet)
    bool at_end;             // stopped because the tape ran out
    uint32_t underruns;      // times the output ran dry before the end
    c64tape_status_t error;  // the last read error
} c64tape_deck_t;

void c64tape_deck_init(c64tape_deck_t *d, const c64tape_port_t *port, const c64tape_config_t *cfg, uint32_t *ring,
                       c64tape_mark_t *marks, uint32_t ring_words);

// Insert a tape (stops and replaces the one in the deck). The image must
// stay open until it is ejected. Versions 0, 1 and 2; version 2 and tapes
// of other machines play, but a C64 loader rarely reads them.
c64tape_status_t c64tape_insert(c64tape_deck_t *d, const c64img_tap_t *tap);
void c64tape_eject(c64tape_deck_t *d);
// Press PLAY: CASS_SENSE low, and the tape moves whenever the motor runs.
// Refused (ERR_BUSY) while CASS_SENSE is already low, as then a real
// Datasette is playing.
c64tape_status_t c64tape_play(c64tape_deck_t *d);
// The same, for a caller whose reads of the image can wait for a card:
// cancelled() is asked once the ring is filled, right before CASS_SENSE goes
// low. If it is true, PLAY is not pressed (ERR_CANCELLED) and the tape stays
// where it was.
c64tape_status_t c64tape_play_unless(c64tape_deck_t *d, bool (*cancelled)(void *ctx), void *ctx);
// Press STOP: both lines released; the position stays at the first edge
// not played.
void c64tape_stop(c64tape_deck_t *d);
// Rewind to the start, or wind to a counter position or a time (stops
// first). Winding reads the image from the start to find the place.
c64tape_status_t c64tape_rewind(c64tape_deck_t *d);
c64tape_status_t c64tape_wind_counter(c64tape_deck_t *d, double counter);
c64tape_status_t c64tape_wind_seconds(c64tape_deck_t *d, double seconds);

// Call often while playing (from the main loop): writes up to max_edges
// new edges into the ring (0: as many as fit), and stops the deck at the
// end of the tape once everything is played. The ring must not run empty:
// it holds ring_words / 2 edges, about 0.2 ms each with the fastest turbo
// loaders, so call it at least as often as that lasts.
void c64tape_poll(c64tape_deck_t *d, uint32_t max_edges);

// How long the output keeps playing correctly without any CPU, in
// microseconds: no c64tape_poll(), no interrupts on any core. A lower
// bound (a stopped motor only makes it longer). UINT32_MAX while the deck
// is not playing, or once the rest of the tape is handed over.
//
// The rule for the supervisor: anything that stops the interrupts or parks
// the cores for a while (erasing or programming flash, #111/#243) first
// calls c64tape_poll(), then goes ahead only if this covers the worst case
// of what it does; otherwise it polls on and asks again a little later.
// On the RP2350 the DMA gets new words only when it has moved the last
// ones, so right before that the answer is small, and right after it
// nearly the whole ring: about 0.2 s with the fastest turbo loaders, 0.4 s
// with the KERNAL's own format (c64tape_rp2350.h).
uint32_t c64tape_unattended_us(const c64tape_deck_t *d);

// The position (recording cycles from the start of the data), in seconds,
// and as the Datasette counter.
uint64_t c64tape_position(const c64tape_deck_t *d);
double c64tape_position_seconds(const c64tape_deck_t *d);
unsigned c64tape_position_counter(const c64tape_deck_t *d);

#ifdef __cplusplus
}
#endif

#endif
