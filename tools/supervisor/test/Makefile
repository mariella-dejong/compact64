# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor firmware:
# - startup_test: the start-up state machine (firmware/supervisor/startup.c)
#   against a model of the board;
# - drive_test: the virtual drive (iec.c, dos.c, d64.c) against a model of
#   the C64's KERNAL on the serial bus;
# - settings_test: the settings in flash (settings.c), with the power cut
#   at every point of a write;
# Host tests of the supervisor's start-up state machine
# (firmware/supervisor/startup.c) against a model of the board, of the
# launcher's supervisor side (launch.c, launch_card.c, u1401_load.c, #97), and of the
# virtual Datasette (tape.c, #100) on the PIO model of tools/tape/test.
# - controllers_test: the readiness and version checks of the controllers
#   over the I2C link (controllers.c), against a model of the three targets.
#   make        build and run the tests
#   make V=1    also print the event log and the directory listing
# Host tests of the supervisor's start-up state machine
# (firmware/supervisor/startup.c) against a model of the board, and of
# loading U301 in it (u301.c with Compact64Ice40).
#   make                    build and run the tests
#   make V=1                also print the state machine's event log
#   make U301_BIN=u301.bin  load a real u301.bin in the U301 test

SV := ../../../firmware/supervisor
ICE40 := ../../../firmware/libraries/Compact64Ice40/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV) -I../../../firmware/libraries/Compact64Bus/src
HEARTBEAT := ../../../firmware/libraries/Compact64Bus/src/c64heartbeat.h
LINK := ../../../firmware/libraries/Compact64Link/src

DRIVE := $(SV)/iec.c $(SV)/dos.c $(SV)/d64.c
SD := ../../../firmware/libraries/Compact64Sd/src
TAPE := ../../../firmware/libraries/Compact64Tape/src
SDSRC := $(SD)/c64img.c $(SD)/c64media.c $(SD)/c64sd_lock.c $(SD)/c64sd_disk.c $(SD)/c64sd_card.c \
         $(SD)/c64sd_detect.c \
         $(SD)/fatfs/ff.c $(SD)/fatfs/ffunicode.c

all: build/startup_test build/drive_test build/settings_test build/controllers_test build/u301_test build/launch_test build/tape_test
	./build/startup_test $(if $(V),-v)
	./build/drive_test $(if $(V),-v)
	./build/settings_test
	./build/controllers_test
	./build/u301_test $(if $(V),-v) $(U301_BIN)
	./build/launch_test $(if $(V),-v)
	./build/tape_test $(if $(V),-v)

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h $(HEARTBEAT) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

build/settings_test: settings_test.c $(SV)/settings.c $(SV)/settings.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ settings_test.c $(SV)/settings.c

build/controllers_test: controllers_test.c $(SV)/controllers.c $(SV)/controllers.h $(wildcard $(LINK)/*.h) | build
	$(CC) $(CPPFLAGS) -I$(LINK) $(CFLAGS) -o $@ controllers_test.c $(SV)/controllers.c

build/drive_test: drive_test.c $(DRIVE) $(DRIVE:.c=.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_test.c $(DRIVE)
# Loading U301 (#257): u301.c and the real loader against an iCE40 model,
# with the Pico SDK stand-ins of tools/ice40/test.
build/u301_test: u301_test.c ice40_sim.c ice40_sim.h $(SV)/u301.c $(SV)/u301.h $(SV)/startup.c $(ICE40)/ice40_load.c | build
	$(CC) $(CPPFLAGS) -I../../ice40/test/stubs -I$(ICE40) $(CFLAGS) -o $@ u301_test.c ice40_sim.c $(SV)/u301.c \
		$(SV)/startup.c $(ICE40)/ice40_load.c

# The launcher's supervisor side (#97): launch.c and u1401_load.c against a
# model of U1401 and a FAT RAM disk (Compact64Sd, images from tools/sd/test).
# With the virtual Datasette (tape.c) on a port without timing: the .tap
# entries of the launcher (#100).
build/launch_test: launch_test.c $(SV)/launch.c $(SV)/launch.h $(SV)/launch_card.c $(SV)/launch_card.h \
		../../sd/test/card_model.h $(SV)/u1401_load.c $(SV)/u1401_load.h \
		$(SV)/tape.c $(SV)/tape.h $(TAPE)/c64tape.c $(TAPE)/c64tape.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I$(TAPE) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -pthread -o $@ launch_test.c \
		$(SV)/launch.c $(SV)/launch_card.c $(SV)/u1401_load.c $(SV)/tape.c $(TAPE)/c64tape.c $(SDSRC)

# The virtual Datasette (#100): tape.c and Compact64Tape on the PIO model
# and the KERNAL loader model of tools/tape/test, .tap files on a FAT RAM disk.
build/tape_test: tape_test.c $(SV)/tape.c $(SV)/tape.h $(wildcard $(TAPE)/*.c $(TAPE)/*.h) \
		../../tape/test/pio_sim.h ../../tape/test/kernal.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I$(TAPE) -I../../sd/test -I../../tape/test -DC64SD_MKFS=1 $(CFLAGS) -pthread \
		-o $@ tape_test.c $(SV)/tape.c $(TAPE)/c64tape.c $(SDSRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
