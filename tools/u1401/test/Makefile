# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of U1401's board build (#258): the driver gate and the ROM image
# script. `make -C tools/u1401/test` builds and runs them.

FW := ../../../firmware/u1401
CC ?= cc
CFLAGS ?= -O2 -g
CFLAGS += -std=c11 -Wall -Wextra -Werror -I$(FW)
OUT := build

.PHONY: test clean
test: $(OUT)/test_gate
	$(OUT)/test_gate
	python3 -I test_rom_image.py $(FW)/rom_image.py $(OUT)/rom

$(OUT)/test_gate: test_gate.c $(FW)/gate.c $(FW)/gate.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_gate.c $(FW)/gate.c

clean:
	rm -rf $(OUT)
