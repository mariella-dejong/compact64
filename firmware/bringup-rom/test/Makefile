# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the bring-up ROM (#259): assembles it with ca65 and ld65
# (build.py; set CC65 to cc65's folder if they are not on the PATH) and
# runs it in the m6502 emulator with models of the C64's chips, the CIAs
# from the CIA controllers' 6526 model.
#   make         build and run the test
#   make clean   remove the build folder

CHIPS := ../../../tools/cia/third_party/chips
CIA := ../../libraries/Compact64Cia/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
SOURCES := ../bringup.s ../results.inc ../bringup.cfg ../build.py ../font.py

all: test

test: build/test_bringup
	./build/test_bringup

build/bringup.h: $(SOURCES) | build
	python3 -I ../build.py build

build/test_bringup: test_bringup.c build/bringup.h $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CFLAGS) -Ibuild -I$(CHIPS) -I$(CIA) -o $@ test_bringup.c $(CIA)/cia6526.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all test clean
