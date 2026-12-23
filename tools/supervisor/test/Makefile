# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor's start-up state machine
# (firmware/supervisor/startup.c) against a model of the board.
#   make        build and run the tests
#   make V=1    also print the state machine's event log

SV := ../../../firmware/supervisor
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV)

all: build/startup_test
	./build/startup_test $(if $(V),-v)

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
