// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See drive_mode.h: core 0's side.

#include "drive_mode.h"

#include <stdio.h>

void drive_mode_init(drive_mode_t *m, const drive_mode_hooks_t *hooks, drive_mode_link_t *link, bool possible,
                     bool emulate) {
    *m = (drive_mode_t){.hooks = *hooks, .link = link, .possible = possible, .setting = emulate, .runs = link->runs};
}

static bool wants(const drive_mode_t *m) { return m->link->want & 1u; }

static void want(drive_mode_t *m, bool emulate) {
    drive_mode_link_t *const l = m->link;
    __atomic_store_n(&l->want, (((l->want >> 1) + 1u) << 1) | (emulate ? 1u : 0u), __ATOMIC_RELEASE);
}

bool drive_mode_free(const drive_mode_link_t *l) {
    const uint32_t w = l->want;
    return !(w & 1u) && __atomic_load_n(&l->seen, __ATOMIC_ACQUIRE) == w;
}

static bool waits(const drive_mode_t *m) { return !m->refused && m->setting != (bool)(m->link->runs & 1u); }

const char *drive_mode_waiting(const drive_mode_t *m) {
    if (!waits(m)) {
        return "";
    }
    if (!m->started) {
        return "the C64 has not run yet";
    }
    switch ((drive_waits_t)m->link->waits) {
    case DRIVE_WAITS_BUS:
        return "the serial bus is in use";
    case DRIVE_WAITS_FILE:
        return "a file is open";
    case DRIVE_WAITS_MOTOR:
        return "the drive's motor runs";
    case DRIVE_WAITS_UNSAVED:
        return "sectors are not on the card yet";
    case DRIVE_WAITS_DISK:
        return "the disk is being changed or written to";
    case DRIVE_WAITS_NOT:
        break;
    }
    return "core 1 has not answered yet";
}

static void tell(drive_mode_t *m) {
    char line[120];
    const uint8_t w = m->link->waits;
    const bool reset_helps = w == DRIVE_WAITS_BUS || w == DRIVE_WAITS_FILE || w == DRIVE_WAITS_MOTOR;
    snprintf(line, sizeof(line), "drive mode %s: waits, %s%s", m->setting ? "1541" : "dos", drive_mode_waiting(m),
             reset_helps ? "; a reset of the C64 ends that" : "");
    m->hooks.log(m->hooks.ctx, line);
    m->told = true;
}

void drive_mode_set(drive_mode_t *m, bool emulate) {
    if (m->started && m->setting == emulate && waits(m)) {
        tell(m);  // the same again: nothing else changes
        return;
    }
    m->setting = emulate;
    m->refused = false;
    m->started = true;
    m->told = true;  // until drive_mode_step() asks for a change
}

bool drive_mode_shows_disk(const drive_mode_t *m) {
    const drive_disk_kind_t d = m->hooks.disk(m->hooks.ctx);
    return d != DRIVE_DISK_NONE && (d == DRIVE_DISK_1541 || !(m->link->runs & 1u));
}

static void ask(drive_mode_t *m, bool emulate, uint32_t now_ms) {
    want(m, emulate);
    m->since_ms = now_ms;
    m->told = false;
}

void drive_mode_step(drive_mode_t *m, uint32_t now_ms, bool c64_runs) {
    const drive_mode_hooks_t *const h = &m->hooks;
    m->started = m->started || c64_runs;
    if (!m->started) {
        return;
    }
    // The setting and what core 1 was told.
    if (!m->setting && wants(m)) {
        ask(m, false, now_ms);
    } else if (m->setting && !wants(m) && !m->refused) {
        if (!m->possible) {
            m->refused = true;
            h->log(h->ctx, "drive mode 1541: not possible, no PIO state machine or DMA channel is free");
        } else if (!drive_mode_free(m->link)) {
            // Core 1 has not seen the "DOS" in between: the ROM of the time before is still there.
            ask(m, true, now_ms);
        } else if (h->load_rom(h->ctx)) {
            ask(m, true, now_ms);
        } else {
            m->refused = true;
            h->log(h->ctx, "drive mode 1541: the drive stays with its own DOS");
        }
    }
    // What core 1 has done.
    const uint32_t runs = __atomic_load_n(&m->link->runs, __ATOMIC_ACQUIRE);
    const bool emulates = runs & 1u;
    if (runs != m->runs) {
        m->runs = runs;
        m->disk_due = true;
        h->log(h->ctx, emulates ? "drive mode 1541: on" : "drive mode dos: on");
    }
    if (emulates != wants(m)) {
        if (!m->told && now_ms - m->since_ms >= DRIVE_MODE_PATIENCE_MS) {
            tell(m);
        }
        return;  // the disk is for the next one
    }
    // A disk that is on its way counts, and only if it did not get there the one in RAM.
    if (m->disk_due && !h->changes_disk(h->ctx)) {
        m->disk_due = false;
        const drive_disk_kind_t d = h->disk(h->ctx);
        const bool answered = h->disk_answered(h->ctx);
        if (d == DRIVE_DISK_DOS || d == DRIVE_DISK_1541) {
            if (!answered || (d == DRIVE_DISK_1541) != emulates) {
                h->insert_again(h->ctx, emulates);
            }
        } else if (d == DRIVE_DISK_NONE && !emulates && !answered) {
            h->no_disk(h->ctx);
        }
    }
}
