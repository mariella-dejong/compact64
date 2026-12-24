# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the virtual Datasette (firmware/libraries/Compact64Tape), #101:
#   make -C tools/tape/test          build and run
# SAN= (empty) builds without the address and undefined-behaviour sanitizers.

TAPE := ../../../firmware/libraries/Compact64Tape/src
SD := ../../../firmware/libraries/Compact64Sd/src
SAN ?= -fsanitize=address,undefined
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror $(SAN) -I$(TAPE) -I$(SD) -I../../sd/test
OUT := build

SRC := test_tape.c $(TAPE)/c64tape.c $(SD)/c64img.c
HDRS := $(wildcard $(TAPE)/*.h $(SD)/c64img.h) pio_sim.h kernal.h ../../sd/test/check.h

all: test

$(OUT)/test_tape: $(SRC) $(HDRS)
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ $(SRC) -lm

test: $(OUT)/test_tape
	./$(OUT)/test_tape

clean:
	rm -rf $(OUT)

.PHONY: all test clean
