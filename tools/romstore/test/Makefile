# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the ROM image store
# (firmware/libraries/Compact64RomStore/src/c64romstore.c) against a model of
# the AT24C256C on I2C1. The Pico SDK headers are the stand-ins of
# tools/clock/test/stub.
#   make        build and run the tests
#   make asan   the same with AddressSanitizer and UBSan

LIB := ../../../firmware/libraries/Compact64RomStore/src
BUS := ../../../firmware/libraries/Compact64Bus/src
STUB := ../../clock/test/stub
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(STUB) -I$(LIB) -I$(BUS)
SRC := romstore_test.c $(LIB)/c64romstore.c
DEPS := $(SRC) $(LIB)/c64romstore.h $(BUS)/c64bus_pins.h $(wildcard $(STUB)/*/*.h)

all: build/romstore_test
	./build/romstore_test

asan: build/romstore_test_asan
	./build/romstore_test_asan

build/romstore_test: $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $(SRC)

build/romstore_test_asan: $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ $(SRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all asan clean
