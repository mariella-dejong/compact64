# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the clock synthesizer library
# (firmware/libraries/Compact64Clock/src/c64clock.c) against a model of the
# MS5351M on I2C0. The Pico SDK headers it uses are replaced by stub/.
#   make        build and run the tests
#   make asan   the same with AddressSanitizer and UBSan

LIB := ../../../firmware/libraries/Compact64Clock/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -Istub -I$(LIB)
SRC := clock_test.c $(LIB)/c64clock.c
DEPS := $(SRC) $(LIB)/c64clock.h $(LIB)/c64clock_regs.h $(wildcard stub/*/*.h)

all: build/clock_test
	./build/clock_test

asan: build/clock_test_asan
	./build/clock_test_asan

build/clock_test: $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(SRC)

build/clock_test_asan: $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ $(SRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all asan clean
