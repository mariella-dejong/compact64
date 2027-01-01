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
    case DOS_READ_ERROR:
        return "READ ERROR";
    case DOS_WRITE_PROTECT:
        return "WRITE PROTECT ON";
    case DOS_ID_MISMATCH:
        return "DISK ID MISMATCH";
    case DOS_SYNTAX:
    case DOS_SYNTAX_NAME:
        return "SYNTAX ERROR";
    case DOS_NOT_FOUND:
        return "FILE NOT FOUND";
    case DOS_TYPE_MISMATCH:
        return "FILE TYPE MISMATCH";
    case DOS_DIR_ERROR:
        return "DIR ERROR";
    case DOS_VERSION:
        return DOS_VERSION_TEXT;
    case DOS_NOT_READY:
        return "DRIVE NOT READY";
    default:
        return "ERROR";
    }
}

// "62,FILE NOT FOUND,00,00" and a carriage return, as the 1541 sends it.
void dos_set_status(dos_t *dos, unsigned code) {
    char *p = dos->status;
    *p++ = (char)('0' + code / 10 % 10);
    *p++ = (char)('0' + code % 10);
    *p++ = ',';
    const char *t = status_text(code);
    const size_t n = strlen(t);
    memcpy(p, t, n);
    p += n;
    memcpy(p, ",00,00\r", 7);
    p += 7;
    dos->status_len = (uint8_t)(p - dos->status);
    dos->status_pos = 0;
}

static void close_all(dos_t *dos) {
    for (unsigned i = 0; i < 16; i++) {
        dos->ch[i].kind = DOS_CH_CLOSED;
    }
}

void dos_reset(dos_t *dos, const vd_image_t *img, uint8_t device) {
    memset(dos, 0, sizeof(*dos));
    dos->img = img;
    dos->device = device;
    dos_set_status(dos, DOS_VERSION);
}

void dos_set_image(dos_t *dos, const vd_image_t *img) {
    close_all(dos);
    dos->img = img;
    dos->last_file[0] = '\0';
}

static void open_file(dos_t *dos, uint8_t sa, char *name);
static void open_waiting(dos_t *dos);

static void let_go(dos_t *dos, dos_req_op_t op) {
    dos->img = NULL;  // files that are open wait, see dos_peek()
    dos->mount_name[0] = '\0';
    dos->mount_op = op;
    dos->mount_pending = true;
}

bool dos_insert(dos_t *dos) {
    if (!dos->can_mount || dos->mount_pending) {
        return false;
    }
    let_go(dos, DOS_REQ_INSERT);
    return true;
}

bool dos_swap(dos_t *dos, bool quiet) {
    if (!dos->can_mount || dos->mount_pending || dos->list_pending) {
        return false;
    }
    for (unsigned i = 0; i < 16 && !quiet; i++) {
        if (dos->ch[i].kind != DOS_CH_CLOSED && dos->ch[i].kind != DOS_CH_GONE) {
            return false;
        }
    }
    let_go(dos, DOS_REQ_SWAP);
    return true;
}

// The answer to dos_swap() and dos_insert().
static void swap_done(dos_t *dos, const vd_image_t *img, unsigned status) {
    dos->mount_op = DOS_REQ_CD;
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
    if (!dos->mount_pending && !dos->list_pending) {
        return false;
    }
    r->op = dos->mount_pending ? dos->mount_op : DOS_REQ_LIST;
    memcpy(r->name, dos->mount_pending ? dos->mount_name : dos->list_name, sizeof(r->name));
    return true;
}

