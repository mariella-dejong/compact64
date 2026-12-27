# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host simulation of the bench test: make -C tools/bench/sim
# The U301 mode's reference model against the Python one: make u301-ref

ROOT := ../../..
EX := $(ROOT)/firmware/bench/exerciser
LIB := $(ROOT)/firmware/libraries/Compact64Bus/src
CFLAGS ?= -O2 -g -Wall -Wextra -std=c11
CPPFLAGS += -I$(EX) -I$(LIB)

all: run

sim: sim.c $(EX)/gen.c $(EX)/gen.h $(EX)/gen_int.h $(EX)/engine.h $(LIB)/c64bus_bench.h $(LIB)/c64bus_pins.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ sim.c $(EX)/gen.c -lm

U301 := $(EX)/u301.c $(EX)/u301_ref.c
u301sim: u301sim.c $(U301) $(EX)/u301.h $(EX)/u301_ref.h
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ u301sim.c $(U301)

run: sim u301sim
	./sim
	./u301sim
	python3 u301_judge_test.py

# The C reference model (u301_ref.c) against ref_u301.py, for all 2^21
# vectors (about a minute).
u301-ref: u301sim
	./u301sim --dump > u301_ref.txt
	cd $(ROOT)/hardware/main-board/cpld/test && python3 -B check.py $(CURDIR)/u301_ref.txt
	rm -f u301_ref.txt

clean:
	rm -f sim u301sim u301_ref.txt

.PHONY: all run u301-ref clean
