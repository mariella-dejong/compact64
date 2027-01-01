# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the 1541 model (#408, firmware/libraries/Compact64Drive).
#   make          build and run the tests (some seconds)
#   make drive    the whole drive with a ROM of our own (rom.s). Needs cc65: set
#                 CC65 to its folder, or have ca65 and ld65 in the PATH
#   make long     the lockstep comparison with 20 times as many cycles
#   make faults   put faults into the model, one at a time: the tests must find
#                 each of them (some 2 minutes)

LIB := ../../../firmware/libraries/Compact64Drive/src
CHIPS := ../../cia/third_party/chips
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
# The reference 6502 is third-party code.
CPPFLAGS += -I$(LIB) -isystem $(CHIPS)
DEPS := $(LIB)/drive1541.c $(LIB)/drive1541.h ref.h Makefile

all: build/unit build/lockstep build/gcr_test
	./build/unit
	./build/lockstep
	./build/gcr_test

drive: build/drive_test build/rom.bin
	./build/drive_test build/rom.bin

long: build/lockstep
	./build/lockstep 400

faults:
	python3 -B faults.py

build/%: %.c $(DEPS) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ $< $(LIB)/drive1541.c

DISK := $(LIB)/disk1541.c $(LIB)/gcr1541.c
build/gcr_test: gcr_test.c $(DISK) $(LIB)/disk1541.h $(LIB)/gcr1541.h $(LIB)/drive1541.h Makefile | build
	$(CC) -I$(LIB) $(CFLAGS) -fsanitize=address,undefined -fno-sanitize-recover=all -o $@ $< $(DISK)

build/drive_test: drive_test.c $(DEPS) $(DISK) $(LIB)/disk1541.h $(LIB)/gcr1541.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -std=gnu11 -o $@ $< $(LIB)/drive1541.c $(DISK)

BIN65 := $(if $(CC65),$(CC65)/bin/)
build/rom.bin: rom.s rom.cfg | build
	$(BIN65)ca65 -o build/rom.o rom.s
	$(BIN65)ld65 -C rom.cfg -o $@ build/rom.o

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all drive long faults clean
