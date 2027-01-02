# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the 6526 model (firmware/libraries/Compact64Cia).
#   make          build and run all tests
#   make unit     only the unit tests (unit.c)
#   make lorenz   only the Lorenz test suite programs
#   make core     only the check of the bus loop's model (core.c)
#   make busrules only the bus rules of 6510 traffic (busrules.c)
#   make matrix   only CIA 1's keyboard matrix (matrix.c)
#   make drive    only the bench's fast loader (drive.c)
#   make gate     only the board builds' driver gate (gate.c, #276)
#   make usbhost  only the hook of CIA 1's USB host, and RESTORE from the
#                 keyboard to the pin (usbhost.cpp)
#   make keyboard only the USB keyboard, from its reports to CIA 1's port
#                 lines (keyboard.cpp)
#   make handover only how core 1 takes up CIA 1's keys (handover.c, #290)
#   make restore  only RESTORE's pulse (restore.c)
#   make clock    only that a build below 300 MHz is an error (#386)
# unit, lorenz and core run twice: as the firmware is built by default, and with
# the timer B bug of the old chips (CIA_TIMER_B_BUG=1).

CIA := ../../../firmware/libraries/Compact64Cia/src
EX := ../../../firmware/bench/exerciser
CHIPS := ../third_party/chips
SUITE := ../third_party/lorenz-2.15/bin
FW := ../../../firmware/cia
KEYS := ../../../firmware/libraries/Compact64Keys/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CXXFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c++17
CPPFLAGS += -I$(CIA)

PROGRAMS := cia1ta cia1tb cia1tab cia1tb123 cia1pb6 cia1pb7 \
            cia2ta cia2tb cia2tb123 cia2pb6 cia2pb7 \
            cntdef cnto2 flipos icr01 imr loadth oneshot

all: unit lorenz core busrules matrix drive gate usbhost keyboard restore handover clock

# usage: $(call compiles,<-D options>): cia/build_check.h with them.
compiles = $(CC) -I../../../firmware/libraries/Compact64Link/src $(1) -fsyntax-only -x c $(FW)/build_check.h
clock:
	$(call compiles,-DF_CPU=300000000L)
	$(call compiles,-DF_CPU=330000000L)
	$(call compiles,-DF_CPU=150000000L -DCIA_ALLOW_SLOW=1)
	! $(call compiles,-DF_CPU=150000000L) 2>/dev/null
	! $(call compiles,-DF_CPU=299000000L -DCIA_ALLOW_SLOW=0) 2>/dev/null
	@grep -q '^#include "build_check.h"' $(FW)/cia.ino && echo "clock: builds below 300 MHz are errors"

unit: build/unit build/unit-bug
	./build/unit
	./build/unit-bug

build/unit: unit.c $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ unit.c $(CIA)/cia6526.c

build/unit-bug: unit.c $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) -DCIA_TIMER_B_BUG=1 -DWANT_TIMER_B_BUG=1 $(CFLAGS) -o $@ unit.c $(CIA)/cia6526.c

lorenz: build/lorenz build/lorenz-bug
	./build/lorenz $(addprefix $(SUITE)/,$(PROGRAMS))
	./build/lorenz-bug $(addprefix $(SUITE)/,$(PROGRAMS))

build/lorenz: lorenz.c $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -Wno-unused-parameter -o $@ lorenz.c $(CIA)/cia6526.c

build/lorenz-bug: lorenz.c $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) -DCIA_TIMER_B_BUG=1 $(CFLAGS) -Wno-unused-parameter -o $@ lorenz.c $(CIA)/cia6526.c

core: build/core build/core-bug
	./build/core
	./build/core-bug

build/core: core.c $(CIA)/cia_core.c $(CIA)/cia_core.h $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ core.c $(CIA)/cia_core.c $(CIA)/cia6526.c

build/core-bug: core.c $(CIA)/cia_core.c $(CIA)/cia_core.h $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) -DCIA_TIMER_B_BUG=1 $(CFLAGS) -o $@ core.c $(CIA)/cia_core.c $(CIA)/cia6526.c

busrules: build/busrules
	./build/busrules

build/busrules: busrules.c $(EX)/cia_cpu.c $(EX)/cia_cpu.h $(EX)/cia_drive.h $(CHIPS)/m6502.h $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) -I$(EX) -I$(CHIPS) $(CFLAGS) -Wno-unused-parameter -o $@ busrules.c $(EX)/cia_cpu.c $(EX)/cia_drive.c $(CIA)/cia6526.c -lm

matrix: build/matrix
	./build/matrix

build/matrix: matrix.c $(CIA)/cia_matrix.c $(CIA)/cia_matrix.h $(EX)/matrix_ref.h | build
	$(CC) $(CPPFLAGS) -I$(EX) $(CFLAGS) -o $@ matrix.c $(CIA)/cia_matrix.c

drive: build/drive
	./build/drive

build/drive: drive.c $(EX)/cia_drive.c $(EX)/cia_drive.h $(EX)/cia_cpu.c $(EX)/cia_cpu.h $(CHIPS)/m6502.h $(CIA)/cia6526.c $(CIA)/cia6526.h | build
	$(CC) $(CPPFLAGS) -I$(EX) -I$(CHIPS) $(CFLAGS) -Wno-unused-parameter -o $@ drive.c $(EX)/cia_drive.c $(EX)/cia_cpu.c $(CIA)/cia6526.c -lm

