# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the iCE40 loader (firmware/libraries/Compact64Ice40):
#   make -C tools/ice40/test                      with a made-up image
#   make -C tools/ice40/test U301_BIN=u301.bin    with a real u301.bin

LIB := ../../../firmware/libraries/Compact64Ice40/src
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -Istubs -I$(LIB)

all: test

load: load.c $(LIB)/ice40_load.c $(LIB)/ice40_load.h stubs/sim.h
	$(CC) $(CFLAGS) -o $@ load.c $(LIB)/ice40_load.c

test: load
	./load $(U301_BIN)

clean:
	rm -f load

.PHONY: all test clean
