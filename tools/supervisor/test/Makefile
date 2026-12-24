# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor's start-up state machine
# (firmware/supervisor/startup.c) against a model of the board, and of
# loading U301 in it (u301.c with Compact64Ice40).
#   make                    build and run the tests
#   make V=1                also print the state machine's event log
#   make U301_BIN=u301.bin  load a real u301.bin in the U301 test

SV := ../../../firmware/supervisor
ICE40 := ../../../firmware/libraries/Compact64Ice40/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV)

all: build/startup_test build/u301_test
	./build/startup_test $(if $(V),-v)
	./build/u301_test $(if $(V),-v) $(U301_BIN)

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

# Loading U301 (#257): u301.c and the real loader against an iCE40 model,
# with the Pico SDK stand-ins of tools/ice40/test.
build/u301_test: u301_test.c ice40_sim.c ice40_sim.h $(SV)/u301.c $(SV)/u301.h $(SV)/startup.c $(ICE40)/ice40_load.c | build
	$(CC) $(CPPFLAGS) -I../../ice40/test/stubs -I$(ICE40) $(CFLAGS) -o $@ u301_test.c ice40_sim.c $(SV)/u301.c \
		$(SV)/startup.c $(ICE40)/ice40_load.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
