# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the bench instrument (#254): its arithmetic in C and the host
# script. `make -C tools/instrument/test` builds and runs them.

FW := ../../../firmware/bench/instrument
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -I$(FW)
OUT := build

.PHONY: test clean
test: $(OUT)/test_core
	$(OUT)/test_core
	python3 -I -B test_instrument.py

$(OUT)/test_core: test_core.c $(FW)/instrument_core.c $(FW)/instrument_core.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_core.c $(FW)/instrument_core.c

clean:
	rm -rf $(OUT)
