// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The settings file on the SD card (#96), for now only the video standard
// of #156. The file is /compact64.ini, plain text (ASCII or UTF-8):
//
//   # Compact 64 settings
//   video = NTSC
//
// One "key = value" per line. Keys are case-insensitive; spaces around the
// key and the value do not count; '#' or ';' at the start of a line starts a
// comment; empty lines and a UTF-8 byte order mark are fine; lines may end
// in LF or CR LF. A key that appears twice takes its last value. Lines
// without '=' are errors: they are reported with their number and skipped.
//
// The supervisor (#48) reads the file once at start-up, before it programs
// the clock synthesizer. No card, no file, no "video" line or a value other
// than PAL or NTSC all give PAL, the default (#152, #156); the last two are
// reported, so that a typing error shows up.
//
// The values of c64set_video_t are those of c64clock_standard_t in the
// clock library (Compact64Clock, PR #231): PAL 0, NTSC 1. The supervisor can
// cast one to the other (with a static assertion), or pass the text from
// c64set_find() to c64clock_parse_standard().

#ifndef C64SET_H
#define C64SET_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define C64SET_PATH "/compact64.ini"
#define C64SET_MAX_SIZE 4096  // larger files are not read: an error, not a settings file

typedef enum {
    C64SET_OK = 0,
    C64SET_NOT_FOUND,  // no such key (or no file)
    C64SET_TOO_LONG,   // the value does not fit the buffer
} c64set_status_t;

typedef struct {
    unsigned bad_lines;   // lines without '='
    unsigned first_bad;   // number of the first one, from 1
} c64set_check_t;

// Looks up key in the text of a settings file. Copies the value (trimmed,
// NUL-terminated) into value. *check (if not NULL) counts malformed lines.
c64set_status_t c64set_find(const char *text, size_t len, const char *key, char *value, size_t cap,
                            c64set_check_t *check);

typedef enum {
    C64SET_PAL = 0,   // = C64CLOCK_PAL
    C64SET_NTSC = 1,  // = C64CLOCK_NTSC
} c64set_video_t;

typedef enum {
    C64SET_VIDEO_SET = 0,     // the file says PAL or NTSC
    C64SET_VIDEO_DEFAULT,     // no "video" line, or no file (text NULL): PAL
    C64SET_VIDEO_INVALID,     // a "video" line with another value: PAL, and report it
} c64set_video_source_t;

// The video standard from the settings text (NULL or empty: no file).
c64set_video_t c64set_video(const char *text, size_t len, c64set_video_source_t *source);

// "PAL" or "NTSC".
const char *c64set_video_name(c64set_video_t video);

#ifdef __cplusplus
}
#endif

#endif
