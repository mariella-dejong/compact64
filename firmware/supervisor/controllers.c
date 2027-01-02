// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See controllers.h.

#include "controllers.h"

#include <c64build.h>
#include <c64link.h>
#include <c64versions.h>
#include <stdio.h>
#include <string.h>

const ct_unit_t ct_units[] = {
    {"u1401", SV_RUN_U1401, LINK_ADDR_U1401, LINK_UNIT_U1401, U1401_VERSION_MAJOR, U1401_VERSION_MINOR, 0,
     U1401_MIN_MHZ, C64BUILD_U1401_SOURCES},
    {"cia1", SV_RUN_CIA1, LINK_ADDR_U1501, LINK_UNIT_U1501, CIA_VERSION_MAJOR, CIA_VERSION_MINOR,
     LINK_SETTINGS_NTSC, CIA_MIN_MHZ, C64BUILD_CIA_SOURCES},
    {"cia2", SV_RUN_CIA2, LINK_ADDR_U1601, LINK_UNIT_U1601, CIA_VERSION_MAJOR, CIA_VERSION_MINOR,
     LINK_SETTINGS_NTSC, CIA_MIN_MHZ, C64BUILD_CIA_SOURCES},
};
#define UNITS (sizeof(ct_units) / sizeof(ct_units[0]))
const unsigned ct_unit_count = UNITS;

typedef enum { NOT_ASKED, NO_ANSWER, WRONG_ID, WRONG_UNIT, NOT_READY, READY } answer_t;

static const char *const answers[] = {
    [NO_ANSWER] = "no answer",
    [WRONG_ID] = "not a Compact 64 controller",
    [WRONG_UNIT] = "firmware of another controller",
    [NOT_READY] = "starting",
    [READY] = "ready",
};

// ID to STATUS in one transfer. Not ERROR after it: a read clears that.
#define HEAD (LINK_REG_STATUS + 1u)

static answer_t ask(const ct_link_t *l, const ct_unit_t *u) {
    uint8_t r[HEAD];
    if (l->read(u->addr, LINK_REG_ID, r, sizeof(r)) < 0) {
        return NO_ANSWER;
    }
    if (r[LINK_REG_ID] != LINK_ID) {
        return WRONG_ID;
    }
    if (r[LINK_REG_UNIT] != u->unit) {
        return WRONG_UNIT;
    }
    return r[LINK_REG_STATUS] & LINK_STATUS_READY ? READY : NOT_READY;
}

sv_result_t ct_ready(const ct_link_t *l, uint8_t run, uint32_t now_ms, unsigned *which) {
    static answer_t last[UNITS];
    static uint32_t t_last;
    static uint8_t last_run;
    static unsigned last_which;
    static bool waiting;

    // The log starts afresh with each wait, so that it always says what is
    // missing in this one: a new wait comes after a pass, or a while after
    // the last question of one that its caller gave up.
    if (!waiting || now_ms - t_last >= CT_NEW_WAIT_MS) {
        memset(last, 0, sizeof(last));  // NOT_ASKED
    }
    if (waiting && run == last_run && now_ms - t_last < CT_POLL_MS) {
        *which = last_which;
        return SV_PENDING;
    }
    t_last = now_ms;
    last_run = run;
    *which = 0;
    for (unsigned i = 0; i < UNITS; i++) {
        if (!(run & ct_units[i].run)) {
            continue;
        }
        const answer_t a = ask(l, &ct_units[i]);
        if (a != last[i]) {
            char line[80];
            snprintf(line, sizeof(line), "controllers: %s %s", ct_units[i].name, answers[a]);
            l->log(line);
            last[i] = a;
        }
        if (a != READY && *which == 0) {
            *which = i + 1;
        }
    }
    last_which = *which;
    waiting = *which != 0;
    return waiting ? SV_PENDING : SV_PASS;
}

// 32 bits, the highest byte first.
static bool read_u32(const ct_link_t *l, const ct_unit_t *u, uint8_t reg, uint32_t *v) {
    uint8_t r[4];
    for (unsigned n = 0; n < CT_TRIES; n++) {
        if (l->read(u->addr, reg, r, sizeof(r)) >= 0) {
            *v = (uint32_t)r[0] << 24 | (uint32_t)r[1] << 16 | (uint32_t)r[2] << 8 | r[3];
            return true;
        }
    }
    return false;
}

