# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the launcher hotkey (firmware/cia/launch_hotkey.c) and of the
# link's EVENTS register (firmware/libraries/Compact64Link), #12, #97, #229:
#   make -C tools/link/test

LINK := ../../../firmware/libraries/Compact64Link/src
CIA := ../../../firmware/cia
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -Istubs -I$(LINK) -I$(CIA)

all: test

link_test: link_test.c $(LINK)/c64link.c $(LINK)/c64link.h $(CIA)/launch_hotkey.c $(CIA)/launch_hotkey.h stubs/sim.h
	$(CC) $(CFLAGS) -o $@ link_test.c $(LINK)/c64link.c $(CIA)/launch_hotkey.c

test: link_test
	./link_test

clean:
	rm -f link_test

.PHONY: all test clean
