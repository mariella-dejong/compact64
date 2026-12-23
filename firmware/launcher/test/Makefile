# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the launcher (#97): assembles it with ca65 and ld65
# (build.py; set CC65 to cc65's folder if they are not on the PATH) and
# runs it in the m6502 emulator with a stub KERNAL.
#   make         build and run the test
#   make clean   remove the build folder

CHIPS := ../../../tools/cia/third_party/chips
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
SOURCES := ../launcher.s ../mailbox.inc ../launcher.cfg ../build.py

all: test

test: build/test_launcher
	./build/test_launcher

build/launcher.h: $(SOURCES) | build
	python3 -I ../build.py build

build/test_launcher: test_launcher.c build/launcher.h | build
	$(CC) $(CFLAGS) -Ibuild -I$(CHIPS) -o $@ test_launcher.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all test clean
