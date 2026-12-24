# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor's link (firmware/libraries/Compact64Link,
# target_test.c, #229) and of the launcher hotkey with the link's EVENTS
# register (firmware/cia/launch_hotkey.c, link_test.c, #12, #97):
#   make -C tools/link/test

LINK := ../../../firmware/libraries/Compact64Link/src
CIA := ../../../firmware/cia
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -Istubs -I$(LINK) -I$(CIA)

all: test

target_test: target_test.c $(LINK)/c64link.c $(LINK)/c64link.h stubs/sim.h
	$(CC) $(CFLAGS) -o $@ target_test.c $(LINK)/c64link.c

link_test: link_test.c $(LINK)/c64link.c $(LINK)/c64link.h $(CIA)/launch_hotkey.c $(CIA)/launch_hotkey.h stubs/sim.h
	$(CC) $(CFLAGS) -o $@ link_test.c $(LINK)/c64link.c $(CIA)/launch_hotkey.c

test: target_test link_test
	./target_test
	./link_test

clean:
	rm -f target_test link_test

.PHONY: all test clean
