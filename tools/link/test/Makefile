# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the supervisor's link (firmware/libraries/Compact64Link),
# #229:
#   make -C tools/link/test

LINK := ../../../firmware/libraries/Compact64Link/src
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -Istubs -I$(LINK)

all: test

target_test: target_test.c $(LINK)/c64link.c $(LINK)/c64link.h stubs/sim.h
	$(CC) $(CFLAGS) -o $@ target_test.c $(LINK)/c64link.c

test: target_test
	./target_test

clean:
	rm -f target_test

.PHONY: all test clean
