# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the 1541 model (#408, firmware/libraries/Compact64Drive).
#   make          build and run the tests (some seconds)
#   make long     the lockstep comparison with 20 times as many cycles
#   make faults   put faults into the model, one at a time: the tests must find
#                 each of them (some 2 minutes)

LIB := ../../../firmware/libraries/Compact64Drive/src
CHIPS := ../../cia/third_party/chips
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
# The reference 6502 is third-party code.
CPPFLAGS += -I$(LIB) -isystem $(CHIPS)
DEPS := $(LIB)/drive1541.c $(LIB)/drive1541.h ref.h Makefile

all: build/unit build/lockstep
	./build/unit
	./build/lockstep

long: build/lockstep
	./build/lockstep 400

faults:
	python3 -B faults.py

build/%: %.c $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LIB)/drive1541.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all long faults clean
