// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual Datasette (#100): a .tap image from the SD card
// played into the cassette port by the Compact64Tape deck (#101). Plain C
// over the deck and the card (Compact64Sd), so that the host tests run it
// against the PIO model of tools/tape/test; the board side is tape_hw.cpp.
//
// The card:
//   - The image stays open while it is in the deck, and the deck reads it
//     while it plays. Every read of the card holds its lock (c64sd_lock.h):
//     sv_tape_insert() and sv_tape_play() wait for it at most lock_ms,
//     sv_tape_poll() only tries (the main loop never waits) and comes back
//     at the next pass. The ring holds at least 0.2 s of the fastest turbo
//     tape, so a few busy passes do no harm; lock_misses counts them.
//   - When the card is taken out, sv_tape_card_gone() ejects the tape
//     before the card is unmounted (sd_hw_on_unmount()).
//
// Flash writes (#243): erasing a sector of the supervisor's flash keeps the
// interrupts of core 0 off for up to SV_TAPE_ERASE_US, and with them the
// deck's DMA interrupt, which hands the ring to the DMA. A write may only
// start once sv_tape_flash_ok() says that the deck plays on that long by
// itself; sv_tape_flash_wait() polls the deck until it does or a time runs
// out. With the default ring a KERNAL tape gives a window right after each
// handover; a turbo tape never does, so a save then waits until the tape
// is stopped (save_settings_pending() in supervisor.ino).

#ifndef SV_TAPE_H
#define SV_TAPE_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "c64media.h"
#include "c64tape.h"

#ifdef __cplusplus
extern "C" {
#endif

// Worst cases of the flash writes of #243 (Winbond W25Q16JV datasheet,
// maximum values): a 4 KB sector erase, and one 256-byte page.
#define SV_TAPE_ERASE_US 400000u
#define SV_TAPE_PROGRAM_US 3000u
// Added to a worst case: the time from the check to the write, in which
// flash_begin() (hw.cpp) waits up to 10 ms for core 1.
#define SV_TAPE_FLASH_MARGIN_US 15000u

#define SV_TAPE_PATH_MAX 256u
#define SV_TAPE_TEXT_LEN 32u

typedef struct {
    c64tape_deck_t *deck;  // set up by the caller (c64tape_deck_init)
    void *ctx;
    // The card, mounted. Called with the card's lock held; FR_OK if a file
    // system is there. NULL: always mounted.
    FRESULT (*mount)(void *ctx);
    // The card gave a disk error (FR_DISK_ERR, FR_NOT_READY), for example
    // because it was swapped faster than the card detect sees: unmount it, so
    // that the next mount starts it again. Called with the lock held and the
    // image closed. NULL: nothing.
    void (*card_failed)(void *ctx);
    // Whether the C64 runs (sv_c64_running()), asked just before PLAY goes
    // down: finds a reset since the state machine's last step (#373). NULL:
    // only sv_tape_c64_stopped().
    bool (*c64_running)(void *ctx);
    void (*log)(void *ctx, const char *line);
    uint32_t lock_ms;     // longest wait for the card's lock (200)
    uint32_t poll_edges;  // edges written per sv_tape_poll() at most (256)
} sv_tape_config_t;

typedef struct {
    sv_tape_config_t cfg;
    c64media_image_t img;
    bool open;
    char path[SV_TAPE_PATH_MAX];
    char error[SV_TAPE_TEXT_LEN + 1];  // the last error, upper case ASCII, "" if none
    bool c64_stopped;  // since PLAY was asked for
    // What the last poll saw, to log the changes
    c64tape_state_t last_state;
    bool last_motor;
    // Counters
    uint32_t inserts, plays, polls, lock_misses;
    uint32_t flash_ok, flash_refused;
} sv_tape_t;

void sv_tape_default_config(sv_tape_config_t *cfg);
void sv_tape_init(sv_tape_t *t, const sv_tape_config_t *cfg);

// Puts the .tap image at path into the deck, rewound and stopped (an older
// tape comes out first). NULL, or the text of the error (also in t->error).
const char *sv_tape_insert(sv_tape_t *t, const char *path);
// Presses PLAY: CASS_SENSE low, and the deck plays while the C64 runs the
// motor. NULL, or the text of the error.
const char *sv_tape_play(sv_tape_t *t);
// Both, for a C64 that already waits at PRESS PLAY ON TAPE.
const char *sv_tape_insert_play(sv_tape_t *t, const char *path);
// The C64 has left `running`. The state machine also runs while the card is
// waited for (sd_service()), so a reset can begin and end within
// sv_tape_play() or sv_tape_insert_play(). They then do not press PLAY any
// more ("RESET BEFORE PLAY"). It only sets a flag; a tape that already
// plays goes on.
void sv_tape_c64_stopped(sv_tape_t *t);
// Presses STOP: the tape stays where it is.
void sv_tape_stop(sv_tape_t *t);
// Stops and takes the tape out; waits for the card's lock at most lock_ms
// to close the image (false if it did not get it: then the image stays
// open and the deck stays empty).
bool sv_tape_eject(sv_tape_t *t);
// The card is going away: eject. Called with the card's lock held.
void sv_tape_card_gone(sv_tape_t *t);

// From the main loop, every pass: fills the ring if the card's lock is
// free, and logs the deck's changes (stopped at the end, motor).
void sv_tape_poll(sv_tape_t *t);

// True if the deck plays on by itself for at least worst_us (plus
// SV_TAPE_FLASH_MARGIN_US) with the interrupts off: no tape playing, or
// enough of it in the hands of the DMA. Polls the deck first.
bool sv_tape_flash_ok(sv_tape_t *t, uint32_t worst_us);
// sv_tape_flash_ok() again and again (with idle() in between, for example
// the watchdog) until it is true or max_ms has passed by now_ms().
bool sv_tape_flash_wait(sv_tape_t *t, uint32_t worst_us, uint32_t max_ms, uint32_t (*now_ms)(void *ctx),
                        void (*idle)(void *ctx), void *ctx);

bool sv_tape_motor_on(const sv_tape_t *t);
bool sv_tape_sense_low(const sv_tape_t *t);
const char *sv_tape_state_name(c64tape_state_t s);
// One line for `tape status`, without the newline.
void sv_tape_status_line(const sv_tape_t *t, char *out, size_t n);

#ifdef __cplusplus
}
#endif

#endif
