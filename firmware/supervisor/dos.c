// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// DOS of the virtual drive, see dos.h.

#include "dos.h"

#include <string.h>

// The power-on message. A real 1541 says "73,CBM DOS V2.6 1541,00,00".
#define DOS_VERSION_TEXT "COMPACT 64 DOS V0.1"

static const char *status_text(unsigned code) {
    switch (code) {
    case DOS_OK:
        return " OK";
    case DOS_SCRATCHED:
        return " FILES SCRATCHED";
    case DOS_READ_ERROR:
        return "READ ERROR";
    case DOS_WRITE_ERROR:
        return "WRITE ERROR";
    case DOS_WRITE_PROTECT:
        return "WRITE PROTECT ON";
    case DOS_ID_MISMATCH:
        return "DISK ID MISMATCH";
    case DOS_SYNTAX_ANY:
    case DOS_SYNTAX:
    case DOS_SYNTAX_LONG:
    case DOS_SYNTAX_PATTERN:
    case DOS_SYNTAX_NAME:
        return "SYNTAX ERROR";
    case DOS_WRITE_OPEN:
        return "WRITE FILE OPEN";
    case DOS_NOT_OPEN:
        return "FILE NOT OPEN";
    case DOS_NOT_FOUND:
        return "FILE NOT FOUND";
    case DOS_FILE_EXISTS:
        return "FILE EXISTS";
    case DOS_TYPE_MISMATCH:
        return "FILE TYPE MISMATCH";
    case DOS_NO_CHANNEL:
        return "NO CHANNEL";
    case DOS_DIR_ERROR:
        return "DIR ERROR";
    case DOS_DISK_FULL:
        return "DISK FULL";
    case DOS_VERSION:
        return DOS_VERSION_TEXT;
    case DOS_NOT_READY:
        return "DRIVE NOT READY";
    default:
        return "ERROR";
    }
}

// "62,FILE NOT FOUND,00,00" and a carriage return, as the 1541 sends it. `count`
// stands where the 1541 gives the track.
static void set_status(dos_t *dos, unsigned code, unsigned count) {
    char *p = dos->status;
    *p++ = (char)('0' + code / 10 % 10);
    *p++ = (char)('0' + code % 10);
    *p++ = ',';
    const char *t = status_text(code);
    const size_t n = strlen(t);
    memcpy(p, t, n);
    p += n;
    memcpy(p, ",00,00\r", 7);
    p[1] = (char)('0' + count / 10 % 10);
    p[2] = (char)('0' + count % 10);
    p += 7;
    dos->status_len = (uint8_t)(p - dos->status);
    dos->status_pos = 0;
    dos->status_code = (uint8_t)code;
}

void dos_set_status(dos_t *dos, unsigned code) { set_status(dos, code, 0); }

static unsigned writers(const dos_t *dos) {
    unsigned n = 0;
    for (unsigned i = 0; i < 16; i++) {
        n += dos->ch[i].kind == DOS_CH_WRITE;
    }
    return n;
}

// A file that was being written is gone, as if it never was: its sectors are
// still free on the disk.
static void forget(dos_t *dos, unsigned sa) {
    if (dos->ch[sa].kind != DOS_CH_WRITE) {
        return;
    }
    dos_writer_t *w = dos->w;
    dos->ch[sa].kind = DOS_CH_CLOSED;
    w->lost = w->lost + 1;
    w->closing &= (uint16_t)~(1u << sa);
    if (w->append_sa == sa) {
        w->append_sa = 0;
    }
    if (!writers(dos)) {
        memset(w->taken, 0, sizeof(w->taken));
    }
}

void dos_forget_files(dos_t *dos) {
    for (unsigned i = 0; i < 16; i++) {
        forget(dos, i);
    }
}

// Without writing anything: as after a reset of a 1541, or its command UI.
static void close_all(dos_t *dos) {
    dos_forget_files(dos);
    for (unsigned i = 0; i < 16; i++) {
        dos->ch[i].kind = DOS_CH_CLOSED;
    }
}

void dos_set_writer(dos_t *dos, dos_writer_t *w) {
    memset(w, 0, sizeof(*w));
    dos->w = w;
}

void dos_reset(dos_t *dos, const vd_image_t *img, uint8_t device) {
    dos_writer_t *w = dos->w;
    if (w) {
        dos_forget_files(dos);
        w->closing = 0;
        w->waits = false;
        w->append_sa = 0;
        memset(w->taken, 0, sizeof(w->taken));
        w->forgotten = w->asked;
    }
    memset(dos, 0, sizeof(*dos));
    dos->img = img;
    dos->device = device;
    dos->w = w;
    dos->busy = w && w->asked;
    dos_set_status(dos, DOS_VERSION);
}

void dos_set_image(dos_t *dos, const vd_image_t *img) {
    close_all(dos);
    dos->img = img;
    dos->last_file[0] = '\0';
}

static void open_file(dos_t *dos, uint8_t sa, char *name);
static void open_waiting(dos_t *dos);
static void go_on(dos_t *dos);
static void job_done(dos_t *dos, unsigned status);

