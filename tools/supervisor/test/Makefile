# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host tests of the supervisor firmware:
# - startup_test: the start-up state machine (firmware/supervisor/startup.c)
#   against a model of the board;
# - drive_test: the virtual drive (iec.c, dos.c, d64.c) against a model of
#   the C64's KERNAL on the serial bus;
# - drive_sd_test: the same drive and C64 with .d64 images from the SD card
#   (drive_card.c, launch_card.c, Compact64Sd), on a model of the card.
#   make        build and run the tests
#   make V=1    also print the event log and the directory listing

SV := ../../../firmware/supervisor
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(SV)

DRIVE := $(SV)/iec.c $(SV)/dos.c $(SV)/d64.c
SD := ../../../firmware/libraries/Compact64Sd/src
SDSRC := $(SD)/c64img.c $(SD)/c64media.c $(SD)/c64sd_lock.c $(SD)/c64sd_disk.c $(SD)/c64sd_card.c \
         $(SD)/c64sd_detect.c \
         $(SD)/fatfs/ff.c $(SD)/fatfs/ffunicode.c

all: build/startup_test build/drive_test build/drive_sd_test
	./build/startup_test $(if $(V),-v)
	./build/drive_test $(if $(V),-v)
	./build/drive_sd_test

build/startup_test: startup_test.c $(SV)/startup.c $(SV)/startup.h $(SV)/sv_hw.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ startup_test.c $(SV)/startup.c

build/drive_test: drive_test.c $(DRIVE) $(DRIVE:.c=.h) | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -o $@ drive_test.c $(DRIVE)

# drive_test.c is included for its model of the C64; not all of it is used.
build/drive_sd_test: drive_sd_test.c drive_test.c $(DRIVE) $(DRIVE:.c=.h) $(SV)/drive_card.c $(SV)/drive_card.h \
		$(SV)/launch_card.c $(SV)/launch_card.h ../../sd/test/card_model.h $(SDSRC) | build
	$(CC) $(CPPFLAGS) -I$(SD) -I../../sd/test -DC64SD_MKFS=1 $(CFLAGS) -Wno-unused-function -pthread \
		-o $@ drive_sd_test.c $(DRIVE) $(SV)/drive_card.c $(SV)/launch_card.c $(SDSRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
