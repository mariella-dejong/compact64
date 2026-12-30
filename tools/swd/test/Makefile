# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the SWD host (firmware/libraries/Compact64Swd, #343) against a
# model of an RP2350's debug port:
#   make -C tools/swd/test

LIB := ../../../firmware/libraries/Compact64Swd/src
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -I$(LIB)

all: test

swd: swd.c target.c target.h $(LIB)/c64swd.c $(LIB)/c64swd.h
	$(CC) $(CFLAGS) -o $@ swd.c target.c $(LIB)/c64swd.c

test: swd
	./swd

clean:
	rm -f swd

.PHONY: all test clean
