// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// A text in each controller's firmware image that says which controller it is
// for, its version, and what it was built for (#386), "board" (the main board)
// or "bench", and F_CPU: "compact64-firmware:cia1:0.2;board,300000000L;". The
// supervisor looks for it before it writes an image into a controller (#343).
// Images from before #386 end after the version.

#ifndef C64FWTAG_H
#define C64FWTAG_H

#include <assert.h>

#define C64FWTAG_START "compact64-firmware:"
#define C64FWTAG_MAX 56  // bytes, with the zero at the end

#define C64FWTAG_STR_(x) #x
#define C64FWTAG_STR(x) C64FWTAG_STR_(x)

// Once per firmware, at file scope. Nothing reads the text at run time, so
// the linker would leave it out: the constructor, which it always keeps,
// refers to it.
#define C64FWTAG(unit, major, minor, target)                                                        \
    static const char c64fwtag[] =                                                                  \
        C64FWTAG_START unit ":" C64FWTAG_STR(major) "." C64FWTAG_STR(minor) ";"                      \
                            target "," C64FWTAG_STR(F_CPU) ";";                                      \
    __attribute__((constructor)) static void c64fwtag_keep(void) {                                  \
        __asm volatile("" : : "r"(c64fwtag));                                                       \
    }                                                                                               \
    static_assert(sizeof(c64fwtag) <= C64FWTAG_MAX, "the supervisor looks for no more")

#endif
