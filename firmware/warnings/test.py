#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Host test of check.py, with the committed baseline of cia1-usbhost."""

import subprocess
import sys
import tempfile
import unittest
from pathlib import Path

HERE = Path(__file__).resolve().parent
sys.path.insert(0, str(HERE))
import check  # noqa: E402

CORE = "/home/agent/.arduino15/packages/rp2040/hardware/rp2040/6.3.2/"
OURS = "/agent/_work/1/s/firmware/"
TUSB = CORE + "libraries/Adafruit_TinyUSB_Arduino/src/"


def log_of(baseline):
    """A build log that has exactly the warnings of the baseline."""
    lines = ["Compiling sketch..."]
    for k, n in baseline.items():
        place, flag = k.rsplit(" ", 1)
        lines += [f"{place.replace('core/', CORE, 1)}: warning: something {flag}", "  12 | code"] * n
    return lines


class Check(unittest.TestCase):
    def run_check(self, sketch, lines, *args):
        with tempfile.NamedTemporaryFile("w", suffix=".log") as f:
            f.write("\n".join(lines) + "\n")
            f.flush()
            return subprocess.run([sys.executable, "-B", str(HERE / "check.py"), sketch, f.name, *args],
                                  capture_output=True, text=True)

    def setUp(self):
        self.base = check.read_baseline(HERE / "cia1-usbhost.txt")
        self.assertEqual(sum(self.base.values()), 17)
        self.log = log_of(self.base)

    def test_same(self):
        self.assertEqual(self.run_check("cia1-usbhost", self.log).returncode, 0)

    def test_order_does_not_matter(self):
        self.assertEqual(self.run_check("cia1-usbhost", self.log[::-1]).returncode, 0)

    def test_macro_of_the_library_used_by_us(self):
        # GCC names the macro's place; our file is only in the note.
        new = [f"{TUSB}common/tusb_common.h:39:46: warning: comparison of integer expressions of different "
               "signedness: 'int' and 'unsigned int' [-Wsign-compare]",
               f"{OURS}cia/usb_host.cpp:99:9: note: in expansion of macro 'TU_MIN'"]
        r = self.run_check("cia1-usbhost", self.log + new)
        self.assertEqual(r.returncode, 1)
        self.assertIn("tusb_common.h:39:46 [-Wsign-compare]: 1 warnings, expected 0", r.stderr)

    def test_library_included_once_more(self):
        again = [x for x in self.log if "class/cdc/cdc_host.h:154:" in x][:1]
        self.assertEqual(len(again), 1)
        self.assertEqual(self.run_check("cia1-usbhost", self.log + again).returncode, 1)

    def test_another_flag_at_a_known_place(self):
        log = [x.replace("[-Wcpp]", "[-Wunused]") for x in self.log]
        self.assertEqual(self.run_check("cia1-usbhost", log).returncode, 1)

    def test_warning_gone(self):
        i = next(i for i, x in enumerate(self.log) if "warning:" in x)
        self.assertEqual(self.run_check("cia1-usbhost", self.log[:i] + self.log[i + 1:]).returncode, 1)

    def test_our_own_file(self):
        new = [f"{OURS}cia/usb_host.cpp:70:5: warning: unused variable 'x' [-Wunused-variable]"]
        r = self.run_check("cia1-usbhost", self.log + new)
        self.assertEqual(r.returncode, 1)
        self.assertIn("firmware/cia/usb_host.cpp:70:5 [-Wunused-variable]", r.stderr)

    def test_other_sketches_have_none(self):
        self.assertEqual(self.run_check("cia1", ["Compiling sketch..."]).returncode, 0)
        self.assertEqual(self.run_check("cia1", self.log).returncode, 1)

    def test_warnings_without_a_place_or_flag(self):
        for line in ("/tools/ld: warning: x.elf has a LOAD segment with RWX permissions",
                     "cc1plus: warning: unrecognized command line option '-Wno-x'", "warning: something",
                     f"{OURS}u1401/bus.c:3: warning: no newline at end of file"):
            self.assertEqual(self.run_check("cia1", [line]).returncode, 1, line)

    def test_notes_and_source_lines_do_not_count(self):
        self.assertEqual(self.run_check("cia1", ["x.c:1:2: note: in expansion of macro 'M'",
                                                 '  292 | #warning "No output"']).returncode, 0)

    def test_update(self):
        with tempfile.TemporaryDirectory() as d:
            self.assertEqual(self.run_check("cia1-usbhost", self.log, "--update", "--dir", d).returncode, 0)
            self.assertEqual((Path(d) / "cia1-usbhost.txt").read_text(), (HERE / "cia1-usbhost.txt").read_text())
            self.assertEqual(self.run_check("cia1-usbhost", self.log, "--dir", d).returncode, 0)


if __name__ == "__main__":
    unittest.main()
