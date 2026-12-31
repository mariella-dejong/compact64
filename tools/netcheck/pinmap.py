#!/usr/bin/env python3
# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Compare the pin maps of the firmware and of the FPGA, and the pin tables
of the main board README, with the schematic, net by net (#226).

  - U1401: firmware/libraries/Compact64Bus/src/c64bus_pins.h
  - U1501, U1601: firmware/libraries/Compact64Cia/src/c64cia_pins.h and the
    heartbeat pins in firmware/cia/board_cia1.c and board_cia2.c
  - U1301: firmware/supervisor/pins.h, and the pins that the libraries for
    the SD card, the USB drive, the link, the Datasette and U301 define
  - U301: hardware/main-board/cpld/ice40/u301.pcf
  - README: the "Pins" tables of the supervisor, the RAM and ROM
    controller, the CIA controllers and the PLA replacement

A pin matches when the expected net is on the pin, or one step away
through a series resistor, a ferrite bead or a buffer channel (U1402,
U1602, U303 to U306). Exits with status 1 on a mismatch.
"""

import argparse
import os
import re
import sys
import tempfile

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
from netlist import REPO, export, load, short  # noqa: E402

FW = os.path.join(REPO, "firmware")
BUS_H = os.path.join(FW, "libraries", "Compact64Bus", "src", "c64bus_pins.h")
CIA_H = os.path.join(FW, "libraries", "Compact64Cia", "src", "c64cia_pins.h")
CIA1_C = os.path.join(FW, "cia", "board_cia1.c")
CIA2_C = os.path.join(FW, "cia", "board_cia2.c")
SUPERVISOR_H = [os.path.join(FW, *f.split("/")) for f in (
    "supervisor/pins.h",
    "libraries/Compact64Sd/src/c64sd_rp2350.h",
    "libraries/Compact64SdUsb/src/c64msc_usb.h",
    "libraries/Compact64Link/src/c64link.h",
    "libraries/Compact64Tape/src/c64tape_rp2350.h",
    "libraries/Compact64Ice40/src/ice40_load.h",
)]
PCF = os.path.join(REPO, "hardware", "main-board", "cpld", "ice40", "u301.pcf")
README = os.path.join(REPO, "hardware", "main-board", "README.md")

# Buffer channels: (part value or ref) -> [(input pin, output pin)].
BUFFERS = {
    "74LVC2G17": [("1", "6"), ("3", "4")],
    "SN74LVC06ADR": [("1", "2"), ("3", "4"), ("5", "6"), ("9", "8"), ("11", "10"), ("13", "12")],
    "74LVC244A": [("2", "18"), ("4", "16"), ("6", "14"), ("8", "12"),
                  ("11", "9"), ("13", "7"), ("15", "5"), ("17", "3")],
}

# Expected nets. A string is a net name as on the schematic (without the
# sheet path); "NC" means not connected; "LED" a heartbeat LED through a
# resistor; ("pin", ref, pin) the net of another pin.
U1401_MAP = [
    ("C64_GPIO_D0", [f"D{i}" for i in range(8)]),
    ("C64_GPIO_A0", [f"A{i}" for i in range(16)]),
    ("C64_GPIO_CASRAM", ["~{CASRAM}"]),
    ("C64_GPIO_BASIC", ["~{BASIC}"]),
    ("C64_GPIO_KERNAL", ["~{KERNAL}"]),
    ("C64_GPIO_CHAROM", ["~{CHAROM}"]),
    ("C64_GPIO_COLORAM", ["~{COLORAM}"]),
    ("C64_GPIO_RW", ["R\\~{W}"]),
    ("C64_GPIO_VA4", ["VA4"]),
    ("C64_GPIO_VA5", ["VA5"]),
    ("C64_GPIO_GRW", ["GR/~{W}"]),
    ("C64_GPIO_VA14N", ["~{VA14}"]),
    ("C64_GPIO_VA15N", ["~{VA15}"]),
    ("C64_GPIO_AEC", ["AEC"]),
    ("C64_GPIO_COLORD0", [f"COLORD{i}" for i in range(4)]),
    ("C64_GPIO_SDA", ["SDA"]),
    ("C64_GPIO_SCL", ["SCL"]),
    ("C64_GPIO_EE_SDA", ["EEPROM_SDA"]),
    ("C64_GPIO_EE_SCL", ["EEPROM_SCL"]),
    ("C64_GPIO_TRIG", ["NC"]),
    ("C64_GPIO_HEARTBEAT", ["LED"]),
    ("C64_GPIO_PHI2", ["PHI2"]),
    ("C64_GPIO_CAS", ["~{CAS}"]),
]

CIA_SHARED = [
    ("CIA_GPIO_D0", [f"D{i}" for i in range(8)]),
    ("CIA_GPIO_A0", [f"A{i}" for i in range(4)]),
    ("CIA_GPIO_RESET", ["~{RESET}"]),
    ("CIA_GPIO_PHI2", ["PHI2"]),
    ("CIA_GPIO_RW", ["R\\~{W}"]),
    ("CIA_GPIO_SDA", ["SDA"]),
    ("CIA_GPIO_SCL", ["SCL"]),
    ("CIA_GPIO_TOD_BENCH", ["NC"]),  # bench only (#182)
]
U1501_MAP = CIA_SHARED + [
    ("CIA_GPIO_CNT", ["CNT"]),
    ("CIA_GPIO_SP", ["SP"]),
    ("CIA_GPIO_IRQ", ["~{IRQ}"]),
    ("CIA_GPIO_FLAG", ["CASS_RD"]),
    ("CIA_GPIO_CS", [("pin", "U301", "85")]),  # ~CIA1 from U301
    ("CIA1_GPIO_NMI", ["~{NMI}"]),
    ("CIA1_GPIO_PA6", ["CIA1_PA6"]),
    ("CIA1_GPIO_PA7", ["CIA1_PA7"]),
    ("CIA1_GPIO_LP", ["~{LP}"]),
    ("CIA1_GPIO_USB_EN", ["USB_EN"]),
    ("CIA1_GPIO_USB_FLT", ["USB_FLT"]),
    # Control port 2 on port A, control port 1 on port B: bit n is JOYxn,
    # bit 4 the fire button (DE-9 pins 1 to 4 and 6).
    ("cia1_pa_gpio", ["JOYB0", "JOYB1", "JOYB2", "JOYB3", "JOYBTNB"]),
    ("cia1_pb_gpio", ["JOYA0", "JOYA1", "JOYA2", "JOYA3", "JOYBTNA"]),
    ("board_heartbeat_gpio@cia1", ["LED"]),
]
U1601_MAP = CIA_SHARED + [
    ("CIA_GPIO_CNT", ["CNT"]),
    ("CIA_GPIO_SP", ["SP"]),
    ("CIA_GPIO_IRQ", ["~{NMI}"]),
    ("CIA_GPIO_FLAG", ["~{FLAG}"]),
    ("CIA_GPIO_CS", [("pin", "U301", "83")]),  # ~CIA2 from U301
    ("CIA2_GPIO_PC", ["~{PC}"]),
    ("CIA2_GPIO_PA2", ["PA2"]),
    ("CIA2_GPIO_VA14N", ["~{VA14}"]),
    ("CIA2_GPIO_VA15N", ["~{VA15}"]),
    ("CIA2_GPIO_PB0", [f"PB{i}" for i in range(8)]),
    ("CIA2_GPIO_DATA_IN", ["DATA"]),
    ("CIA2_GPIO_DATA_OUT", ["DATA"]),  # through U1602, which pulls DATA low
    ("CIA2_GPIO_CLK_IN", ["CLK"]),
    ("CIA2_GPIO_CLK_OUT", ["CLK"]),
    ("CIA2_GPIO_ATN_OUT", ["ATN"]),
    ("board_heartbeat_gpio@cia2", ["LED"]),
]
# The supervisor. Lines with a name of their own at a connector or another chip
# are given by that pin, so that a swapped label on the way is found too.
U1301_MAP = [
    ("SV_PIN_POWER_ON", ["PREFLIGHT_OK"]),
    ("SV_PIN_PGOOD", ["PGOOD_PROBE"]),
    ("SV_PIN_CAN5V", ["CAN5V_PROBE"]),
    ("SV_PIN_9V", ["9V_PROBE"]),
    ("SV_PIN_PHI0", ["PHI0_PROBE"]),
    ("SV_PIN_PHI2", ["PHI2_PROBE"]),
    ("SV_PIN_SER_ATN", ["ATN"]),
    ("SV_PIN_SER_CLK", ["CLK"]),
    ("SV_PIN_SER_DATA", ["DATA"]),
    ("SV_PIN_SER_CLK_IN", ["CLK"]),    # through U1602, which pulls CLK low
    ("SV_PIN_SER_DATA_IN", ["DATA"]),  # through U1602, which pulls DATA low
    ("SV_PIN_PLA_ENABLE", ["PLA_ENABLE"]),
    ("SV_PIN_RESET_REQ", ["RESET_REQ"]),
    ("SV_PIN_RUN_CIA1", [("pin", "U1501", "35")]),
    ("SV_PIN_RUN_U1401", [("pin", "U1401", "35")]),
    ("SV_PIN_RUN_CIA2", [("pin", "U1601", "35")]),
    ("SV_PIN_SWCLK_U1401", [("pin", "U1401", "33")]),
    ("SV_PIN_SWDIO_U1401", [("pin", "U1401", "34")]),
    ("SV_PIN_SWCLK_CIA1", [("pin", "U1501", "33")]),
    ("SV_PIN_SWDIO_CIA1", [("pin", "U1501", "34")]),
    ("SV_PIN_SWCLK_CIA2", [("pin", "U1601", "33")]),
    ("SV_PIN_SWDIO_CIA2", [("pin", "U1601", "34")]),
    ("SV_PIN_PLA_RESET", [("pin", "U301", "44")]),
    ("SV_PIN_PLA_CDONE", [("pin", "U301", "43")]),
    ("SV_PIN_LED_RDY", ["RDY_LED"]),
    ("SV_PIN_LED_ERR", ["ERR_LED"]),
    ("SV_PIN_LED_ACT", ["ACT_LED"]),
    ("SV_PIN_CASS_RD", ["CASS_RD"]),
    ("SV_PIN_CASS_SENSE", ["CASS_SENSE"]),
    ("SV_PIN_CASS_MOTOR", ["CASS_MOTOR"]),
    ("SV_PIN_CASS_WRT", ["CASS_WRT"]),
    ("SV_PIN_HEARTBEAT", ["LED"]),
    ("C64SD_GPIO_DET", [("pin", "J1302", "9")]),
    ("C64SD_GPIO_SCK", [("pin", "J1302", "5")]),
    ("C64SD_GPIO_CMD", [("pin", "J1302", "3")]),
    ("C64SD_GPIO_DAT0", [("pin", "J1302", "7")]),
    ("C64SD_GPIO_DAT1", [("pin", "J1302", "8")]),
    ("C64SD_GPIO_DAT2", [("pin", "J1302", "1")]),
    ("C64SD_GPIO_DAT3", [("pin", "J1302", "2")]),
    ("C64MSC_USB_VBUS_PIN", ["VBUS_DET"]),
    ("LINK_GPIO_SDA", ["SDA"]),
    ("LINK_GPIO_SCL", ["SCL"]),
    ("C64TAPE_PIN_RD", ["CASS_RD"]),
    ("C64TAPE_PIN_SENSE", ["CASS_SENSE"]),
    ("C64TAPE_PIN_MOTOR", ["CASS_MOTOR"]),
    ("C64TAPE_PIN_WRT", ["CASS_WRT"]),
    # The iCE40's SPI_SO, SPI_SI, SPI_SCK and SPI_SS_B in slave mode.
    ("ICE40_U301_GPIO_SDO", [("pin", "U301", "45")]),
    ("ICE40_U301_GPIO_SDI", [("pin", "U301", "46")]),
    ("ICE40_U301_GPIO_SCK", [("pin", "U301", "48")]),
    ("ICE40_U301_GPIO_SS", [("pin", "U301", "49")]),
    ("ICE40_U301_GPIO_CRESET", [("pin", "U301", "44")]),
    ("ICE40_U301_GPIO_CDONE", [("pin", "U301", "43")]),
    ("ICE40_U301_GPIO_ENABLE", ["PLA_ENABLE"]),
]
# For CIA_GPIO_CNT and the like, the CIA 1 and CIA 2 sheets both have a net
# called CNT; the sheet is checked too.
SHEET = {"U1501": "/CIA1, Keyboard and Joysticks/", "U1601": "/CIA2, Serial Port and User Port/"}
SHEET_NETS = {"CNT", "SP"}

U301_MAP = {
    "n_exrom": "~{EXROM}", "n_game": "~{GAME}", "n_hiram": "~{HIRAM}", "n_loram": "~{LORAM}",
    "n_charen": "~{CHAREN}", "r_w": "R\\~{W}", "ba": "BA", "n_cas": "~{CAS}",
    "a8": "A8", "a9": "A9", "a10": "A10", "a11": "A11", "a12": "A12", "a13": "A13", "a14": "A14",
    "a15": "A15", "va4": "VA4", "va5": "VA5", "n_va14": "~{VA14}", "aec": "AEC", "n_dma": "~{DMA}",
    "pla_enable": "PLA_ENABLE", "aec_n_oe": "AEC_~{OE}", "n_aec": "~{AEC}", "n_coloram": "~{COLORAM}",
    "gr_w": "GR/~{W}", "n_charom": "~{CHAROM}", "n_kernal": "~{KERNAL}", "n_basic": "~{BASIC}",
    "n_casram": "~{CASRAM}", "n_cia2": ("pin", "U1601", "27"), "n_cia1": ("pin", "U1501", "27"),
    "heartbeat": "LED", "n_vic": ("pin", "U504", "10"), "n_roml": "~{ROML}", "n_romh": "~{ROMH}",
    "n_io1": "~{I/O1}", "n_io2": "~{I/O2}", "n_sid": ("pin", "U1701", "8"), "caec": ("pin", "U201", "5"),
    "rdy": ("pin", "U201", "2"), "n_buf_oe": ("pin", "U305", "1"),
}
U301_GLOBAL = {"n_cas", "pla_enable"}  # must be on GBIN pins
U301_CONFIG = {"43", "44", "45", "46", "48", "49"}  # CDONE, CRESET_B, SPI
U301_TIED = {"15", "16", "18"}  # U306 outputs whose inputs are on GND


class Map:
    def __init__(self, nl):
        self.nl = nl
        self.out = {}  # buffer output net -> [(input net, ref)]
        self.inp = {}  # buffer input net -> [(output net, ref)]
        for ref, p in nl.parts.items():
            pairs = BUFFERS.get(p.value)
            if not pairs:
                continue
            for i, o in pairs:
                a, y = p.pins[i].net, p.pins[o].net
                self.out.setdefault(y, []).append((a, ref))
                self.inp.setdefault(a, []).append((y, ref))

    def gpio_pin(self, ref, gpio):
        for nd in self.nl.parts[ref].pins.values():
            if nd.func.split("_")[0] == f"GPIO{gpio}":
                return nd
        return None

    def near(self, net):
        """{net: how} for the net and its neighbours one step away."""
        res = {net: "direct"}
        for nd in self.nl.nets.get(net, []):
            p = self.nl.parts.get(nd.ref)
            if p and (nd.ref[0] == "R" and not nd.ref.startswith("RV") or nd.ref[:2] == "FB") \
                    and len(p.pins) == 2:
                for x in p.pins.values():
                    if x.net != net and x.net != "GND":
                        res.setdefault(x.net, f"through {nd.ref} ({p.value})")
        for a, ref in self.out.get(net, []):
            res.setdefault(a, f"through {ref} (buffer, from its input)")
        for y, ref in self.inp.get(net, []):
            res.setdefault(y, f"through {ref} (buffer, to its output)")
        return res

    def is_nc(self, net):
        return net.startswith("unconnected-") or len(self.nl.nets.get(net, [])) <= 1

    def is_led(self, net):
        for n, how in self.near(net).items():
            for nd in self.nl.nets.get(n, []):
                if nd.ref[0] == "D" and "LED" in self.nl.parts[nd.ref].lib:
                    return f"{how}, LED {nd.ref}"
        return None

    def check(self, net, want, ref=None):
        """(ok, how or what is there)."""
        if want == "NC":
            return self.is_nc(net), "not connected" if self.is_nc(net) else short(net)
        if want == "LED":
            how = self.is_led(net)
            return bool(how), how or short(net)
        if isinstance(want, tuple):
            target = self.nl.net_of(want[1], want[2])
            near = self.near(net)
            if target in near:
                return True, f"{short(target)} ({near[target]}), as {want[1]}.{want[2]}"
            return False, f"{short(net)}, but {want[1]}.{want[2]} is on {short(target)}"
        near = self.near(net)
        for n, how in near.items():
            if short(n) == want and (want not in SHEET_NETS or ref not in SHEET or n.startswith(SHEET[ref])):
                return True, f"{want} ({how})"
        return False, ", ".join(short(n) + ("" if how == "direct" else f" ({how})")
                                for n, how in near.items() if not n.startswith("+"))


def defines(path):
    s = open(path).read()
    d = {m.group(1): int(m.group(2)) for m in re.finditer(r"#define\s+(\w+)\s+(\d+)u?\b", s)}
    for m in re.finditer(r"(\w+)\[\d*\]\s*=\s*\{([\d,\s]+)\}", s):
        d[m.group(1)] = [int(x) for x in m.group(2).split(",")]
    m = re.search(r"board_heartbeat_gpio\s*=\s*(\d+)", s)
    if m:
        d["board_heartbeat_gpio"] = int(m.group(1))
    return d


def check_firmware(m, ref, table, syms, report):
    bad = 0
    for sym, wants in table:
        key = sym.split("@")[0]
        if key not in syms:
            report.append(f"  MISSING  {ref} {sym}: not defined in the firmware")
            bad += 1
            continue
        v = syms[key]
        gpios = v if isinstance(v, list) else [v + i for i in range(len(wants))]
        for gpio, want in zip(gpios, wants):
            nd = m.gpio_pin(ref, gpio)
            name = sym if len(wants) == 1 else f"{sym}[{wants.index(want)}]"
            if not nd:
                report.append(f"  MISMATCH {ref} {name} = GPIO{gpio}: no such pin")
                bad += 1
                continue
            ok, how = m.check(nd.net, want, ref)
            tag = "ok      " if ok else "MISMATCH"
            exp = want if isinstance(want, str) else f"{want[1]}.{want[2]}"
            report.append(f"  {tag} {ref} {name} = GPIO{gpio} (pin {nd.pin}): want {exp}, schematic {how}")
            bad += not ok
    return bad


def check_pcf(m, report):
    nl = m.nl
    bad = 0
    used = {}
    for line in open(PCF):
        mm = re.match(r"\s*set_io\s+(\S+)\s+(\S+)", line)
        if mm:
            used[mm.group(1)] = mm.group(2)
    for sig, pin in used.items():
        nd = nl.node("U301", pin)
        want = U301_MAP.get(sig)
        if nd is None or want is None:
            report.append(f"  MISMATCH U301 {sig} = pin {pin}: {'no such pin' if nd is None else 'not in U301_MAP'}")
            bad += 1
            continue
        ok, how = m.check(nd.net, want)
        if sig in U301_GLOBAL and "GBIN" not in nd.func:
            ok, how = False, f"{how}; pin {pin} ({nd.func}) is not a GBIN pin"
        exp = want if isinstance(want, str) else f"{want[1]}.{want[2]}"
        report.append(f"  {'ok      ' if ok else 'MISMATCH'} U301 {sig} = pin {pin} ({nd.func}): want {exp}, schematic {how}")
        bad += not ok
    for sig in sorted(set(U301_MAP) - set(used)):
        report.append(f"  MISSING  U301 {sig}: not in u301.pcf")
        bad += 1
    pins = set(used.values())
    for pin, nd in sorted(nl.parts["U301"].pins.items(), key=lambda x: int(x[0])):
        if pin in pins or nd.type in ("power_in", "power_out") or nd.net in ("GND", "+3V3") \
                or nd.net.endswith("/+1.2V") or m.is_nc(nd.net):
            continue
        if pin in U301_CONFIG:
            continue
        if pin in U301_TIED:
            ok = any(a == "GND" for a, _ in m.out.get(nd.net, []))
            report.append(f"  {'ok      ' if ok else 'MISMATCH'} U301 pin {pin} ({nd.func}): unused U306 output, "
                          f"input on {'GND' if ok else '?'}")
            bad += not ok
            continue
        report.append(f"  MISMATCH U301 pin {pin} ({nd.func}) on {short(nd.net)}: connected, not in u301.pcf")
        bad += 1
    return bad


# README pin tables --------------------------------------------------------
README_TABLES = [  # (section heading, ref)
    ("## Supervisor microcontroller", "U1301"),
    ("## RAM and ROM replacement", "U1401"),
    ("## CIA 1, keyboard and joysticks", "U1501"),
    ("## CIA 2, serial port and user port", "U1601"),
]


def rng(text, prefix):
    """'GPIO0 to GPIO7' / 'GPIO33, GPIO34' -> [0..7] / [33, 34]."""
    out = []
    for part in re.split(r",\s*", text):
        mm = re.match(rf"{prefix}(\d+)(?:\s+to\s+{prefix}(\d+))?$", part.strip())
        if not mm:
            return None
        a, b = int(mm.group(1)), int(mm.group(2) or mm.group(1))
        out += list(range(a, b + 1))
    return out


def pins_rng(text):
    out = []
    for part in re.split(r",\s*", text):
        mm = re.match(r"(\d+)(?:\s+to\s+(\d+))?$", part.strip())
        if not mm:
            return None
        a, b = int(mm.group(1)), int(mm.group(2) or mm.group(1))
        out += list(range(a, b + 1))
    return out


def net_names(cell):
    """Expected nets of a cell: `D0` to `D7` -> [D0..D7]; else the backticked names."""
    mm = re.match(r"\s*`([^`]*?)(\d+)`\s+to\s+`\1(\d+)`", cell)
    if mm:
        return [[f"{mm.group(1)}{i}"] for i in range(int(mm.group(2)), int(mm.group(3)) + 1)]
    names = re.findall(r"`([^`]+)`", cell)
    return [names] if names else None


# Names the README uses for a net that has another name on the schematic.
README_ALIASES = {
    "~CIA1": ("pin", "U1501", "27"),  # sheet pin ~SELECT
    "~CIA2": ("pin", "U1601", "27"),
    "~SID": ("pin", "U1701", "8"),  # ~SID_ENABLE on the SID sheet
    "~OE": ("pin", "U305", "1"),  # U305 ~OE
}


def readme_name(n):
    """README spelling -> schematic spelling: `~CS` -> ~{CS}, `R/~W` -> R\\~{W}."""
    if n in README_ALIASES:
        return README_ALIASES[n]
    if n == "R/~W":
        return "R\\~{W}"
    n = re.sub(r"~\{?([A-Za-z0-9/]+)\}?", r"~{\1}", n)
    return n


SHEET_OF = {"U1401": "/RAM and ROM replacement/", "U1501": "/CIA1, Keyboard and Joysticks/",
            "U1601": "/CIA2, Serial Port and User Port/"}


def readme_sup(m, ref, gpio, want, report):
    nd = m.gpio_pin("U1301", gpio)
    if nd and nd.net == want:
        report.append(f"  ok       README {ref} section: supervisor GPIO{gpio} on {want}")
        return 0
    real = [x for x in m.nl.nets.get(want, []) if x.ref == "U1301"]
    report.append(f"  MISMATCH README {ref} section: supervisor GPIO{gpio} is on {short(nd.net) if nd else '?'}; "
                  f"{want} is on " + ", ".join(f"U1301 {x.func}" for x in real))
    return 1


def check_readme(m, report):
    text = open(README).read().split("\n")
    bad = 0
    for head, ref in README_TABLES:
        i = text.index(head)
        while not text[i].startswith("### Pins"):
            i += 1
        i += 1
        while not text[i].startswith("| GPIO"):
            i += 1
        rows = []
        while i < len(text) and text[i].startswith("|"):
            rows.append([c.strip() for c in text[i].strip("|").split("|")])
            i += 1
        for row in rows[2:]:
            gp = rng(row[0], "GPIO")
            pins = pins_rng(row[1])
            if gp is None or pins is None:
                continue
            names = net_names(row[2])
            for k, gpio in enumerate(gp):
                nd = m.gpio_pin(ref, gpio)
                if nd is None:
                    report.append(f"  MISMATCH README {ref} GPIO{gpio}: no such pin")
                    bad += 1
                    continue
                if k < len(pins) and str(pins[k]) != nd.pin:
                    report.append(f"  MISMATCH README {ref} GPIO{gpio}: README pin {pins[k]}, schematic pin {nd.pin}")
                    bad += 1
                if not names:
                    refs = re.findall(r"\b([RDQU]\d{3,4})\b", row[2])
                    near = m.near(nd.net)
                    on = {x.ref for n in near for x in m.nl.nets.get(n, [])}
                    miss = [r for r in refs if r not in on]
                    if miss:
                        report.append(f"  MISMATCH README {ref} GPIO{gpio}: {row[2]!r}, but {', '.join(miss)} "
                                      f"not on {short(nd.net)} or next to it")
                        bad += 1
                    continue
                want = names[k] if len(names) == len(gp) else names[0]
                if ref == "U1301" and want[0] in ("RUN", "SWCLK", "SWDAT"):
                    unit = next((u for key, u in (("RAM and ROM", "U1401"), ("CIA 1", "U1501"), ("CIA 2", "U1601"))
                                 if key in row[-1]), None)
                    if unit and nd.net != SHEET_OF[unit] + want[0]:
                        report.append(f"  MISMATCH README U1301 GPIO{gpio}: README {want[0]} of {unit}, "
                                      f"schematic {nd.net}")
                        bad += 1
                        continue
                hits = [m.check(nd.net, readme_name(w), ref) for w in want]
                if not any(ok for ok, _ in hits):
                    report.append(f"  MISMATCH README {ref} GPIO{gpio} (pin {nd.pin}): README {', '.join(want)}, "
                                  f"schematic {short(nd.net)}")
                    bad += 1
                else:
                    how = next(h for ok, h in hits if ok)
                    report.append(f"  ok       README {ref} GPIO{gpio} (pin {nd.pin}): {how}")
    # Supervisor pins in the text of each controller's "Programming and
    # start-up": "the supervisor's GPIOn drives `RUN`", "GPIOa and GPIOb
    # drive SWCLK and SWDIO".
    for head, ref in README_TABLES[1:]:
        i = text.index(head)
        j = next(k for k in range(i + 1, len(text)) if text[k].startswith("## "))
        sec = " ".join(text[i:j])
        sheet = SHEET_OF[ref]
        for mm in re.finditer(r"supervisor's GPIO(\d+) drives `RUN`", sec):
            bad += readme_sup(m, ref, int(mm.group(1)), sheet + "RUN", report)
        for mm in re.finditer(r"supervisor's GPIO(\d+) and GPIO(\d+) drive SWCLK and SWDIO", sec):
            bad += readme_sup(m, ref, int(mm.group(1)), sheet + "SWCLK", report)
            bad += readme_sup(m, ref, int(mm.group(2)), sheet + "SWDAT", report)
    # PLA replacement table: | U301 pin | Through | Net | ...
    i = text.index("## PLA replacement")
    while not text[i].startswith("| U301 pin"):
        i += 1
    i += 2
    while text[i].startswith("|"):
        row = [c.strip() for c in text[i].strip("|").split("|")]
        i += 1
        pins = re.findall(r"\d+", re.sub(r"\(.*?\)", "", row[0]))
        if " to " in row[0]:
            a, b = [int(x) for x in re.findall(r"\d+", row[0])[:2]]
            pins = [str(x) for x in range(a, b + 1)]
        names = net_names(row[2])
        if not names:
            continue
        if len(names) == 1 and len(names[0]) == len(pins) > 1:  # `~CIA1`, `~CIA2` on 85, 83
            names = [[n] for n in names[0]]
        for k, pin in enumerate(pins):
            nd = m.nl.node("U301", pin)
            want = names[k] if len(names) == len(pins) else names[0]
            hits = [m.check(nd.net, readme_name(w)) for w in want]
            if not any(ok for ok, _ in hits):
                report.append(f"  MISMATCH README U301 pin {pin}: README {', '.join(want)}, schematic {short(nd.net)}")
                bad += 1
            else:
                report.append(f"  ok       README U301 pin {pin}: {next(h for ok, h in hits if ok)}")
    return bad


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n\n")[0])
    ap.add_argument("--netlist", help="read this kicadxml netlist instead of exporting one")
    ap.add_argument("-v", "--verbose", action="store_true", help="also list the pins that match")
    a = ap.parse_args()
    if a.netlist:
        nl = load(a.netlist)
    else:
        with tempfile.TemporaryDirectory() as d:
            nl = load(export(os.path.join(d, "compact64.xml")))
    m = Map(nl)
    bus = defines(BUS_H)
    cia = defines(CIA_H)
    supervisor = {}
    for path in SUPERVISOR_H:
        supervisor.update(defines(path))
    cia1 = dict(cia, **defines(CIA1_C))
    cia2 = dict(cia, **defines(CIA2_C))
    bad = 0
    for title, fn in [
        ("U1401 (c64bus_pins.h)", lambda r: check_firmware(m, "U1401", U1401_MAP, bus, r)),
        ("U1501 (c64cia_pins.h, board_cia1.c)", lambda r: check_firmware(m, "U1501", U1501_MAP, cia1, r)),
        ("U1601 (c64cia_pins.h, board_cia2.c)", lambda r: check_firmware(m, "U1601", U1601_MAP, cia2, r)),
        ("U1301 (supervisor/pins.h and the libraries' pins)",
         lambda r: check_firmware(m, "U1301", U1301_MAP, supervisor, r)),
        ("U301 (u301.pcf)", lambda r: check_pcf(m, r)),
        ("README pin tables", lambda r: check_readme(m, r)),
    ]:
        rep = []
        n = fn(rep)
        bad += n
        print(f"{title}: {n} mismatches")
        for line in rep:
            if a.verbose or not line.startswith("  ok"):
                print(line)
        print()
    print(f"{bad} mismatches.")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