void dos_answer(dos_t *dos, const dos_request_t *r, bool stale, unsigned status, const dos_answer_t *a) {
    if (r->op == DOS_REQ_LIST) {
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

// ---- OPEN and commands ----

static bool starts(const char *s, const char *prefix) {
    return strncmp(s, prefix, strlen(prefix)) == 0;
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
        dos_set_status(dos, DOS_OK);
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

static void open_file(dos_t *dos, uint8_t sa, char *name) {
    dos_channel_t *ch = &dos->ch[sa];
    ch->kind = DOS_CH_CLOSED;
    if (sa == 15) {
        command(dos, name);
        return;
    }
    const bool card = name[0] == '$' && name[1] == '/' && dos->can_mount;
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
    // "@0:NAME,P,R": @ replaces (a write), then the drive, then type and mode.
    bool write = sa == 1;
    if (name[0] == '@') {
        write = true;
        name++;
    }
    // Only a '*' at the very start, without ':' or "0:", means the last file.
    const bool bare = name[0] == '*';
    char *colon = strchr(name, ':');
    if (colon) {
        name = colon + 1;
    }
    uint8_t type = D64_DEL;  // any type
    char *comma = strchr(name, ',');
    if (comma) {
        *comma = '\0';
        for (char *opt = comma + 1; *opt; opt++) {
            switch (*opt) {
            case 'P':
                type = D64_PRG;
                break;
            case 'S':
                type = D64_SEQ;
                break;
            case 'U':
                type = D64_USR;
                break;
            case 'W':
            case 'A':
                write = true;
                break;
            default:
                break;
            }
            char *next = strchr(opt, ',');
            if (!next) {
                break;
            }
            opt = next;
        }
    }
    if (write) {
        dos_set_status(dos, DOS_WRITE_PROTECT);  // read-only for now
        return;
    }
    // LOAD"*": the file loaded last, else (as for ":*" and "0:*") the first
    // PRG on the disk, as LOAD without a type only takes a PRG there.
    const char *pattern = name;
    if (!strcmp(name, "*")) {
        if (bare && dos->last_file[0]) {
            pattern = dos->last_file;
        } else if (sa == 0 && type == D64_DEL) {
            type = D64_PRG;
        }
    }
    d64_entry_t e;
    const int r = d64_find(dos->img, pattern, type, &e);
    if (r <= 0) {
        dos_set_status(dos, r == 0 ? DOS_NOT_FOUND : DOS_NOT_READY);
        return;
    }
    if (d64_file_open(dos->img, e.track, e.sector, &ch->file) < 0) {
        dos_set_status(dos, DOS_NOT_READY);
        return;
    }
    ch->kind = DOS_CH_FILE;
    memcpy(dos->last_file, e.name, sizeof(dos->last_file));
    dos_set_status(dos, DOS_OK);
}

// ---- Bus layer ----

void dos_listen(dos_t *dos, uint8_t secondary) {
    const uint8_t sa = secondary & 0x0F;
    switch (secondary & 0xF0) {
    case 0xF0:
        dos->listen = DOS_LISTEN_OPEN;
        break;
    case 0xE0:  // CLOSE; closing 15 closes every channel, as on the 1541
        if (sa == 15) {
            close_all(dos);
        } else {
            dos->ch[sa].kind = DOS_CH_CLOSED;
        }
        dos->listen = DOS_LISTEN_NONE;
        return;
    default:
        dos->listen = DOS_LISTEN_DATA;
        break;
    }
    dos->listen_sa = sa;
    dos->name_len = 0;
}

void dos_byte_in(dos_t *dos, uint8_t byte, bool eoi) {
    (void)eoi;
    if (dos->listen == DOS_LISTEN_OPEN || (dos->listen == DOS_LISTEN_DATA && dos->listen_sa == 15)) {
        if (dos->name_len < DOS_NAME_MAX - 1) {
            dos->name[dos->name_len++] = byte;
        }
    } else if (dos->listen == DOS_LISTEN_DATA) {
        dos_set_status(dos, DOS_WRITE_PROTECT);  // data to a file: SAVE, PRINT#
    }
}

void dos_unlisten(dos_t *dos) {
    char text[DOS_NAME_MAX];
    memcpy(text, dos->name, dos->name_len);
    text[dos->name_len] = '\0';
    if (dos->listen == DOS_LISTEN_OPEN) {
        open_file(dos, dos->listen_sa, text);
    } else if (dos->listen == DOS_LISTEN_DATA && dos->listen_sa == 15) {
        command(dos, text);
    }
    dos->listen = DOS_LISTEN_NONE;
    dos->name_len = 0;
}

dos_out_t dos_peek(dos_t *dos, uint8_t sa, uint8_t *byte, bool *eoi) {
    sa &= 0x0F;
    const dos_ch_kind_t kind = dos->ch[sa].kind;
    if (kind == DOS_CH_WAIT || kind == DOS_CH_LIST || (sa == 15 && (dos->mount_pending || dos->list_pending))) {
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
