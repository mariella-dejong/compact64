# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of U1401's side of the direct RAM load (#97,
# firmware/libraries/Compact64Load) against the supervisor's client and run
# flow (firmware/supervisor/u1401_load.c, launch.c) over a fake I2C link.
#   make        build and run the test

LD := ../../../firmware/libraries/Compact64Load/src
SV := ../../../firmware/supervisor
SD := ../../../firmware/libraries/Compact64Sd/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11
CPPFLAGS += -I$(LD) -I$(SV) -I$(SD)

SDSRC := $(SD)/c64img.c $(SD)/c64media.c $(SD)/c64sd_lock.c $(SD)/c64sd_disk.c $(SD)/c64sd_card.c \
         $(SD)/fatfs/ff.c $(SD)/fatfs/ffunicode.c
SRC := test_load.c $(LD)/c64load.c $(LD)/c64load_bench.c $(SV)/u1401_load.c $(SV)/launch.c $(SDSRC)

all: build/test_load
	./build/test_load

build/test_load: $(SRC) $(LD)/c64load.h $(LD)/c64load_bench.h $(SV)/u1401_load.h $(SV)/launch.h | build
	$(CC) $(CPPFLAGS) $(CFLAGS) -pthread -o $@ $(SRC)

build:
	mkdir -p build

clean:
	rm -rf build

.PHONY: all clean
