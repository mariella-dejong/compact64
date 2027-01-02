# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor's link (firmware/libraries/Compact64Link,
# target_test.c, #229) and of the launcher hotkey with the link's EVENTS
# register (firmware/cia/launch_hotkey.c, link_test.c, #12, #97),
# and of the build ID that the link reports (firmware/build_id.py, #358),
# and of the clock and the image tag in firmware/build.sh (#386):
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
	python3 -B build_id_test.py
	python3 -B build_sh_test.py

clean:
	rm -f target_test link_test

.PHONY: all test clean