static void let_go(dos_t *dos, dos_req_op_t op) {
    dos_forget_files(dos);
    dos->img = NULL;  // files that are open wait, see dos_peek()
    dos->mount_name[0] = '\0';
    dos->mount_op = op;
    dos->mount_pending = true;
}

bool dos_insert(dos_t *dos) {
    if (!dos->can_mount || dos->mount_pending) {
        return false;
    }
    if (dos->busy) {
        dos->w->insert_next = true;
        return true;
    }
    let_go(dos, DOS_REQ_INSERT);
    return true;
}

bool dos_file_open(const dos_t *dos, bool writing) {
    if (writing) {
        return writers(dos) != 0;
    }
    for (unsigned i = 0; i < 16; i++) {
        if (dos->ch[i].kind != DOS_CH_CLOSED && dos->ch[i].kind != DOS_CH_GONE) {
            return true;
        }
    }
    return false;
}

bool dos_swap(dos_t *dos, bool quiet) {
    if (!dos->can_mount || dos->mount_pending || dos->list_pending || dos->busy || writers(dos)) {
        return false;
    }
    if (!quiet && dos_file_open(dos, false)) {
        return false;
    }
    let_go(dos, DOS_REQ_SWAP);
    return true;
}

// The answer to dos_swap() and dos_insert(), and to the command I.
static void swap_done(dos_t *dos, const vd_image_t *img, unsigned status) {
    const dos_req_op_t op = dos->mount_op;
    dos->mount_op = DOS_REQ_CD;
    if (dos->w && (status == DOS_OK || !img)) {
        dos->w->unsure = false;
    }
    if (dos->cd_next) {  // the program wants a disk of its own choice
        dos->cd_next = false;
        return;  // mount_pending stays, now for mount_name
    }
    dos->mount_pending = false;
    dos->img = img;
    if (status == DOS_OK || !img) {  // not the disk from before
        dos->last_file[0] = '\0';
        for (unsigned i = 0; i < 16; i++) {
            if (dos->ch[i].kind == DOS_CH_FILE) {
                dos->ch[i].kind = DOS_CH_GONE;
            }
        }
    }
    if (op == DOS_REQ_RELOAD) {
        dos_set_status(dos, status);
    }
    open_waiting(dos);
}

void dos_mount_done(dos_t *dos, const vd_image_t *img, unsigned status) {
    if (dos->mount_op != DOS_REQ_CD) {
        swap_done(dos, img, status);
        return;
    }
    const bool was_pending = dos->mount_pending;
    dos->mount_pending = false;
    dos->img = img;
    dos->last_file[0] = '\0';
    if (!was_pending) {
        for (unsigned i = 0; i < 16; i++) {  // a listing of the card goes on
            if (dos->ch[i].kind == DOS_CH_FILE) {
                dos->ch[i].kind = DOS_CH_CLOSED;
            }
        }
        return;
    }
    dos_set_status(dos, status);
    open_waiting(dos);
}

void dos_list_done(dos_t *dos, const uint8_t *list, uint16_t len, unsigned status) {
    if (!dos->list_pending) {
        return;
    }
    dos->list_pending = false;
    dos_channel_t *ch = &dos->ch[dos->list_sa];
    if (ch->kind == DOS_CH_LIST) {  // not closed meanwhile
        ch->kind = status == DOS_OK ? DOS_CH_DIR : DOS_CH_CLOSED;
        ch->list = list;
        ch->list_len = len;
        ch->pos = 0;
        dos_set_status(dos, status);
    }
    if (!dos->mount_pending) {
        open_waiting(dos);
    }
}

bool dos_request(const dos_t *dos, dos_request_t *r) {
    if (dos->w && dos->w->asked) {
        r->op = DOS_REQ_WRITE;
        r->job = &dos->w->job;
        memcpy(r->name, dos->w->job.name, sizeof(dos->w->job.name));
        return true;
    }
    if (!dos->mount_pending && !dos->list_pending) {
        return false;
    }
    r->job = NULL;
    r->op = dos->mount_pending ? dos->mount_op : DOS_REQ_LIST;
    memcpy(r->name, dos->mount_pending ? dos->mount_name : dos->list_name, sizeof(r->name));
    return true;
}

void dos_answer(dos_t *dos, const dos_request_t *r, bool stale, unsigned status, const dos_answer_t *a) {
    if (r->op == DOS_REQ_WRITE) {
        job_done(dos, status);
    } else if (r->op == DOS_REQ_LIST) {
        if (!stale) {
            dos_list_done(dos, a->list, a->list_len, status);
        }
    } else if (!(stale && dos->mount_pending)) {
        // An answer to a CD: from before a reset is dropped if a new CD:
        // waits; it is asked for next, with the new name.
        dos_mount_done(dos, a->img, status);
    }
}

