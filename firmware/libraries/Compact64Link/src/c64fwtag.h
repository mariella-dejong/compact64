// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A text in each controller's firmware image that says which controller it is
// for, and its version: "compact64-firmware:u1401:0.7;". The supervisor looks
// for it before it writes an image into a controller (#343).

#ifndef C64FWTAG_H
#define C64FWTAG_H

#include <assert.h>

#define C64FWTAG_START "compact64-firmware:"

#define C64FWTAG_STR_(x) #x
#define C64FWTAG_STR(x) C64FWTAG_STR_(x)

// Once per firmware, at file scope. Nothing reads the text at run time, so
// the linker would leave it out: the constructor, which it always keeps,
// refers to it.
#define C64FWTAG(unit, major, minor)                                                                \
    static const char c64fwtag[] =                                                                  \
        C64FWTAG_START unit ":" C64FWTAG_STR(major) "." C64FWTAG_STR(minor) ";";                     \
    __attribute__((constructor)) static void c64fwtag_keep(void) {                                  \
        __asm volatile("" : : "r"(c64fwtag));                                                       \
    }                                                                                               \
    static_assert(sizeof(c64fwtag) <= 40, "the supervisor looks for at most 40 bytes")

#endif
