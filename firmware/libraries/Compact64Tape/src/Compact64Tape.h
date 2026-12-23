// SPDX-License-Identifier: Apache-2.0
// SPDX-FileCopyrightText: 2026 Compact 64 contributors
//
// The supervisor's virtual Datasette (#101): the deck (c64tape.h) and its
// hardware on the RP2350 (c64tape_rp2350.h). Needs Compact64Sd (c64img.h).
//
// COMPACT64_DATASETTE is the switch for the supervisor firmware: 0 (the
// default) leaves the cassette lines alone, 1 builds the virtual Datasette
// in. Build with -DCOMPACT64_DATASETTE=1 to turn it on.

#ifndef COMPACT64TAPE_H
#define COMPACT64TAPE_H

#ifndef COMPACT64_DATASETTE
#define COMPACT64_DATASETTE 0
#endif

#include "c64tape.h"
#include "c64tape_rp2350.h"

#endif