// The channels opened while core 0 was busy.
static void open_waiting(dos_t *dos) {
    for (unsigned sa = 0; sa < 15; sa++) {
        if (dos->ch[sa].kind == DOS_CH_WAIT) {
            char name[DOS_NAME_MAX];
            memcpy(name, dos->ch[sa].name, sizeof(name));
            open_file(dos, (uint8_t)sa, name);
        }
    }
    go_on(dos);
}

// ---- Directory listing ----

static void put(dos_t *dos, uint8_t b) {
    if (dos->dir_len < DOS_DIR_MAX) {
        dos->dir[dos->dir_len++] = b;
    }
}

static void put_text(dos_t *dos, const char *s) {
    while (*s) {
        put(dos, (uint8_t)*s++);
    }
}

// A BASIC line: link (the C64 relinks after loading), line number, text.
static void line_start(dos_t *dos, unsigned number) {
    put(dos, 0x01);
    put(dos, 0x01);
    put(dos, (uint8_t)number);
    put(dos, (uint8_t)(number >> 8));
}

static const char *const type_names[8] = {"DEL", "SEQ", "PRG", "USR", "REL", "???", "???", "???"};

static int build_directory(dos_t *dos, const char *pattern) {
    char name[17], id[6];
    unsigned free_blocks;
    if (d64_header(dos->img, name, id, &free_blocks) < 0) {
        return -1;
    }
    dos->dir_len = 0;
    put(dos, 0x01);  // loaded at $0401
    put(dos, 0x04);
    line_start(dos, 0);
    put(dos, 0x12);  // reverse on
    put(dos, '"');
    put_text(dos, name);
    put(dos, '"');
    put(dos, ' ');
    put_text(dos, id);
    put(dos, 0);

    d64_dir_t dir;
    d64_entry_t e;
    if (d64_dir_open(dos->img, &dir) < 0) {
        return -1;
    }
    int r;
    while ((r = d64_dir_next(&dir, &e)) > 0) {
        if (dos->dir_len + 40u + 32u > DOS_DIR_MAX) {
            break;  // keep room for "BLOCKS FREE."
        }
        if (pattern && *pattern && !d64_match(pattern, e.name)) {
            continue;
        }
        line_start(dos, e.blocks);
        put_text(dos, e.blocks < 10 ? "   " : e.blocks < 100 ? "  " : " ");
        put(dos, '"');
        put_text(dos, e.name);
        put(dos, '"');
        for (size_t i = strlen(e.name); i < 16; i++) {
            put(dos, ' ');
        }
        put(dos, e.closed ? ' ' : '*');
        put_text(dos, type_names[e.type & 7]);
        put(dos, e.locked ? '<' : ' ');
        put(dos, 0);
    }
    if (r < 0) {
        return -1;
    }
    line_start(dos, free_blocks);
    put_text(dos, "BLOCKS FREE.");
    put(dos, 0);
    put(dos, 0);  // end of the program
    put(dos, 0);
    return 0;
}

// ---- Writing ----

// Copies a name of at most 16 characters, as a 1541 cuts longer ones. It ends
// at a shifted space, as in the directory. Returns what follows the whole name
// up to one of `ends`.
static const char *copy_name(char out[17], const char *s, const char *ends) {
    const size_t n = strcspn(s, ends);
    size_t k = 0;
    while (k < n && k < 16 && (uint8_t)s[k] != 0xA0) {
        out[k] = s[k];
        k++;
    }
    out[k] = '\0';
    return s + n;
}

static bool is_pattern(const char *s) { return strpbrk(s, "*?") != NULL; }

// The job goes to core 0, and the bus waits.
static void ask(dos_t *dos, disk_op_t op) {
    disk_job_t *j = &dos->w->job;
    j->op = op;
    j->round = 0;
    j->scratched = 0;
    j->opens = 0;
    j->reserved = dos->w->taken;
    j->tail = dos->w->tail;
    for (unsigned i = 0; i < DISK_JOB_OPEN; i++) {
        const dos_channel_t *ch = &dos->ch[i];
        const uint8_t *at = ch->kind == DOS_CH_FILE ? ch->first : ch->kind == DOS_CH_WRITE ? ch->write.target : NULL;
        if (at && at[0]) {
            memcpy(j->open[j->opens++], at, 2);
        }
    }
    dos->w->forgotten = false;
    dos->w->asked = true;
    dos->busy = true;
}

// An OPEN or a command that has to wait for core 0. The bus waits too, so there
// is never a second one.
static void wait_with(dos_t *dos, uint8_t sa, const char *name) {
    dos->w->waits = true;
    dos->w->waits_sa = sa;
    strncpy(dos->w->waits_name, name, sizeof(dos->w->waits_name) - 1);
    dos->w->waits_name[sizeof(dos->w->waits_name) - 1] = '\0';
    dos->busy = true;
}

// Sets the status and returns false if nothing can be written.
static bool can_write(dos_t *dos) {
    if (!dos->img) {
        dos_set_status(dos, DOS_NOT_READY);
    } else if (!dos->w || !dos->img->write_sector) {
        dos_set_status(dos, DOS_WRITE_PROTECT);
    } else {
        return true;
    }
    return false;
}

