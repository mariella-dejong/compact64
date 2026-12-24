// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The SD card as a USB drive (#96). See c64msc.h.

#include "c64msc.h"

#include <string.h>

const char *c64msc_owner_name(c64msc_owner_t owner) {
    switch (owner) {
    case C64MSC_NO_CARD:
        return "no card";
    case C64MSC_FIRMWARE:
        return "firmware";
    case C64MSC_TO_USB:
        return "to USB";
    case C64MSC_USB:
        return "USB";
    }
    return "?";
}

static uint32_t now(const c64msc_t *m) {
    return m->hooks.millis(m->hooks.ctx);
}

static bool usb_enter(c64msc_t *m) {
    return !m->hooks.usb_enter || m->hooks.usb_enter(m->hooks.ctx);
}

static void usb_leave(c64msc_t *m) {
    if (m->hooks.usb_leave) {
        m->hooks.usb_leave(m->hooks.ctx);
    }
}

static void lock(c64msc_t *m) {
    if (m->hooks.lock) {
        m->hooks.lock(m->hooks.ctx);
    }
}

static void unlock(c64msc_t *m) {
    if (m->hooks.unlock) {
        m->hooks.unlock(m->hooks.ctx);
    }
}

void c64msc_init(c64msc_t *m, const c64msc_hooks_t *hooks) {
    memset(m, 0, sizeof(*m));
    m->hooks = *hooks;
    m->allowed = true;
    m->owner = C64MSC_NO_CARD;
}

static void drop_caches(c64msc_t *m) {
    m->rcount = 0;
    if (m->wcount || m->wfill) {
        m->lost_writes += m->wcount + (m->wfill ? 1u : 0u);
    }
    m->wcount = 0;
    m->wfill = 0;
}

// Writes the buffer to the card. A partly filled last block is completed
// from the card first. With the lock held (or from the USB side).
static bool write_out(c64msc_t *m) {
    if (!m->wcount && !m->wfill) {
        return true;
    }
    uint32_t n = m->wcount;
    bool ok = true;
    if (m->wfill) {
        uint8_t *b = m->wbuf + 512u * m->wcount;
        uint8_t tmp[512];
        ok = m->dev->read(m->dev->ctx, m->wlba + m->wcount, tmp, 1);
        m->card_reads++;
        if (ok) {
            memcpy(b + m->wfill, tmp + m->wfill, 512u - m->wfill);
        }
        n++;
    }
    if (ok) {
        ok = m->dev->write(m->dev->ctx, m->wlba, m->wbuf, n);
        m->card_writes++;
    }
    if (ok) {
        m->blocks_written += n;
    } else {
        m->write_failed = true;
        m->errors++;
    }
    m->wcount = 0;
    m->wfill = 0;
    return ok;
}

void c64msc_card(c64msc_t *m, const c64sd_blockdev_t *dev) {
    m->new_dev = dev;
    m->card_changed = true;
}

void c64msc_host(c64msc_t *m, bool attached) {
    if (attached != m->host) {
        m->host = attached;
        m->host_ejected = false;  // a new connection may take the card again
        m->prevent = false;
    }
}

void c64msc_allow(c64msc_t *m, bool allowed) {
    m->allowed = allowed;
}

void c64msc_take_back(c64msc_t *m) {
    if (m->owner == C64MSC_USB || m->owner == C64MSC_TO_USB) {
        m->host_ejected = true;  // as if the PC had ejected it
    }
}

bool c64msc_pc_holds(const c64msc_t *m) {
    return m->owner == C64MSC_USB && !m->allowed && m->prevent && m->host && !m->host_ejected;
}

// The firmware gets the card (back).
static void to_firmware(c64msc_t *m) {
    lock(m);
    if (m->owner == C64MSC_USB) {
        (void)write_out(m);
    }
    m->rcount = 0;
    m->owner = C64MSC_FIRMWARE;
    unlock(m);
    m->hooks.acquire(m->hooks.ctx, m->dev);
}