// The build ID (#358) as text. True if its first part is not the one this
// supervisor knows. A controller without an ID is not called different.
static bool build_id(const ct_link_t *l, const ct_unit_t *u, char *text, size_t size) {
    uint32_t sources, options;
    if (!read_u32(l, u, LINK_REG_SOURCES, &sources) || !read_u32(l, u, LINK_REG_OPTIONS, &options)) {
        snprintf(text, size, "no-answer");
        return false;
    }
    if (sources == 0xFFFFFFFFu) {  // older than these registers
        snprintf(text, size, "none");
        return false;
    }
    if (sources == 0) {  // built without firmware/build.sh
        snprintf(text, size, "unknown");
        return false;
    }
    snprintf(text, size, "%08lx-%08lx", (unsigned long)sources, (unsigned long)options);
    return u->sources && sources != u->sources;
}

// What the firmware was built for (#386), as text. False if that is not the
// main board, or too slow a clock for this controller: `why` says so.
static bool target_ok(const ct_link_t *l, const ct_unit_t *u, char *text, size_t size, char *why, size_t why_size) {
    uint8_t r[3];
    bool answered = false;
    for (unsigned n = 0; n < CT_TRIES && !answered; n++) {
        answered = l->read(u->addr, LINK_REG_TARGET, r, sizeof(r)) >= 0;
    }
    if (!answered) {
        snprintf(text, size, "no-answer");
        snprintf(why, why_size, "does not say what it was built for");
        return false;
    }
    if (r[0] != LINK_TARGET_BOARD && r[0] != LINK_TARGET_BENCH) {  // 0xFF: older than these registers
        snprintf(text, size, "none");
        snprintf(why, why_size, "does not say what it was built for");
        return false;
    }
    const unsigned mhz = (unsigned)r[1] << 8 | r[2];
    snprintf(text, size, "%s,%uMHz", r[0] == LINK_TARGET_BOARD ? "board" : "bench", mhz);
    if (r[0] != LINK_TARGET_BOARD) {
        snprintf(why, why_size, "is a bench build, not one for the main board");
        return false;
    }
    if (mhz < u->min_mhz) {
        snprintf(why, why_size, "was built for %u MHz and needs at least %u", mhz, (unsigned)u->min_mhz);
        return false;
    }
    return true;
}

static bool version_ok(const ct_link_t *l, const ct_unit_t *u) {
    char line[128];
    uint8_t r[LINK_REG_PROTOCOL + 1];
    bool answered = false;
    for (unsigned n = 0; n < CT_TRIES && !answered; n++) {
        answered = l->read(u->addr, LINK_REG_ID, r, sizeof(r)) >= 0 && r[LINK_REG_ID] == LINK_ID;
    }
    if (!answered) {
        snprintf(line, sizeof(line), "controllers: %s does not answer the version check", u->name);
        l->log(line);
        return false;
    }
    const uint8_t major = r[LINK_REG_VERSION], minor = r[LINK_REG_MINOR], protocol = r[LINK_REG_PROTOCOL];
    const bool ok = protocol == LINK_PROTOCOL && major == u->major && minor >= u->minor;
    // Another register map may have something else in the place of these.
    char build[20] = "not-asked", target[20] = "not-asked", why[64] = "";
    const bool fits = protocol != LINK_PROTOCOL || target_ok(l, u, target, sizeof(target), why, sizeof(why));
    const bool other = protocol == LINK_PROTOCOL && build_id(l, u, build, sizeof(build));
    snprintf(line, sizeof(line), "controllers: %s firmware=%u.%u protocol=%u target=%s build=%s%s", u->name, major,
             minor, protocol, target, build, ok && fits ? "" : " refused");
    l->log(line);
    if (other) {
        snprintf(line, sizeof(line), "controllers: %s is from other sources than this supervisor's (%08lx)", u->name,
                 (unsigned long)u->sources);
        l->log(line);
    }
    if (!ok) {
        snprintf(line, sizeof(line), "controllers: %s needs firmware %u.%u or a later %u.x, protocol %u", u->name,
                 u->major, u->minor, u->major, (unsigned)LINK_PROTOCOL);
        l->log(line);
    }
    if (!fits) {
        snprintf(line, sizeof(line), "controllers: %s %s", u->name, why);
        l->log(line);
    }
    return ok && fits;
}

sv_result_t ct_versions(const ct_link_t *l, uint8_t run, unsigned *which) {
    *which = 0;
    for (unsigned i = 0; i < UNITS; i++) {
        if ((run & ct_units[i].run) && !version_ok(l, &ct_units[i]) && *which == 0) {
            *which = i + 1;
        }
    }
    return *which ? SV_FAIL : SV_PASS;
}