static void write_byte(dos_t *dos, unsigned sa, uint8_t byte) {
    dos_write_t *f = &dos->ch[sa].write;
    if (f->pos == 256) {
        uint8_t bam[256];
        uint8_t t = f->track, s = f->sector;
        if (t == D64_DIR_TRACK) {
            // An append to a file that ends on the directory's track, as some
            // disks have them. It goes on elsewhere: what is free here is for
            // the directory, and core 0 takes it without a look at `taken`.
            t = s = 0;
        }
        if (!dos->img || dos->img->read_sector(dos->img->ctx, D64_DIR_TRACK, 0, bam) < 0 ||
            !d64_next_free(bam, dos->w->taken, &t, &s)) {
            dos_set_status(dos, DOS_DISK_FULL);
            forget(dos, sa);
            dos->refuse = true;
            return;
        }
        d64_add_to_set(dos->w->taken, d64_index(t, s));
        f->buf[0] = t;
        f->buf[1] = s;
        if (f->in_tail) {
            memcpy(dos->w->tail, f->buf, 256);
            f->first[0] = t;
            f->first[1] = s;
            f->in_tail = false;
        } else {
            (void)dos->img->write_sector(dos->img->ctx, f->track, f->sector, f->buf);
        }
        memset(f->buf, 0, sizeof(f->buf));
        f->track = t;
        f->sector = s;
        f->blocks++;
        f->pos = 2;
    }
    f->buf[f->pos++] = byte;
    f->changed = true;
}

// The last sector, and the rest is for core 0. False: there is nothing to do.
static bool close_written(dos_t *dos, unsigned sa) {
    dos_write_t *f = &dos->ch[sa].write;
    if (!f->changed) {
        if (f->mode == DISK_APPEND) {
            dos->w->append_sa = 0;
            dos->ch[sa].kind = DOS_CH_CLOSED;
            return false;
        }
        write_byte(dos, sa, '\r');  // a 1541 does not make empty files either
    }
    f->buf[0] = 0;
    f->buf[1] = (uint8_t)(f->pos - 1);
    if (f->in_tail) {
        memcpy(dos->w->tail, f->buf, 256);
    } else {
        (void)dos->img->write_sector(dos->img->ctx, f->track, f->sector, f->buf);
    }
    disk_job_t *j = &dos->w->job;
    memcpy(j->name, f->name, sizeof(j->name));
    j->mode = f->mode;
    j->type = f->type;
    j->track = f->first[0];
    j->sector = f->first[1];
    j->blocks = f->blocks;
    memcpy(j->target, f->target, 2);
    memcpy(j->tail_at, f->tail_at, 2);
    dos->ch[sa].kind = DOS_CH_CLOSED;
    dos->w->sa = (uint8_t)sa;
    ask(dos, DISK_CLOSE);
    return true;
}

static void close_channel(dos_t *dos, unsigned sa) {
    if (dos->ch[sa].kind == DOS_CH_WRITE) {
        dos->w->closing |= (uint16_t)(1u << sa);
    } else {
        dos->ch[sa].kind = DOS_CH_CLOSED;
    }
}

// What is next, once core 0 has nothing to do for the C64: files to close, then
// what has waited for that, then the disk of a program that is being started.
static void go_on(dos_t *dos) {
    dos_writer_t *w = dos->w;
    if (!w || w->asked) {
        return;
    }
    for (unsigned sa = 0; sa < 15; sa++) {
        if (w->closing & (1u << sa)) {
            w->closing &= (uint16_t)~(1u << sa);
            if (close_written(dos, sa)) {
                return;
            }
        }
    }
    if (w->waits && (dos->mount_pending || dos->list_pending)) {
        return;
    }
    dos->busy = false;
    if (w->waits) {
        char name[DOS_NAME_MAX];
        memcpy(name, w->waits_name, sizeof(name));
        w->waits = false;
        open_file(dos, w->waits_sa, name);
    }
    if (!dos->busy && w->insert_next && !dos->mount_pending) {
        w->insert_next = false;
        let_go(dos, DOS_REQ_INSERT);
    }
}

// Core 0 has opened the file: now the bytes can come.
static void start_writing(dos_t *dos) {
    dos_writer_t *w = dos->w;
    const disk_job_t *j = &w->job;
    dos_channel_t *ch = &dos->ch[w->sa];
    dos_write_t *f = &ch->write;
    memset(f, 0, sizeof(*f));
    ch->kind = DOS_CH_WRITE;
    f->mode = j->mode;
    f->type = j->type;
    memcpy(f->name, j->name, sizeof(f->name));
    memcpy(f->target, j->target, 2);
    if (f->mode == DISK_APPEND) {
        memcpy(f->tail_at, j->tail_at, 2);
        memcpy(f->buf, w->tail, 256);
        f->track = f->tail_at[0];
        f->sector = f->tail_at[1];
        f->pos = f->buf[1] < 1 ? 2u : f->buf[1] + 1u;
        f->in_tail = true;
        w->append_sa = w->sa;
    } else {
        f->first[0] = f->track = j->track;
        f->first[1] = f->sector = j->sector;
        f->blocks = 1;
        f->pos = 2;
        d64_add_to_set(w->taken, d64_index(j->track, j->sector));
    }
}

