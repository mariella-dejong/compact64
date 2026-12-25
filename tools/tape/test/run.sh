#!/usr/bin/env bash
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
#
# Runs the host tests of the virtual Datasette (#101); needs gcc (or CC) and make.
set -euo pipefail
make -C "$(dirname "$0")" --no-print-directory test
