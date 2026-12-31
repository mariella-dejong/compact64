// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// See target.h.

#include "target.h"

#include <stdio.h>
#include <string.h>

enum { IDLE, REQUEST, TURN_ACK, ACK, READ, TURN_HOST, WRITE };

#define CLOCKS_PER_MS 2000u  // 2 MHz

static void violation(target_t *t, const char *what) {
    if (!t->violations++) {
        snprintf(t->first_violation, sizeof(t->first_violation), "%s", what);
    }
}

static uint32_t now(const target_t *t) { return (uint32_t)(t->clocks / CLOCKS_PER_MS); }

static bool odd(uint32_t v) { return __builtin_parity(v); }

static void cores_reset(target_t *t) {
    memset(t->core, 0, sizeof(t->core));
    t->core[0].mpu = t->core[1].mpu = true;
}

void target_reset(target_t *t) {
    t->dormant = true;
    t->locked = t->in_reset = false;
    memset(t->history, 0, sizeof(t->history));
    t->alert = t->ones = t->count = 0;
    t->phase = IDLE;
    t->select = t->ctrl = 0;
    t->sticky = t->restarting = false;
    t->waits_left = 0;
    cores_reset(t);
}

static bool powered(target_t *t) {
    if (t->restarting && now(t) - t->restart_at >= t->restart_ms) {
        t->restarting = false;
    }
    return (t->ctrl & 0x50000000u) == 0x50000000u && !t->no_power && !t->restarting;
}

// ---- Memory as an access port sees it ----

static bool mem(target_t *t, unsigned c, bool rd, uint32_t *v) {
    const uint32_t a = t->core[c].tar;
    if ((t->core[c].csw & 7u) != 2 || !(t->core[c].csw & 1u << 25) || t->core[c].csw & 1u << 30) {
        violation(t, "CSW: not a secure, privileged 32-bit access");
    }
    if (a >= RAM_BASE && a < RAM_BASE + 4u * RAM_WORDS) {
        uint32_t *const w = &t->ram[(a - RAM_BASE) / 4u];
        if (rd) {
            *v = *w;
        } else {
            *w = *v;
        }
        return true;
    }
    if (a == 0xE000EDF0u) {
        if (rd) {
            const bool ready = t->core[c].regrdy_in == 0;
            if (!ready) {
                t->core[c].regrdy_in--;
            }
            *v = (t->core[c].debug ? 1u : 0) | (t->core[c].halted ? 1u << 17 : 0) | (ready ? 1u << 16 : 0) |
                 (t->core[c].lockup ? 1u << 19 : 0);
        } else if (*v >> 16 == 0xA05Fu) {
            const bool mask = *v & 8u;
            if (t->core[c].regrdy_in && !(*v & 2u)) {
                violation(t, "started before the last register was written");
            }
            if (mask != t->core[c].maskints && !(t->core[c].halted && *v & 2u)) {
                violation(t, "C_MASKINTS changed while the core runs or as it starts");
            }
            if (t->core[c].halted && !(*v & 2u) && t->core[c].mpu) {
                violation(t, "started in RAM with the boot ROM's MPU on");
            }
            t->core[c].maskints = mask;
            t->core[c].debug = *v & 1u;
            t->core[c].halted = (*v & 3u) == 3u;
        }
        return true;
    }
    if (a == 0xE000ED94u) {
        if (rd) {
            *v = t->core[c].mpu ? 5u : 0;
        } else {
            t->core[c].mpu = *v & 1u;
        }
        return true;
    }
    if (a == 0xE000EDF4u && !rd) {
        if (t->core[c].regrdy_in) {
            violation(t, "DCRSR before S_REGRDY");
        }
        if (!t->core[c].halted) {
            violation(t, "register of a running core");
        } else if (*v & 1u << 16) {
            t->core[c].reg[*v & 31u] = t->core[c].dcrdr;
        }
        t->core[c].regrdy_in = 2;
        return true;
    }
    if (a == 0xE000EDF8u) {
        if (rd) {
            *v = t->core[c].dcrdr;
        } else {
            t->core[c].dcrdr = *v;
        }
        return true;
    }
    return false;  // a bus error
}

// ---- Registers ----