static void job_done(dos_t *dos, unsigned status) {
    dos_writer_t *w = dos->w;
    const disk_op_t op = w->job.op;
    w->asked = false;
    if (status == DOS_READ_ERROR || status == DOS_WRITE_ERROR || status == DOS_ID_MISMATCH || status == DOS_NOT_READY) {
        w->unsure = true;
    }
    if (op == DISK_CLOSE) {
        if (status == DOS_OK) {
            w->saved = w->saved + 1;
        } else {
            w->lost = w->lost + 1;
        }
        if (w->append_sa == w->sa) {
            w->append_sa = 0;
        }
        if (!writers(dos)) {
            memset(w->taken, 0, sizeof(w->taken));
        }
    }
    if (w->forgotten) {
        // The C64 was reset meanwhile. Only bad news of a file that was to be
        // closed replaces the message after the reset.
        if (op == DISK_CLOSE && status != DOS_OK) {
            dos_set_status(dos, status);
        }
    } else if (op == DISK_OPEN) {
        if (status == DOS_OK) {
            start_writing(dos);
        }
        dos_set_status(dos, status);
    } else if (op != DISK_CLOSE || status != DOS_OK) {
        // After a good CLOSE the status stays, also that of a file before it
        // which could not be written.
        set_status(dos, status, w->job.scratched < 99 ? w->job.scratched : 99);
    }
    go_on(dos);
}

// ---- OPEN and commands ----

static bool starts(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
}

// What follows the drive in "0:NAME" or ":NAME", or the whole text without a
// colon. Drive 1 is not there: NULL.
static const char *after_drive(const char *s, size_t n) {
    const char *colon = memchr(s, ':', n);
    if (!colon) {
        return s;
    }
    return colon > s && colon[-1] == '1' ? NULL : colon + 1;
}

// A second name in a command: "0:NAME", ":NAME" or "NAME". Only these are a
// drive, as a name can have a colon too. Drive 1: NULL.
static const char *second_name(const char *s) {
    return s[0] == ':' ? s + 1 : s[0] == '0' && s[1] == ':' ? s + 2 : s[0] == '1' && s[1] == ':' ? NULL : s;
}

// "S/GAMES/:NAME": a folder of the card, as in "$/GAMES/:NAME". Writing works
// only in the image in the drive, and must not take its files instead.
static bool has_path(const char *s) {
    const size_t n = strcspn(s, ":");
    return s[n] && memchr(s, '/', n);
}

// S, R, V and N: fills the job in. Returns DOS_OK or what is wrong.
static unsigned disk_command(disk_job_t *j, const char *cmd, disk_op_t *op) {
    const size_t n = strlen(cmd);
    if (has_path(cmd)) {
        return DOS_SYNTAX_ANY;
    }
    const char *arg = after_drive(cmd, n);
    if (!arg) {
        return DOS_NOT_READY;
    }
    if (cmd[0] == 'V') {
        *op = DISK_VALIDATE;
        return DOS_OK;
    }
    if (arg == cmd || !*arg) {
        return DOS_SYNTAX_NAME;
    }
    memset(j->name, 0, sizeof(j->name));
    if (cmd[0] == 'N') {  // "N:NAME,ID", or without the ID to keep it
        *op = DISK_FORMAT;
        const char *id = copy_name(j->name, arg, ",");
        j->has_id = *id == ',';
        if (j->has_id) {
            if (!id[1] || !id[2]) {
                return DOS_SYNTAX_ANY;
            }
            memcpy(j->id, id + 1, 2);
        }
        return j->name[0] ? DOS_OK : DOS_SYNTAX_NAME;
    }
    const char *equals = strchr(arg, '=');
    if (cmd[0] == 'R') {  // "R:NEW=OLD", "R0:NEW=0:OLD"
        *op = DISK_RENAME;
        if (!equals) {
            return DOS_SYNTAX_ANY;
        }
        const char *old = second_name(equals + 1);
        if (!old) {
            return DOS_NOT_READY;
        }
        char name[17];
        (void)copy_name(name, old, ",");
        (void)copy_name(j->name, arg, "=,");
        strcpy(j->text, name);
        return !name[0] || !j->name[0] ? DOS_SYNTAX_NAME : is_pattern(name) || is_pattern(j->name) ? DOS_SYNTAX_PATTERN : DOS_OK;
    }
    // "S:ONE,0:TWO,THREE*". A type, as in "S:*=S", is for other drives: here it
    // must not scratch everything.
    *op = DISK_SCRATCH;
    if (equals) {
        return DOS_SYNTAX_ANY;
    }
    size_t k = 0;
    while (*arg) {
        const size_t len = strcspn(arg, ",");
        const char *name = k ? second_name(arg) : arg;
        if (!name) {
            return DOS_NOT_READY;
        }
        char one[17];
        (void)copy_name(one, name, ",");
        if (one[0]) {  // it fits, as the command had room for it
            k += (size_t)strlen(strcpy(&j->text[k], one));
            j->text[k++] = ',';
        }
        arg += len + (arg[len] ? 1 : 0);
    }
    j->text[k] = '\0';
    return k ? DOS_OK : DOS_SYNTAX_NAME;
}

