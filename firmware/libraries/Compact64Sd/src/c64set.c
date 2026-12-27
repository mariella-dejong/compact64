// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Settings file reader; see c64set.h.

#include "c64set.h"

#include <string.h>

static char lower(char c) {
    return (c >= 'A' && c <= 'Z') ? (char)(c - 'A' + 'a') : c;
}

static bool space(char c) {
    return c == ' ' || c == '\t' || c == '\r';
}

static bool same(const char *a, size_t alen, const char *b) {
    const size_t blen = strlen(b);
    if (alen != blen) {
        return false;
    }
    for (size_t i = 0; i < alen; i++) {
        if (lower(a[i]) != lower(b[i])) {
            return false;
        }
    }
    return true;
}

static void trim(const char **s, size_t *n) {
    while (*n && space(**s)) {
        (*s)++;
        (*n)--;
    }
    while (*n && space((*s)[*n - 1])) {
        (*n)--;
    }
}

c64set_status_t c64set_find(const char *text, size_t len, const char *key, char *value, size_t cap,
                            c64set_check_t *check) {
    c64set_status_t status = C64SET_NOT_FOUND;
    unsigned line_no = 0;
    if (check) {
        check->bad_lines = 0;
        check->first_bad = 0;
    }
    if (!text) {
        return C64SET_NOT_FOUND;
    }
    if (len >= 3 && (unsigned char)text[0] == 0xef && (unsigned char)text[1] == 0xbb &&
        (unsigned char)text[2] == 0xbf) {
        text += 3;
        len -= 3;
    }
    while (len) {
        const char *nl = memchr(text, '\n', len);
        size_t n = nl ? (size_t)(nl - text) : len;
        const char *line = text;
        text += nl ? n + 1 : n;
        len -= nl ? n + 1 : n;
        line_no++;
        trim(&line, &n);
        if (n == 0 || line[0] == '#' || line[0] == ';') {
            continue;
        }
        const char *eq = memchr(line, '=', n);
        if (!eq) {
            if (check) {
                if (!check->bad_lines) {
                    check->first_bad = line_no;
                }
                check->bad_lines++;
            }
            continue;
        }
        const char *k = line, *v = eq + 1;
        size_t kn = (size_t)(eq - line), vn = n - kn - 1;
        trim(&k, &kn);
        trim(&v, &vn);
        if (!same(k, kn, key)) {
            continue;
        }
        if (vn + 1 > cap) {
            status = C64SET_TOO_LONG;
            continue;
        }
        memcpy(value, v, vn);
        value[vn] = '\0';
        status = C64SET_OK;
    }
    return status;
}

c64set_video_t c64set_video(const char *text, size_t len, c64set_video_source_t *source) {
    char v[8];
    c64set_video_source_t src = C64SET_VIDEO_DEFAULT;
    c64set_video_t video = C64SET_PAL;
    const c64set_status_t s = c64set_find(text, len, "video", v, sizeof(v), NULL);
    if (s == C64SET_TOO_LONG) {
        src = C64SET_VIDEO_INVALID;
    } else if (s == C64SET_OK) {
        if (same(v, strlen(v), "PAL")) {
            src = C64SET_VIDEO_SET;
        } else if (same(v, strlen(v), "NTSC")) {
            src = C64SET_VIDEO_SET;
            video = C64SET_NTSC;
        } else {
            src = C64SET_VIDEO_INVALID;
        }
    }
    if (source) {
        *source = src;
    }
    return video;
}

const char *c64set_video_name(c64set_video_t video) {
    return video == C64SET_NTSC ? "NTSC" : "PAL";
}