gate: build/gate
	./build/gate

build/gate: gate.c $(CIA)/cia_gate.c $(CIA)/cia_gate.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ gate.c $(CIA)/cia_gate.c

usbhost: build/usbhost build/usbhost_bench
	./build/usbhost
	./build/usbhost_bench

# The firmware's C files that use the SDK are built as C++: the stubs' SIO
# registers are objects.
USB_CPPFLAGS := $(CPPFLAGS) -Iusbhost_stubs -I$(FW) -I$(KEYS) -DCIA_UNIT=1 -DCIA_USB_HOST=1 -DCIA_WATCH_HOOK=1 -D_Alignas=alignas
USB_LDFLAGS := -Wl,--wrap=panic -Wl,--wrap=__assert_func
USB_DEPS := $(wildcard usbhost_stubs/*.c usbhost_stubs/*.h usbhost_stubs/*/*.h usbhost_stubs/*/*/*.h $(FW)/*.h $(CIA)/*.h $(KEYS)/*.h)

build/usbhost: usbhost.cpp $(FW)/usb_host.cpp $(FW)/usb_keys.c $(FW)/board_restore.c $(FW)/launch_hotkey.c $(KEYS)/c64keys.c $(CIA)/cia_gate.c $(USB_DEPS) | build
	$(CC) -c $(CPPFLAGS) $(CFLAGS) -o build/cia_gate.o $(CIA)/cia_gate.c
	$(CC) -c $(CFLAGS) -o build/launch_hotkey.o $(FW)/launch_hotkey.c
	$(CC) -c $(CFLAGS) -o build/c64keys.o $(KEYS)/c64keys.c
	$(CC) -c $(CFLAGS) -o build/panic.o usbhost_stubs/panic.c
	$(CXX) $(USB_CPPFLAGS) $(CXXFLAGS) $(USB_LDFLAGS) -o $@ usbhost.cpp $(FW)/usb_host.cpp -x c++ $(FW)/board_restore.c $(FW)/usb_keys.c -x none build/launch_hotkey.o build/c64keys.o build/panic.o build/cia_gate.o

# The same without the overcurrent flag, as on the bench's WeAct board.
build/usbhost_bench: build/usbhost
	$(CXX) $(USB_CPPFLAGS) -DUSB_FLT_WIRED=0 $(CXXFLAGS) $(USB_LDFLAGS) -o $@ usbhost.cpp $(FW)/usb_host.cpp -x c++ $(FW)/board_restore.c $(FW)/usb_keys.c -x none build/launch_hotkey.o build/c64keys.o build/panic.o build/cia_gate.o

keyboard: build/keyboard
	./build/keyboard

build/keyboard: keyboard.cpp $(FW)/usb_host.cpp $(FW)/usb_keys.c $(FW)/board_restore.c $(FW)/board_cia1.c $(FW)/launch_hotkey.c $(KEYS)/c64keys.c $(CIA)/cia_matrix.c $(EX)/matrix_ref.h $(USB_DEPS) | build
	$(CC) -c $(CFLAGS) -o build/kb_launch_hotkey.o $(FW)/launch_hotkey.c
	$(CC) -c $(CFLAGS) -o build/kb_c64keys.o $(KEYS)/c64keys.c
	$(CC) -c $(CFLAGS) -o build/kb_panic.o usbhost_stubs/panic.c
	$(CC) -c $(CPPFLAGS) $(CFLAGS) -o build/kb_cia_matrix.o $(CIA)/cia_matrix.c
	$(CXX) $(USB_CPPFLAGS) -I$(EX) $(CXXFLAGS) -Wno-missing-field-initializers $(USB_LDFLAGS) -o $@ keyboard.cpp $(FW)/usb_host.cpp -x c++ $(FW)/board_restore.c $(FW)/usb_keys.c $(FW)/board_cia1.c -x none build/kb_launch_hotkey.o build/kb_c64keys.o build/kb_cia_matrix.o build/kb_panic.o

restore: build/restore
	./build/restore

build/restore: restore.c $(FW)/restore.h | build
	$(CC) -I$(FW) $(CFLAGS) -o $@ restore.c

handover: build/handover
	./build/handover

# handover.c includes cia_bus.c, for its static functions; board_cia1.c gets
# the port levels from the test.
HO_FLAGS = $(CPPFLAGS) -Ibus_stubs -I$(FW) -I$(EX) -DPICO_RP2350=1 -DCIA_UNIT=1 $(CFLAGS) -std=gnu11 -pthread \
           -Wno-unused-parameter -Wno-unused-but-set-variable
build/handover: handover.c $(wildcard $(CIA)/*.c $(CIA)/*.h bus_stubs/*.h bus_stubs/*/*.h bus_stubs/*/*/*.h) $(FW)/board_cia1.c $(FW)/board.h $(EX)/matrix_ref.h | build
	$(CC) -c $(HO_FLAGS) -Dcia_bus_levels=test_levels -o build/ho_board_cia1.o $(FW)/board_cia1.c
	$(CC) $(HO_FLAGS) -o $@ handover.c build/ho_board_cia1.o $(CIA)/cia_core.c $(CIA)/cia6526.c $(CIA)/cia_matrix.c

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all unit lorenz core busrules matrix drive gate usbhost keyboard restore handover clock clean