static void command(dos_t *dos, char *cmd) {
    size_t n = strlen(cmd);
    while (n && cmd[n - 1] == '\r') {
        cmd[--n] = '\0';
    }
    if (n == 0) {
        return;
    }
    if (cmd[0] == 'I') {  // initialize
        if (dos->w && dos->w->unsure && dos->img && dos->can_mount && !dos->mount_pending && !dos->list_pending) {
            let_go(dos, DOS_REQ_RELOAD);  // as a 1541 reads the BAM of another disk
        } else {
            dos_set_status(dos, DOS_OK);
        }
    } else if (cmd[0] == 'S' || cmd[0] == 'R' || cmd[0] == 'V' || cmd[0] == 'N') {
        if (dos->w && (dos->mount_pending || dos->list_pending)) {
            wait_with(dos, 15, cmd);
            return;
        }
        if (!can_write(dos)) {
            return;
        }
        disk_op_t op;
        const unsigned status = disk_command(&dos->w->job, cmd, &op);
        if (status != DOS_OK) {
            dos_set_status(dos, status);
            return;
        }
        if (op == DISK_FORMAT) {
            close_all(dos);
            dos->last_file[0] = '\0';
        }
        ask(dos, op);
    } else if (starts(cmd, "UI") || starts(cmd, "UJ") || starts(cmd, "U:") || starts(cmd, "U;")) {
        close_all(dos);
        dos_set_status(dos, DOS_VERSION);
    } else if (starts(cmd, "U0>") && n == 4) {  // device number
        const uint8_t d = (uint8_t)cmd[3] & 0x1F;
        if (d >= 4 && d <= 30) {
            dos->device = d;
            dos_set_status(dos, DOS_OK);
        } else {
            dos_set_status(dos, DOS_SYNTAX);
        }
    } else if (starts(cmd, "CD:") || starts(cmd, "CD/")) {  // SD2IEC: change the image
        if (!dos->can_mount) {
            dos_set_status(dos, DOS_SYNTAX);
        } else if (!dos->mount_pending || (dos->mount_op != DOS_REQ_CD && !dos->cd_next)) {
            // (A second CD: meanwhile is ignored.)
            // Let go of the image now: from here on nothing on this side
            // reads it, so the mounter may reuse its memory.
            close_all(dos);
            dos->img = NULL;
            strncpy(dos->mount_name, cmd + 3, sizeof(dos->mount_name) - 1);
            dos->mount_name[sizeof(dos->mount_name) - 1] = '\0';
            dos->cd_next = dos->mount_op != DOS_REQ_CD;
            dos->mount_pending = true;
        }
    } else {
        dos_set_status(dos, DOS_SYNTAX);
    }
}

// "$/", "$/GAMES", "$/G*": a folder of the SD card, by core 0.
static void open_list(dos_t *dos, uint8_t sa, const char *name) {
    // Core 0 writes the new listing over the last one.
    for (unsigned i = 0; i < 16; i++) {
        if (dos->ch[i].kind == DOS_CH_DIR && dos->ch[i].list != dos->dir) {
            dos->ch[i].kind = DOS_CH_CLOSED;
        }
    }
    dos->ch[sa].kind = DOS_CH_LIST;
    dos->list_sa = sa;
    strncpy(dos->list_name, name, sizeof(dos->list_name) - 1);
    dos->list_name[sizeof(dos->list_name) - 1] = '\0';
    dos->list_pending = true;
}

// A file name with what is around it: "@0:NAME,P,W".
typedef struct {
    char name[17];
    bool replace;   // "@:" or "@0:"; '@' alone does not replace anything
    bool bare;      // a '*' at the very start, without ':' or "0:"
    bool drive1;
    bool path;      // "/GAMES/:NAME"
    char mode;      // 'R', 'W', 'A', 'M', or 0
    uint8_t type;   // D64_DEL for any
} file_name_t;

static void parse_name(file_name_t *f, const char *s) {
    memset(f, 0, sizeof(*f));
    const bool at = s[0] == '@';
    s += at;
    f->bare = s[0] == '*';
    const char *name = after_drive(s, strlen(s));
    f->drive1 = !name;
    f->path = has_path(s);
    f->replace = at && name != s;
    const char *opt = copy_name(f->name, name ? name : s, ",");
    while (*opt == ',') {
        switch (*++opt) {
        case 'P':
            f->type = D64_PRG;
            break;
        case 'S':
            f->type = D64_SEQ;
            break;
        case 'U':
            f->type = D64_USR;
            break;
        case 'L':
            f->type = D64_REL;
            break;
        case 'R':
        case 'W':
        case 'A':
        case 'M':
            f->mode = *opt;
            break;
        default:
            break;
        }
        opt += strcspn(opt, ",");
    }
}