// The answer to a request.
static uint32_t request(target_t *t) {
    const bool dp = !t->ap;
    if (dp && t->addr == 0) {
        return 1;  // DPIDR and ABORT always work
    }
    if (dp && t->addr == 4) {
        return 1;
    }
    if (t->sticky) {
        return 4;
    }
    if (dp && t->addr == 8) {
        return 1;
    }
    if (t->stuck && (t->select & 0xFFFFF000u) != 0x80000u) {
        return 2;
    }
    if (t->waits_left) {
        t->waits_left--;
        return 2;
    }
    return 1;
}

static void ap_access(target_t *t, uint32_t *v) {
    const uint32_t reg = (t->select & ~0xFu) + t->addr, off = reg & 0xFFFu, base = reg & ~0xFFFu;
    t->accesses++;
    if (base == 0x80000u) {
        if (off == 0 && !t->rd) {
            if (*v & 1u << 31) {
                cores_reset(t);
                t->restarting = true;
                t->restart_at = now(t);
            } else if (t->restarting) {
                t->rescues++;
                t->restart_at = now(t);
            }
        }
        return;
    }
    if ((base != 0x2000u && base != 0x4000u) || !powered(t)) {
        t->sticky = true;
        return;
    }
    const unsigned c = base == 0x4000u;
    if (off == 0xD00u) {
        if (t->rd) {
            *v = t->core[c].csw;
        } else {
            t->core[c].csw = *v;
        }
    } else if (off == 0xD04u) {
        if (t->rd) {
            *v = t->core[c].tar;
        } else {
            t->core[c].tar = *v;
        }
    } else if (off == 0xD0Cu) {
        t->waits_left = t->busy;
        if (!mem(t, c, t->rd, v)) {
            t->sticky = true;
        }
        if ((t->core[c].csw >> 4 & 3u) == 1) {  // only the low 10 bits count
            t->core[c].tar = (t->core[c].tar & ~0x3FFu) | ((t->core[c].tar + 4u) & 0x3FFu);
        }
    } else if (off == 0xDFCu) {
        *v = 0x34770008u;
    } else {
        violation(t, "unknown access port register");
    }
}

static uint32_t read_value(target_t *t) {
    if (t->ap) {
        uint32_t v = 0;
        const uint32_t old = t->rdbuff;
        ap_access(t, &v);
        t->rdbuff = v;
        return old;
    }
    switch (t->addr) {
    case 0:
        return 0x4C013477u;
    case 4:
        if (t->select & 0xFu) {
            violation(t, "CTRL/STAT with another bank selected");
        }
        return (t->ctrl & 0x50000000u) | (powered(t) ? 0xA0000000u : 0) | (t->sticky ? 0x20u : 0);
    case 12:
        return t->rdbuff;
    default:
        return 0;
    }
}

static void write_value(target_t *t, uint32_t v) {
    if (t->ap) {
        ap_access(t, &v);
    } else if (t->addr == 0) {
        if (v & 0x1Eu) {
            t->sticky = false;
        }
        if (v & 1u) {
            t->stuck = false;
            t->waits_left = 0;
        }
    } else if (t->addr == 4) {
        t->ctrl = v;
    } else if (t->addr == 8) {
        t->select = v;
    }
}

// ---- The line ----

static bool target_drives(const target_t *t) { return t->present && !t->dormant && (t->phase == ACK || t->phase == READ); }

static bool out_bit(const target_t *t) {
    if (!target_drives(t)) {
        return true;  // the pull-up
    }
    if (t->phase == ACK) {
        return t->ack >> t->count & 1u;
    }
    if (t->count == 32) {
        return odd(t->data) ^ (t->flip_parity != 0);
    }
    return t->data >> t->count & 1u;
}

static void dormant_clock(target_t *t, bool bit) {
    static const uint32_t alert[4] = {0x6209F392u, 0x86852D95u, 0xE3DDAFE9u, 0x19BC0EA2u};
    if (t->alert) {
        // Four low, then 0x1A, LSB first.
        const unsigned i = t->alert++ - 1;
        const uint32_t want = 0x1Au << 4;
        if (bit != (want >> i & 1u)) {
            t->alert = 0;
        } else if (i == 11) {
            t->alert = 0;
            t->dormant = false;
            t->locked = true;  // until the line reset
            t->ones = 0;
        }
        return;
    }
    for (unsigned i = 0; i < 3; i++) {
        t->history[i] = t->history[i] >> 1 | t->history[i + 1] << 31;
    }
    t->history[3] = t->history[3] >> 1 | (uint32_t)bit << 31;
    if (!memcmp(t->history, alert, sizeof(alert))) {
        t->alert = 1;
    }
}

