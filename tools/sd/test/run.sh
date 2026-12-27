#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Runs the host tests of the SD card library (#96); needs gcc (or CC) and make.
set -euo pipefail
make -C "$(dirname "$0")" -j3 --no-print-directory test