// The same name as a file that is being written, or its sectors.
static bool being_written(const dos_t *dos, const char *name, const uint8_t *first) {
    for (unsigned i = 0; i < 15; i++) {
        const dos_channel_t *ch = &dos->ch[i];
        if (ch->kind == DOS_CH_WRITE && (name ? !strcmp(ch->write.name, name) : !memcmp(ch->write.target, first, 2))) {
            return true;
        }
    }
    return false;
}

static void open_to_write(dos_t *dos, uint8_t sa, const file_name_t *f) {
    const bool append = f->mode == 'A' && sa != 1;  // SAVE always makes a new file
    unsigned status = DOS_OK;
    if (f->drive1) {
        status = DOS_NOT_READY;
    } else if (f->path) {
        status = DOS_SYNTAX_ANY;
    } else if (!f->name[0]) {
        status = DOS_SYNTAX_NAME;
    } else if (is_pattern(f->name)) {
        status = DOS_SYNTAX_PATTERN;
    } else if (f->type == D64_REL) {
        status = DOS_TYPE_MISMATCH;  // no REL files
    } else if (being_written(dos, f->name, NULL)) {
        status = DOS_WRITE_OPEN;
    } else if (append && dos->w->append_sa) {
        status = DOS_NO_CHANNEL;
    }
    if (status != DOS_OK) {
        dos_set_status(dos, status);
        return;
    }
    disk_job_t *j = &dos->w->job;
    memcpy(j->name, f->name, sizeof(j->name));
    j->mode = append ? DISK_APPEND : f->replace ? DISK_REPLACE : DISK_NEW;
    j->type = f->type || j->mode == DISK_APPEND ? f->type : sa == 1 ? D64_PRG : D64_SEQ;
    dos->w->sa = sa;
    ask(dos, DISK_OPEN);
}

static void open_file(dos_t *dos, uint8_t sa, char *name) {
    dos_channel_t *ch = &dos->ch[sa];
    if (ch->kind == DOS_CH_WRITE) {  // as on a 1541, the file that was open is closed first
        close_channel(dos, sa);
        wait_with(dos, sa, name);
        go_on(dos);
        return;
    }
    ch->kind = DOS_CH_CLOSED;
    if (sa == 15) {
        command(dos, name);
        return;
    }
    file_name_t f;
    parse_name(&f, name);
    // LOAD reads and SAVE writes, whatever the name says.
    const bool write = name[0] != '$' && (sa == 1 || (sa != 0 && (f.mode == 'W' || f.mode == 'A')));
    const bool card = name[0] == '$' && name[1] == '/' && dos->can_mount;
    if (write && dos->w && (dos->mount_pending || dos->list_pending)) {
        wait_with(dos, sa, name);
        return;
    }
    if (dos->mount_pending || (card && dos->list_pending)) {  // LOAD"*" straight after CD:
        ch->kind = DOS_CH_WAIT;
        strncpy(ch->name, name, sizeof(ch->name) - 1);
        ch->name[sizeof(ch->name) - 1] = '\0';
        return;
    }
    if (card) {  // also without a disk in the drive
        open_list(dos, sa, name + 2);
        return;
    }
    if (!dos->img) {
        dos_set_status(dos, DOS_NOT_READY);
        return;
    }
    if (name[0] == '\0') {
        dos_set_status(dos, DOS_SYNTAX_NAME);
        return;
    }
    if (name[0] == '$') {  // "$", "$0", "$:PAT", "$0:PAT"
        const char *colon = strchr(name, ':');
        if (build_directory(dos, colon ? colon + 1 : NULL) < 0) {
            dos_set_status(dos, DOS_NOT_READY);
            return;
        }
        ch->kind = DOS_CH_DIR;
        ch->list = dos->dir;
        ch->list_len = dos->dir_len;
        ch->pos = 0;
        dos_set_status(dos, DOS_OK);
        return;
    }
    if (write) {
        if (can_write(dos)) {
            open_to_write(dos, sa, &f);
        }
        return;
    }
    // LOAD"*": the file loaded last, else (as for ":*" and "0:*") the first
    // PRG on the disk, as LOAD without a type only takes a PRG there.
    const char *pattern = f.name;
    if (!strcmp(f.name, "*")) {
        if (f.bare && dos->last_file[0]) {
            pattern = dos->last_file;
        } else if (sa == 0 && f.type == D64_DEL) {
            f.type = D64_PRG;
        }
    }
    d64_entry_t e;
    const int r = d64_find(dos->img, pattern, f.type, &e);
    if (r <= 0) {
        dos_set_status(dos, r == 0 ? DOS_NOT_FOUND : DOS_NOT_READY);
        return;
    }
    const uint8_t first[2] = {e.track, e.sector};
    if ((!e.closed && f.mode != 'M') || being_written(dos, NULL, first)) {
        dos_set_status(dos, DOS_WRITE_OPEN);
        return;
    }
    if (d64_file_open(dos->img, e.track, e.sector, &ch->file) < 0) {
        dos_set_status(dos, DOS_NOT_READY);
        return;
    }
    ch->kind = DOS_CH_FILE;
    memcpy(ch->first, first, 2);
    memcpy(dos->last_file, e.name, sizeof(dos->last_file));
    dos_set_status(dos, DOS_OK);
}