sv_result_t ct_settings(const ct_link_t *l, uint8_t run, bool ntsc) {
    sv_result_t result = SV_PASS;
    for (unsigned i = 0; i < UNITS; i++) {
        const ct_unit_t *const u = &ct_units[i];
        if (!(run & u->run) || !u->settings) {
            continue;
        }
        const uint8_t want = u->settings & (ntsc ? LINK_SETTINGS_NTSC : 0);
        bool taken = false;
        for (unsigned n = 0; n < CT_TRIES && !taken; n++) {
            uint8_t got;
            taken = l->write(u->addr, LINK_REG_SETTINGS, &want, 1) >= 0 &&
                    l->read(u->addr, LINK_REG_SETTINGS, &got, 1) >= 0 && got == want;
        }
        char line[80];
        snprintf(line, sizeof(line), "controllers: %s %s %s", u->name, taken ? "set to" : "did not take the setting",
                 ntsc ? "NTSC" : "PAL");
        l->log(line);
        if (!taken) {
            result = SV_FAIL;
        }
    }
    return result;
}

sv_result_t ct_roms(const ct_link_t *l, bool stubs, unsigned *which) {
    static const char *const eeprom[] = {"ok", "empty", "damaged", "no-answer", "partial"};  // LINK_ROMS_EE_...
    static const char *const names[] = {"BASIC", "KERNAL", "character ROM"};
    char line[112];
    uint8_t r[LINK_ROMS_LEN];
    bool answered = false;
    *which = 0;
    for (unsigned n = 0; n < CT_TRIES && !answered; n++) {
        answered = l->read(LINK_ADDR_U1401, LINK_REG_ROMS, r, sizeof(r)) >= 0 && (r[0] ^ r[1]) == 0xFF;
    }
    if (!answered) {
        l->log("roms: u1401 does not answer the ROM check");
        return SV_FAIL;
    }
    snprintf(line, sizeof(line), "roms: id=%02x%02x%02x%02x%02x%02x%02x%02x eeprom=%s", r[2], r[3], r[4], r[5], r[6],
             r[7], r[8], r[9], r[11] < sizeof(eeprom) / sizeof(eeprom[0]) ? eeprom[r[11]] : "?");
    l->log(line);
    for (unsigned i = 0; i < 3; i++) {
        const bool valid = r[0] & (LINK_ROMS_BASIC << i), stub = r[0] & (LINK_ROMS_STUB_BASIC << i);
        if ((!valid || (stub && !stubs)) && *which == 0) {
            *which = i + 1;
        }
        const char *text = NULL;
        if (!valid) {
            text = "missing or invalid";
        } else if (stub) {
            text = stubs ? "missing, a stub is in its place" : "missing, its stub is refused (bringup stubs)";
        } else if (!(r[10] & (LINK_ROMS_BASIC << i))) {
            text = "not usable from the EEPROM, using the one in U1401's firmware";
        }
        if (text) {
            snprintf(line, sizeof(line), "roms: %s %s", names[i], text);
            l->log(line);
        }
    }
    return *which ? SV_FAIL : SV_PASS;
}

// The state in r[0] and the number in r[1].
static bool clear_state(const ct_link_t *l, uint8_t r[LINK_CLEAR_LEN]) {
    return l->read(LINK_ADDR_U1401, LINK_REG_CLEAR, r, LINK_CLEAR_LEN) >= 0 && (uint8_t)(r[0] + r[1] + r[2]) == 0;
}

sv_result_t ct_clear_ram(const ct_link_t *l, bool start, uint32_t now_ms, uint32_t left_ms) {
    static uint8_t seq;
    static bool sent;
    static uint32_t t_last;
    uint8_t r[LINK_CLEAR_LEN];
    if (start) {
        sent = false;
    } else if (now_ms - t_last < CT_CLEAR_POLL_MS) {
        return SV_PENDING;
    }
    t_last = now_ms;
    if (!sent && left_ms < CT_CLEAR_LAST_MS) {
        return SV_PENDING;  // too late to ask
    }
    if (!clear_state(l, r)) {
        return SV_PENDING;
    }
    if (sent && r[1] == seq && r[0] == LINK_CLEAR_DONE) {
        return SV_PASS;
    }
    if (sent && r[1] == seq && r[0] == LINK_CLEAR_WORKING) {
        return SV_PENDING;
    }
    // Not asked yet, or the request did not arrive whole, or it was dropped.
    // The number follows the one U1401 has, which may be from before a
    // restart of the supervisor.
    sent = false;
    if (left_ms >= CT_CLEAR_LAST_MS) {
        seq = (uint8_t)(r[1] + 1u);
        const uint8_t w[LINK_CLEAR_LEN] = {LINK_CLEAR_REQUEST, seq, (uint8_t)(0u - LINK_CLEAR_REQUEST - seq)};
        sent = l->write(LINK_ADDR_U1401, LINK_REG_CLEAR, w, sizeof(w)) >= 0;
    }
    return SV_PENDING;
}
