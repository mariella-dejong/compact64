# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the USB keyboard mapping (firmware/libraries/Compact64Keys).
#   make          build and run the tests
#   make clean    remove the build folder

KEYS := ../../../firmware/libraries/Compact64Keys/src
CIA := ../../../firmware/libraries/Compact64Cia/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(KEYS) -I$(CIA)

all: keys

keys: build/keys
	./build/keys

build/keys: keys.c $(KEYS)/c64keys.c $(KEYS)/c64keys.h $(CIA)/cia_matrix.c $(CIA)/cia_matrix.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ keys.c $(KEYS)/c64keys.c $(CIA)/cia_matrix.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all keys clean
