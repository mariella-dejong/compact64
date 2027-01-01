# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Host test of the emulated 1541's disk (#408, gcr1541.c).
#   make -f gcr.mk        build and run the test

DRV := ../../../firmware/libraries/Compact64Drive/src
CFLAGS ?= -O2 -g -Wall -Wextra -Werror -std=c11 -fsanitize=address,undefined -fno-sanitize-recover=all

all: build/gcr_test
	./build/gcr_test

build/gcr_test: gcr_test.c $(DRV)/gcr1541.c $(DRV)/gcr1541.h
	mkdir -p build
	$(CC) -I$(DRV) $(CFLAGS) -o $@ gcr_test.c $(DRV)/gcr1541.c

clean:
	rm -rf build

.PHONY: all clean