c64msc_owner_t c64msc_poll(c64msc_t *m) {
    if (m->card_changed) {
        m->card_changed = false;
        const c64sd_blockdev_t *dev = m->new_dev;
        // The old card is gone (or replaced): whoever had it loses it.
        if (m->owner == C64MSC_FIRMWARE || m->owner == C64MSC_TO_USB) {
            (void)m->hooks.release(m->hooks.ctx, true);
        }
        lock(m);
        drop_caches(m);
        m->owner = C64MSC_NO_CARD;
        m->dev = NULL;
        m->blocks = 0;
        m->write_failed = false;
        unlock(m);
        if (dev) {
            m->dev = dev;
            m->blocks = dev->blocks(dev->ctx);
            m->host_ejected = false;  // a new medium
            m->owner = C64MSC_FIRMWARE;
            m->hooks.acquire(m->hooks.ctx, dev);
        }
    }
    const bool want_usb = m->dev && m->host && m->allowed && !m->host_ejected;
    switch (m->owner) {
    case C64MSC_NO_CARD:
        break;
    case C64MSC_FIRMWARE:
        if (!want_usb) {
            break;
        }
        m->owner = C64MSC_TO_USB;
        // fall through
    case C64MSC_TO_USB:
        if (!want_usb) {
            m->owner = C64MSC_FIRMWARE;  // it never let go
            break;
        }
        if (m->hooks.release(m->hooks.ctx, false)) {
            lock(m);
            m->prevent = false;
            m->rcount = 0;
            m->wcount = m->wfill = 0;
            m->write_failed = false;
            m->unit_attention = true;
            m->last_io = now(m);
            m->owner = C64MSC_USB;
            m->handovers++;
            unlock(m);
        }
        break;
    case C64MSC_USB:
        if (!want_usb) {
            // Ejected, unplugged or taken back: at once. Not allowed any
            // more: once the PC no longer prevents removal and has been
            // quiet for a while. A PC that has the volume mounted keeps
            // file system data in its cache and prevents removal; taking
            // the card then would corrupt the volume.
            const bool quiet = now(m) - m->last_io >= C64MSC_QUIET_MS;
            if (!m->host || m->host_ejected || !m->dev || (quiet && !m->prevent)) {
                to_firmware(m);
                m->handovers++;
            }
        } else if ((m->wcount || m->wfill) && now(m) - m->last_write >= C64MSC_FLUSH_MS) {
            lock(m);
            if (m->owner == C64MSC_USB) {
                (void)write_out(m);
            }
            unlock(m);
        }
        break;
    }
    return m->owner;
}

// ---- USB side ----------------------------------------------------------------------

bool c64msc_ready(c64msc_t *m, bool *attention) {
    *attention = false;
    if (m->owner != C64MSC_USB) {
        return false;
    }
    if (m->unit_attention) {
        m->unit_attention = false;
        *attention = true;
        return false;
    }
    return true;
}

uint32_t c64msc_blocks(const c64msc_t *m) {
    return m->owner == C64MSC_USB ? m->blocks : 0;
}

bool c64msc_writable(const c64msc_t *m) {
    return m->dev && !m->dev->write_protected;
}

// Is the range inside the card, and may the PC use it now? Takes the lock.
static int32_t enter(c64msc_t *m, uint32_t lba, uint32_t offset, uint32_t len) {
    if (!usb_enter(m)) {
        return 0;
    }
    if (m->owner != C64MSC_USB || !m->dev) {
        usb_leave(m);
        return -1;
    }
    const uint64_t end = (uint64_t)lba * 512u + offset + len;
    if (end > (uint64_t)m->blocks * 512u) {
        usb_leave(m);
        return -1;
    }
    if (m->write_failed) {
        // A buffered write did not reach the card: fail this command, once.
        m->write_failed = false;
        usb_leave(m);
        return -1;
    }
    return 1;
}

