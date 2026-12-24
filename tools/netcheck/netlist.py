# SPDX-License-Identifier: Apache-2.0
# SPDX-FileCopyrightText: 2026 Compact 64 contributors
"""Read a KiCad netlist (kicadxml) and give the parts, nets and pins.

The netlist is exported from the schematic with the KiCad 10 CLI, see
`export()`; `load()` reads the exported file.
"""

import os
import re
import subprocess
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
SCHEMATIC = os.path.join(REPO, "hardware", "main-board", "compact64.kicad_sch")


@dataclass
class Node:
    ref: str
    pin: str
    func: str  # pin name as in the symbol, with KiCad's "_<pin>" suffix removed
    type: str  # KiCad pin type: input, output, bidirectional, passive, ...
    net: str

    def __str__(self):
        return f"{self.ref}.{self.pin}" + (f" ({self.func})" if self.func else "")


@dataclass
class Part:
    ref: str
    value: str
    lib: str
    footprint: str
    sheet: str
    pins: dict = field(default_factory=dict)  # pin number -> Node


class Netlist:
    def __init__(self, parts, nets):
        self.parts = parts  # ref -> Part
        self.nets = nets  # net name -> [Node]

    def node(self, ref, pin):
        return self.parts[ref].pins.get(pin)

    def net_of(self, ref, pin):
        n = self.node(ref, pin)
        return n.net if n else None


def find_kicad_cli():
    """The KiCad 10 CLI: $KICAD_CLI, else an AppImage mount, else `kicad-cli`."""
    if os.environ.get("KICAD_CLI"):
        return os.environ["KICAD_CLI"]
    try:
        for d in sorted(os.listdir("/tmp")):
            p = os.path.join("/tmp", d, "usr", "bin", "kicad-cli")
            if d.startswith(".mount_kicad") and os.access(p, os.X_OK):
                return p
    except OSError:
        pass
    return "kicad-cli"


def export(out, schematic=SCHEMATIC):
    cli = find_kicad_cli()
    ver = subprocess.run([cli, "--version"], capture_output=True, text=True).stdout.strip()
    if not ver.startswith("10."):
        raise SystemExit(f"{cli} is KiCad {ver or '?'}; KiCad 10 is needed (set KICAD_CLI)")
    subprocess.run([cli, "sch", "export", "netlist", "--format", "kicadxml", "-o", out, schematic],
                   check=True, capture_output=True)
    return out


def load(path):
    root = ET.parse(path).getroot()
    parts = {}
    for c in root.iter("comp"):
        lib = c.find("libsource")
        sp = c.find("sheetpath")
        ref = c.get("ref")
        parts[ref] = Part(ref, c.findtext("value") or "", lib.get("part") if lib is not None else "",
                          c.findtext("footprint") or "", sp.get("names") if sp is not None else "")
    SHEETS[:] = sorted({p.sheet for p in parts.values() if p.sheet != "/"}, key=len, reverse=True)
    nets = {}
    for n in root.iter("net"):
        name = n.get("name")
        nodes = []
        for x in n.iter("node"):
            func = x.get("pinfunction") or ""
            if func.endswith("_" + x.get("pin")):  # symbols here name pins "<name>_<number>"
                func = func[: -len(x.get("pin")) - 1]
            nd = Node(x.get("ref"), x.get("pin"), func, x.get("pintype") or "", name)
            nodes.append(nd)
            if nd.ref in parts:
                parts[nd.ref].pins[nd.pin] = nd
        nets[name] = nodes
    return Netlist(parts, nets)


SHEETS = []  # sheet paths such as "/CIA1, Keyboard and Joysticks/", longest first


def short(net):
    """A net name without its sheet path (net names may contain "/" too)."""
    for sp in SHEETS:
        if net.startswith(sp):
            return net[len(sp):]
    return net[1:] if net.startswith("/") else net


def ohms(value):
    """'3k3', '4.7k', '1K', '100', '1M' -> ohms, or None."""
    v = value.strip().replace("Ω", "").replace("Ohm", "").replace("R", ".")
    m = re.fullmatch(r"(\d+)([kKmM])(\d+)", v)
    if m:
        return float(f"{m.group(1)}.{m.group(3)}") * (1e3 if m.group(2) in "kK" else 1e6)
    m = re.fullmatch(r"(\d+(?:\.\d+)?)\s*([kKmM]?)", v)
    if m:
        return float(m.group(1)) * {"": 1, "k": 1e3, "K": 1e3, "m": 1e6, "M": 1e6}[m.group(2)]
    return None
