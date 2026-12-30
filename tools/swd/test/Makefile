# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the SWD host (firmware/libraries/Compact64Swd, #343) against a
# model of an RP2350's debug port:
#   make -C tools/swd/test

LIB := ../../../firmware/libraries/Compact64Swd/src
PROGRAM := ../../../firmware/swd-flash
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -I$(LIB)

all: test

flash: flash.c target.c target.h host/flash_hw.h $(PROGRAM)/flash.c $(PROGRAM)/flash.h $(wildcard $(LIB)/*)
	$(CC) $(CFLAGS) -Ihost -I$(PROGRAM) -o $@ flash.c target.c $(PROGRAM)/flash.c $(LIB)/c64swd.c $(LIB)/c64swd_flash.c

swd: swd.c target.c target.h $(LIB)/c64swd.c $(LIB)/c64swd.h
	$(CC) $(CFLAGS) -o $@ swd.c target.c $(LIB)/c64swd.c

test: swd flash
	./swd
	./flash

clean:
	rm -f swd flash

.PHONY: all test clean