int32_t c64msc_read(c64msc_t *m, uint32_t lba, uint32_t offset, void *buf, uint32_t len) {
    const int32_t e = enter(m, lba, offset, len);
    if (e <= 0) {
        return e;
    }
    // Written data first, so that the read sees it.
    if ((m->wcount || m->wfill) && !write_out(m)) {
        m->write_failed = false;
        usb_leave(m);
        return -1;
    }
    uint8_t *out = buf;
    uint32_t left = len;
    lba += offset / 512u;
    offset %= 512u;
    while (left) {
        if (!(m->rcount && lba >= m->rlba && lba < m->rlba + m->rcount)) {
            uint32_t n = m->blocks - lba;
            if (n > C64MSC_CACHE_BLOCKS) {
                n = C64MSC_CACHE_BLOCKS;
            }
            m->rcount = 0;
            m->card_reads++;
            if (!m->dev->read(m->dev->ctx, lba, m->rbuf, n)) {
                m->errors++;
                usb_leave(m);
                return -1;
            }
            m->rlba = lba;
            m->rcount = n;
        }
        uint32_t take = 512u - offset;
        if (take > left) {
            take = left;
        }
        memcpy(out, m->rbuf + 512u * (lba - m->rlba) + offset, take);
        out += take;
        left -= take;
        offset += take;
        if (offset == 512u) {
            offset = 0;
            lba++;
            m->blocks_read++;
        }
    }
    m->last_io = now(m);
    usb_leave(m);
    return (int32_t)len;
}

int32_t c64msc_write(c64msc_t *m, uint32_t lba, uint32_t offset, const void *buf, uint32_t len) {
    if (!c64msc_writable(m)) {
        return -1;
    }
    const int32_t e = enter(m, lba, offset, len);
    if (e <= 0) {
        return e;
    }
    const uint8_t *in = buf;
    uint32_t left = len;
    lba += offset / 512u;
    offset %= 512u;
    // The read cache no longer holds what the card will hold.
    if (m->rcount && lba < m->rlba + m->rcount && lba + (offset + len + 511u) / 512u > m->rlba) {
        m->rcount = 0;
    }
    while (left) {
        const bool empty = !m->wcount && !m->wfill;
        const bool next = !empty && lba == m->wlba + m->wcount && offset == m->wfill;
        if (!empty && !next) {
            if (!write_out(m)) {
                usb_leave(m);
                return -1;
            }
        }
        if (!m->wcount && !m->wfill) {
            m->wlba = lba;
            if (offset) {
                // Starts inside a block: keep the bytes before it.
                m->card_reads++;
                if (!m->dev->read(m->dev->ctx, lba, m->wbuf, 1)) {
                    m->errors++;
                    usb_leave(m);
                    return -1;
                }
            }
        }
        uint32_t take = 512u - offset;
        if (take > left) {
            take = left;
        }
        memcpy(m->wbuf + 512u * m->wcount + offset, in, take);
        in += take;
        left -= take;
        offset += take;
        m->wfill = offset;
        if (offset == 512u) {
            offset = 0;
            m->wfill = 0;
            m->wcount++;
            lba++;
            if (m->wcount == C64MSC_CACHE_BLOCKS && !write_out(m)) {
                m->write_failed = false;
                usb_leave(m);
                return -1;
            }
        }
    }
    m->last_io = m->last_write = now(m);
    usb_leave(m);
    return (int32_t)len;
}

bool c64msc_flush(c64msc_t *m) {
    if (!usb_enter(m)) {
        return true;  // the main loop has it, and writes it out itself
    }
    bool ok = true;
    if (m->owner == C64MSC_USB && m->dev) {
        ok = write_out(m);
    }
    usb_leave(m);
    return ok;
}

void c64msc_start_stop(c64msc_t *m, bool start, bool load_eject) {
    if (!load_eject) {
        return;
    }
    if (!start) {
        (void)c64msc_flush(m);
        m->host_ejected = true;  // c64msc_poll() hands the card back
    } else {
        m->host_ejected = false;
    }
}

void c64msc_prevent(c64msc_t *m, bool prevent) {
    m->prevent = prevent;
}
