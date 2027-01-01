// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's questions to the controllers U1401, U1501 and U1601 over
// the I2C link (#229, c64link.h): are they ready (#48), is their
// firmware up to date (#53), does U1401 have its ROM images
// (#52), here are your settings (#293), and please clear the RAM (#88). Plain C without hardware access, so that the
// host tests can run it (tools/supervisor/test/controllers_test.c); hw.cpp
// gives the transfers.

#ifndef SV_CONTROLLERS_H
#define SV_CONTROLLERS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "startup.h"

#ifdef __cplusplus
extern "C" {
#endif

// The controllers are asked at most this often, so that the main loop does
// not spend its time on the bus.
#define CT_POLL_MS 10u
// ct_ready() not called for so long: the next call begins a new wait. More
// than all three controllers take to time out.
#define CT_NEW_WAIT_MS 100u
// Tries of the version and the ROM check, against a lost transfer.
#define CT_TRIES 3u

// How often U1401 is asked whether it is done with a clear (#88).
#define CT_CLEAR_POLL_MS 5u
// No request to clear in the last part of the time ~RESET is sure to stay
// low: U1401 begins at most LINK_CLEAR_MAX_AGE_MS later, and the clear takes
// some 10 ms, so it is over before the 6510 can run, whatever gets lost.
#define CT_CLEAR_LAST_MS 100u
#define CT_WRITE_MAX 8u

// One controller. Adding one: a line in ct_units (controllers.c), its
// version in c64versions.h, its RUN line and its error codes in startup.h.
typedef struct {
    const char *name;
    uint8_t run;  // its SV_RUN_... bit
    uint8_t addr, unit;
    uint8_t major, minor;  // expected (c64versions.h)
    uint8_t settings;      // the LINK_SETTINGS_... bits it takes
    uint16_t min_mhz;      // the lowest clock it works with (c64versions.h, #386); 0: any
    uint32_t sources;      // its sources beside this supervisor's (c64build.h, #358); 0: not known
} ct_unit_t;

extern const ct_unit_t ct_units[];
extern const unsigned ct_unit_count;

typedef struct {
    // Reads `len` registers from `reg` on; 0, or negative without an answer.
    int (*read)(uint8_t addr, uint8_t reg, uint8_t *buf, size_t len);
    // Writes `len` bytes (at most CT_WRITE_MAX) to `reg`; as read().
    int (*write)(uint8_t addr, uint8_t reg, const uint8_t *buf, size_t len);
    void (*log)(const char *line);
} ct_link_t;

// Asks the controllers in `run`. SV_PASS once all are ready; else SV_PENDING
// with *which the first that is not (1 for ct_units[0]). Logs what
// each controller says once in a wait, and again when it changes; no answer
// too. The caller has the timeout.
sv_result_t ct_ready(const ct_link_t *l, uint8_t run, uint32_t now_ms, unsigned *which);

// Compares the firmware of the controllers in `run` with ct_units and logs
// every version. SV_FAIL with *which the first that does not match, or that
// was not built for the main board or for too slow a clock (#386). Logs the
// build IDs too (#358), which never make it fail.
sv_result_t ct_versions(const ct_link_t *l, uint8_t run, unsigned *which);

// Writes SETTINGS to the controllers in `run` that have any, and reads it back:
// LINK_SETTINGS_NTSC for the CIA controllers' TOD clocks, 60 Hz instead of
// 50 (#293). Logs what was set, or a controller that did not take it, which is
// SV_FAIL.
sv_result_t ct_settings(const ct_link_t *l, uint8_t run, bool ntsc);

// Asks U1401 for its ROM images (#52). SV_PASS if all three are there and
// valid (a stub counts only with `stubs`); SV_FAIL with *which 1 BASIC, 2
// KERNAL, 3 character ROM for the first that is not, or 0 without a proper
// answer.
sv_result_t ct_roms(const ct_link_t *l, bool stubs, unsigned *which);

// Cold reset (#88): asks U1401 to clear RAM and colour RAM (`start` true),
// then polls with `start` false. SV_PENDING until it is done, SV_PASS then.
// left_ms: how long ~RESET stays low from now on at least. A request that
// got lost, or that U1401 dropped as too old, is sent again, but none with
// less than CT_CLEAR_LAST_MS left. The caller has the timeout.
sv_result_t ct_clear_ram(const ct_link_t *l, bool start, uint32_t now_ms, uint32_t left_ms);

#ifdef __cplusplus
}
#endif

#endif
