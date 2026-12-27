# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor firmware:
# - startup_test: the start-up state machine (firmware/supervisor/startup.c)
#   against a model of the board;
# - drive_test: the virtual drive (iec.c, dos.c, d64.c) against a model of
#   the C64's KERNAL on the serial bus;
# - launch_test: the launcher's supervisor side (launch.c, launch_card.c,
#   u1401_load.c, #97) against a model of U1401 and a FAT RAM disk;
# - tape_test: the virtual Datasette (tape.c, #100) on the PIO model of
#   tools/tape/test.
#
#   make        build and run the tests
#   make V=1    also print the event log and the directory listing

SV := ../../../firmware/supervisor
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV)

SD := ../../../firmware/libraries/Compact64Sd/src
TAPE := ../../../firmware/libraries/Compact64Tape/src
SDSRC := $(SD)/c64img.c $(SD)/c64media.c $(SD)/c64sd_lock.c $(SD)/c64sd_disk.c $(SD)/c64sd_card.c \
         $(SD)/c64sd_detect.c \
         $(SD)/fatfs/ff.c $(SD)/fatfs/ffunicode.c

DRIVE := $(SV)/iec.c $(SV)/dos.c $(SV)/d64.c

all: build/startup_test build/drive_test build/launch_test build/tape_test
	./build/startup_test $(if $(V),-v)
	./build/drive_test $(if $(V),-v)
	./build/launch_test $(if $(V),-v)
	./build/tape_test $(if $(V),-v)

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

build/drive_test: drive_test.c $(DRIVE) $(DRIVE:.c=.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_test.c $(DRIVE)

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
