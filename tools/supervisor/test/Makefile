# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor firmware:
# - startup_test: the start-up state machine (firmware/supervisor/startup.c)
#   against a model of the board;
# - u301_test: loading U301 in it (u301.c with Compact64Ice40);
# - drive_test: the virtual drive (iec.c, dos.c, d64.c) against a model of
#   the C64's KERNAL on the serial bus;
# - settings_test: the settings in flash (settings.c), with the power cut
#   at every point of a write;
# - controllers_test: the readiness and version checks of the controllers
#   over the I2C link (controllers.c), against a model of the three targets.
#   make                    build and run the tests
#   make V=1                also print the event log and the directory listing
#   make U301_BIN=u301.bin  load a real u301.bin in the U301 test

SV := ../../../firmware/supervisor
ICE40 := ../../../firmware/libraries/Compact64Ice40/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV) -I../../../firmware/libraries/Compact64Bus/src
HEARTBEAT := ../../../firmware/libraries/Compact64Bus/src/c64heartbeat.h
LINK := ../../../firmware/libraries/Compact64Link/src
U1401 := ../../../firmware/u1401

DRIVE := $(SV)/iec.c $(SV)/dos.c $(SV)/d64.c

all: build/startup_test build/u301_test build/drive_test build/settings_test build/controllers_test
	./build/startup_test $(if $(V),-v)
	./build/u301_test $(if $(V),-v) $(U301_BIN)
	./build/drive_test $(if $(V),-v)
	./build/settings_test
	./build/controllers_test

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h $(HEARTBEAT) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

# Loading U301 (#257): u301.c and the real loader against an iCE40 model,
# with the Pico SDK stand-ins of tools/ice40/test.
build/u301_test: u301_test.c ice40_sim.c ice40_sim.h $(SV)/u301.c $(SV)/u301.h $(SV)/startup.c $(ICE40)/ice40_load.c | build
	$(CC) $(CPPFLAGS) -I../../ice40/test/stubs -I$(ICE40) $(CFLAGS) -o $@ u301_test.c ice40_sim.c $(SV)/u301.c \
		$(SV)/startup.c $(ICE40)/ice40_load.c

build/settings_test: settings_test.c $(SV)/settings.c $(SV)/settings.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ settings_test.c $(SV)/settings.c

build/controllers_test: controllers_test.c $(SV)/controllers.c $(SV)/controllers.h $(U1401)/clear.c $(U1401)/clear.h $(wildcard $(LINK)/*.h) | build
	$(CC) $(CPPFLAGS) -I$(LINK) $(CFLAGS) -o $@ controllers_test.c $(SV)/controllers.c $(U1401)/clear.c

build/drive_test: drive_test.c $(DRIVE) $(DRIVE:.c=.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_test.c $(DRIVE)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
