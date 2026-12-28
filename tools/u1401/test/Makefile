# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of U1401's board build (#258): the driver gate, the ROM image
# script, the choice and check of the ROM images (#52), its request to
# clear the RAM (#88), and the fault handler of all three controllers (#132).
# `make -C tools/u1401/test` builds and runs them.

FW := ../../../firmware/u1401
CC ?= cc
CFLAGS ?= -O2 -g
LIBS := ../../../firmware/libraries
CFLAGS += -std=c11 -Wall -Wextra -Werror -I$(FW) -I$(LIBS)/Compact64Bus/src -I$(LIBS)/Compact64Link/src
OUT := build

.PHONY: test clean
test: $(OUT)/test_gate $(OUT)/test_roms $(OUT)/test_clear $(OUT)/test_fault
	$(OUT)/test_gate
	$(OUT)/test_roms
	$(OUT)/test_clear
	$(OUT)/test_fault
	python3 -I test_rom_image.py $(FW)/rom_image.py $(OUT)/rom

$(OUT)/test_gate: test_gate.c $(FW)/gate.c $(FW)/gate.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_gate.c $(FW)/gate.c

$(OUT)/test_roms: test_roms.c $(FW)/roms.c $(FW)/roms.h $(LIBS)/Compact64Link/src/c64link.h $(LIBS)/Compact64RomStore/src/c64romstore.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -I$(LIBS)/Compact64RomStore/src -I../../clock/test/stub -o $@ test_roms.c $(FW)/roms.c

$(OUT)/test_clear: test_clear.c $(FW)/clear.c $(FW)/clear.h $(LIBS)/Compact64Link/src/c64link.h
	@mkdir -p $(OUT)
	$(CC) $(CFLAGS) -o $@ test_clear.c $(FW)/clear.c

$(OUT)/test_fault: test_fault.cpp stubs/sim.h $(LIBS)/Compact64Bus/src/c64fault.h
	@mkdir -p $(OUT)
	$(CXX) -std=c++17 -O2 -g -Wall -Wextra -Werror -Istubs -I$(LIBS)/Compact64Bus/src -o $@ test_fault.cpp

clean:
	rm -rf $(OUT)