// ---- Bus layer ----

void dos_listen(dos_t *dos, uint8_t secondary) {
    const uint8_t sa = secondary & 0x0F;
    dos->refuse = false;
    switch (secondary & 0xF0) {
    case 0xF0:
        dos->listen = DOS_LISTEN_OPEN;
        break;
    case 0xE0:  // CLOSE; closing 15 closes every channel, as on the 1541
        for (unsigned i = sa == 15 ? 0 : sa; i <= sa; i++) {
            close_channel(dos, i);
        }
        go_on(dos);
        dos->listen = DOS_LISTEN_NONE;
        return;
    default:
        dos->listen = DOS_LISTEN_DATA;
        // As a 1541, the drive takes no data without an open file, so the
        // program sees DEVICE NOT PRESENT in ST. Why, the status says already.
        dos->refuse = sa != 15 && dos->ch[sa].kind != DOS_CH_WRITE;
        if (dos->refuse && dos->status_code == DOS_OK) {
            dos_set_status(dos, DOS_NOT_OPEN);
        }
        break;
    }
    dos->listen_sa = sa;
    dos->name_len = 0;
    dos->name_over = false;
}

void dos_byte_in(dos_t *dos, uint8_t byte, bool eoi) {
    (void)eoi;
    if (dos->listen == DOS_LISTEN_OPEN || (dos->listen == DOS_LISTEN_DATA && dos->listen_sa == 15)) {
        if (dos->name_len < DOS_NAME_MAX - 1) {
            dos->name[dos->name_len++] = byte;
        } else if (byte != '\r') {
            dos->name_over = true;
        }
    } else if (dos->listen == DOS_LISTEN_DATA && dos->ch[dos->listen_sa].kind == DOS_CH_WRITE) {
        write_byte(dos, dos->listen_sa, byte);  // data to a file: SAVE, PRINT#
    }
}

void dos_unlisten(dos_t *dos) {
    char text[DOS_NAME_MAX];
    memcpy(text, dos->name, dos->name_len);
    text[dos->name_len] = '\0';
    const bool is_command = dos->listen_sa == 15 && dos->listen != DOS_LISTEN_NONE;
    if (is_command && dos->name_over) {
        dos_set_status(dos, DOS_SYNTAX_LONG);  // cut off, it could mean something else
    } else if (is_command) {
        command(dos, text);
    } else if (dos->listen == DOS_LISTEN_OPEN) {
        open_file(dos, dos->listen_sa, text);
    }
    dos->listen = DOS_LISTEN_NONE;
    dos->name_len = 0;
}

dos_out_t dos_peek(dos_t *dos, uint8_t sa, uint8_t *byte, bool *eoi) {
    sa &= 0x0F;
    const dos_ch_kind_t kind = dos->ch[sa].kind;
    if (dos->busy || kind == DOS_CH_WAIT || kind == DOS_CH_LIST || (sa == 15 && (dos->mount_pending || dos->list_pending))) {
        return DOS_PENDING;  // core 0 is at it, and its status is not there yet
    }
    if (sa == 15) {
        if (dos->status_pos >= dos->status_len) {
            dos_set_status(dos, DOS_OK);
        }
        *byte = (uint8_t)dos->status[dos->status_pos];
        *eoi = dos->status_pos + 1 == dos->status_len;
        return DOS_READY;
    }
    dos_channel_t *ch = &dos->ch[sa];
    if (ch->kind == DOS_CH_DIR) {
        if (ch->pos >= ch->list_len) {
            return DOS_NONE;
        }
        *byte = ch->list[ch->pos];
        *eoi = ch->pos + 1 == ch->list_len;
        return DOS_READY;
    }
    if (ch->kind == DOS_CH_GONE) {
        dos_set_status(dos, DOS_ID_MISMATCH);
        return DOS_NONE;
    }
    if (ch->kind == DOS_CH_FILE) {
        if (dos->mount_pending) {
            return DOS_PENDING;  // dos_swap(): maybe the disk stays
        }
        return d64_file_peek(&ch->file, byte, eoi) > 0 ? DOS_READY : DOS_NONE;
    }
    return DOS_NONE;
}

void dos_advance(dos_t *dos, uint8_t sa) {
    sa &= 0x0F;
    if (sa == 15) {
        if (++dos->status_pos >= dos->status_len) {
            dos_set_status(dos, DOS_OK);  // read once, then "00, OK"
        }
        return;
    }
    dos_channel_t *ch = &dos->ch[sa];
    if (ch->kind == DOS_CH_DIR) {
        ch->pos++;
    } else if (ch->kind == DOS_CH_FILE) {
        uint8_t b;
        bool last;
        (void)d64_file_read(&ch->file, &b, &last);
    }
}
