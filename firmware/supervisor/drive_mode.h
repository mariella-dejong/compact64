// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Which drive runs on core 1 (#408): the DOS of dos.c or the emulated 1541. Core 0
// has the setting and says what it wants, core 1 changes over when the drive has
// nothing to do, and core 0 then puts the disk in again, as the two keep
// it differently. No hardware in here: tools/supervisor/test/drive_mode_test.c runs
// both sides against each other.
//
// The ROM of the 1541 has one buffer, which core 1 reads from the moment it begins to
// change over. Core 0 may have called that off just then. So core 0 writes to
// the buffer only after core 1 has said that it has seen the last word of core 0, that
// this word was "DOS", and that the DOS runs (drive_mode_free()).

#ifndef SV_DRIVE_MODE_H
#define SV_DRIVE_MODE_H

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define DRIVE_MODE_QUIET_US 500000u    // all lines of the bus high for so long
#define DRIVE_MODE_PATIENCE_MS 10000u  // then an event line says what it waits for

// What core 1 waits for before it changes over.
typedef enum {
    DRIVE_WAITS_NOT,
    DRIVE_WAITS_BUS,
    DRIVE_WAITS_FILE,     // DOS: one is open
    DRIVE_WAITS_MOTOR,    // 1541, this and the next
    DRIVE_WAITS_UNSAVED,
    DRIVE_WAITS_DISK,     // one is being changed or written to
} drive_waits_t;

// Between the cores. Bit 0 of `want` and `runs`: the 1541. The bits above count, so
// that no change is missed.
typedef struct {
    volatile uint32_t want;  // core 0
    volatile uint32_t seen;  // core 1: the last `want` that it found while the DOS ran, if that was the DOS
    volatile uint32_t runs;  // core 1
    volatile uint8_t waits;  // core 1: drive_waits_t
} drive_mode_link_t;

// ---- Core 1, in RAM: always inline ----

#define DRIVE_MODE_INLINE static inline __attribute__((always_inline))

// In the DOS's loop: true if the 1541 is to run. From then on the ROM's buffer is
// core 1's, until this returns false.
DRIVE_MODE_INLINE bool drive_mode_wanted(drive_mode_link_t *l) {
    const uint32_t want = __atomic_load_n(&l->want, __ATOMIC_ACQUIRE);
    if (want & 1u) {
        return true;
    }
    if (l->seen != want) {
        l->waits = DRIVE_WAITS_NOT;
        __atomic_store_n(&l->seen, want, __ATOMIC_RELEASE);
    }
    return false;
}

// In the 1541's loop: the DOS is to run.
DRIVE_MODE_INLINE bool drive_mode_unwanted(const drive_mode_link_t *l) { return !(l->want & 1u); }

// Core 1 has changed over.
DRIVE_MODE_INLINE void drive_mode_changed(drive_mode_link_t *l, bool emulates) {
    l->waits = DRIVE_WAITS_NOT;
    __atomic_store_n(&l->runs, (((l->runs >> 1) + 1u) << 1) | (emulates ? 1u : 0u), __ATOMIC_RELEASE);
}

typedef struct {
    bool counts;
    uint32_t since;
} drive_mode_quiet_t;

// The 1541 may stop now. At each look at the bus while drive_mode_unwanted(), else
// set q->counts to false. lines: what is low. stopped: it is in reset, or off. Nothing
// is lost then but what the card does not have yet.
DRIVE_MODE_INLINE bool drive_mode_may_stop(drive_mode_link_t *l, drive_mode_quiet_t *q, uint32_t now_us, uint8_t lines,
                                           bool changes_disk, bool unsaved, bool motor, bool stopped) {
    if (!q->counts || lines) {
        q->counts = true;
        q->since = now_us;
    }
    const bool quiet = now_us - q->since >= DRIVE_MODE_QUIET_US;
    const drive_waits_t w = changes_disk       ? DRIVE_WAITS_DISK
                            : unsaved          ? DRIVE_WAITS_UNSAVED
                            : stopped || quiet ? (stopped || !motor ? DRIVE_WAITS_NOT : DRIVE_WAITS_MOTOR)
                                               : DRIVE_WAITS_BUS;
    l->waits = (uint8_t)w;
    return w == DRIVE_WAITS_NOT;
}

// ---- Core 0 ----

// What core 0 has for the drive. The DOS can read an image that was loaded for the 1541, but
// not save to it; the 1541 cannot use the DOS's.
typedef enum { DRIVE_DISK_NONE, DRIVE_DISK_DEMO, DRIVE_DISK_DOS, DRIVE_DISK_1541 } drive_disk_kind_t;

typedef struct {
    void *ctx;
    // The ROM into the buffer, and the reason for the log if it is not good.
    bool (*load_rom)(void *ctx);
    // A disk is on its way into the drive, or asked for.
    bool (*changes_disk)(void *ctx);
    // Since core 1 last changed over, it was told of a disk, or that there is none.
    bool (*disk_answered)(void *ctx);
    drive_disk_kind_t (*disk)(void *ctx);
    void (*insert_again)(void *ctx, bool emulates);  // the same image
    void (*no_disk)(void *ctx);                      // for the DOS, which starts with the demo disk
    void (*log)(void *ctx, const char *line);
} drive_mode_hooks_t;

typedef struct {
    drive_mode_hooks_t hooks;
    drive_mode_link_t *link;
    bool possible;       // there is hardware for the 1541
    bool setting;        // true: the 1541
    bool started;        // the setting counts: the C64 has run, or there was a command
    bool refused;        // no ROM or no hardware: the DOS stays until the next command
    bool disk_due;       // to be looked at, after a change of the mode
    bool told;           // what it waits for
    uint32_t since_ms;   // it waits since
    uint32_t runs;       // link->runs as last seen
} drive_mode_t;

void drive_mode_init(drive_mode_t *m, const drive_mode_hooks_t *hooks, drive_mode_link_t *link, bool possible,
                     bool emulate);
// The command: the setting. Also tries again what was refused.
void drive_mode_set(drive_mode_t *m, bool emulate);
// From the main loop. Until the C64 runs for the first time nothing happens, as the ROM may
// have to start the card.
void drive_mode_step(drive_mode_t *m, uint32_t now_ms, bool c64_runs);
// Core 0 may write to the ROM's buffer. The ROM is always loaded anew
// after that.
bool drive_mode_free(const drive_mode_link_t *l);
// The drive that runs has the disk that core 0 has for it: false for a DOS's image in the
// 1541, which then is empty.
bool drive_mode_shows_disk(const drive_mode_t *m);
// Why the mode is not the setting yet, "" if it is or was refused.
const char *drive_mode_waiting(const drive_mode_t *m);

#ifdef __cplusplus
}
#endif

#endif