static void clock_edge(target_t *t, bool bit) {
    t->clocks++;
    if (!t->present) {
        return;
    }
    if (t->host_drives && target_drives(t)) {
        violation(t, "both drive SWDIO");
    }
    if (t->dormant) {
        dormant_clock(t, bit);
        return;
    }
    t->ones = bit && t->host_drives ? t->ones + 1 : 0;
    if (t->ones >= 50) {
        t->locked = false;
        t->in_reset = true;
        t->phase = IDLE;
        return;
    }
    if (t->locked) {
        return;
    }
    switch (t->phase) {
    case IDLE:
        if (bit && t->host_drives) {
            t->phase = REQUEST;
            t->shift = 1;
            t->count = 1;
        }
        break;
    case REQUEST:
        t->shift |= (uint32_t)bit << t->count;
        if (++t->count < 8) {
            break;
        }
        t->ap = t->shift >> 1 & 1u;
        t->rd = t->shift >> 2 & 1u;
        t->addr = (t->shift >> 3 & 3u) << 2;
        if (odd(t->shift >> 1 & 0x1Fu) || t->shift >> 6 != 2u ||
            (t->in_reset && !(!t->ap && t->rd && t->addr == 0))) {
            t->locked = true;
            t->phase = IDLE;
            break;
        }
        t->in_reset = false;
        t->phase = TURN_ACK;
        break;
    case TURN_ACK:
        if (t->host_drives) {
            violation(t, "no turnaround before the acknowledge");
        }
        t->ack = request(t);
        t->phase = ACK;
        t->count = 0;
        break;
    case ACK:
        if (++t->count == 3) {
            t->count = 0;
            if (t->ack == 1 && t->rd) {
                t->data = read_value(t);
                t->phase = READ;
            } else {
                t->phase = TURN_HOST;
            }
        }
        break;
    case READ:
        if (++t->count == 33) {
            if (t->flip_parity) {
                t->flip_parity--;
            }
            t->phase = TURN_HOST;
        }
        break;
    case TURN_HOST:
        if (t->host_drives) {
            violation(t, "no turnaround after the target");
        }
        t->phase = t->ack == 1 && !t->rd ? WRITE : IDLE;
        t->count = 0;
        t->shift = 0;
        break;
    case WRITE:
        if (t->count < 32) {
            t->shift |= (uint32_t)bit << t->count++;
            break;
        }
        if (bit != odd(t->shift)) {
            violation(t, "write with wrong parity");
        } else {
            write_value(t, t->shift);
        }
        t->phase = IDLE;
        break;
    }
}

// ---- The host's pins ----

static void pin_write(void *ctx, uint32_t bits, unsigned n) {
    target_t *const t = ctx;
    if (!t->host_drives) {
        violation(t, "the host writes with SWDIO as an input");
    }
    for (unsigned i = 0; i < n; i++) {
        clock_edge(t, bits >> i & 1u);
    }
}

static uint32_t pin_read(void *ctx, unsigned n) {
    target_t *const t = ctx;
    uint32_t v = 0;
    for (unsigned i = 0; i < n; i++) {
        const bool b = out_bit(t);
        v |= (uint32_t)b << i;
        clock_edge(t, b);
    }
    return v;
}

static void pin_drive(void *ctx, bool on) { ((target_t *)ctx)->host_drives = on; }
static uint32_t pin_millis(void *ctx) {
    target_t *const t = ctx;
    if (t->program && t->present && powered(t) && t->core[0].debug && !t->core[0].halted && !t->core[0].lockup) {
        t->program();
    }
    return now(t);
}

void target_pins(target_t *t, c64swd_pins_t *pins) {
    *pins = (c64swd_pins_t){t, pin_write, pin_read, pin_drive, pin_millis, NULL};
}
