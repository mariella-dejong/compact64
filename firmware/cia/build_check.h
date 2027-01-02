// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// Stops a build of the CIA controllers that is too slow for the C64's bus
// (#386). firmware/build.sh builds them for 300 MHz by itself; this is for
// FREQ and for the Arduino IDE, whose own default is 150 MHz.
// CIA_ALLOW_SLOW=1 allows it, for measurements on the bench:
//   FREQ=150 DEFS=CIA_ALLOW_SLOW=1 BOARD=weact firmware/build.sh cia1
// The supervisor refuses such an image all the same.

#ifndef CIA_BUILD_CHECK_H
#define CIA_BUILD_CHECK_H

#include <c64versions.h>

#if F_CPU < CIA_MIN_MHZ * 1000000 && !CIA_ALLOW_SLOW
#error "The CIA controllers need a CPU clock of 300 MHz: with less, the read data comes after PHI2 has fallen"
#endif

#endif
