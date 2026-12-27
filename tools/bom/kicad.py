"""Load the main board's BOM, netlist and footprints with the KiCad 10 CLI.

The BOM comes from `kicad-cli sch export bom` (the parts that go on the
board), the netlist from `kicad-cli sch export netlist` (every part,
including the ones excluded from the BOM, with their pins and nets).
"""

import csv
import glob
import os
import re
import shutil
import subprocess
import tempfile
import xml.etree.ElementTree as ET
from dataclasses import dataclass, field

REPO = os.path.abspath(os.path.join(os.path.dirname(__file__), "..", ".."))
BOARD = os.path.join(REPO, "hardware", "main-board")
SCHEMATIC = os.path.join(BOARD, "compact64.kicad_sch")
PROJECT_FP = os.path.join(REPO, "hardware", "components", "compact64.pretty")

BOM_FIELDS = ["Reference", "Value", "Footprint", "LCSC Part #", "QUANTITY"]


def find_kicad_cli():
    """Return a KiCad 10 kicad-cli: $KICAD_CLI, a mounted AppImage, or PATH."""
    candidates = []
    if os.environ.get("KICAD_CLI"):
        candidates.append(os.environ["KICAD_CLI"])
    candidates += sorted(glob.glob("/tmp/.mount_kicad*/usr/bin/kicad-cli"))
    if shutil.which("kicad-cli"):
        candidates.append(shutil.which("kicad-cli"))
    for cli in candidates:
        try:
            out = subprocess.run([cli, "--version"], capture_output=True,
                                 text=True, timeout=30).stdout.strip()
        except OSError:
            continue
        if out.startswith("10."):
            return cli
    raise SystemExit("no KiCad 10 kicad-cli found; set KICAD_CLI")


def footprint_dirs(cli):
    """Footprint library directories: the project library, then KiCad's."""
    dirs = {"compact64": PROJECT_FP}
    share = os.path.join(os.path.dirname(os.path.dirname(cli)), "share",
                         "kicad", "footprints")
    if not os.path.isdir(share):
        share = os.environ.get("KICAD10_FOOTPRINT_DIR",
                               "/usr/share/kicad/footprints")
    for d in glob.glob(os.path.join(share, "*.pretty")):
        dirs[os.path.basename(d)[:-len(".pretty")]] = d
    return dirs


@dataclass
class Pin:
    num: str
    func: str
    type: str
    net: str


@dataclass
class Part:
    ref: str
    value: str
    footprint: str
    lcsc: str
    lib: str
    symbol: str
    description: str
    dnp: bool
    in_bom: bool
    in_pos: bool
    pins: dict = field(default_factory=dict)

    @property
    def fitted(self):
        """Placed by JLCPCB or by hand: in the BOM and not DNP."""
        return self.in_bom and not self.dnp


def export(cli, schematic, outdir):
    bom = os.path.join(outdir, "bom.csv")
    net = os.path.join(outdir, "netlist.xml")
    subprocess.run([cli, "sch", "export", "bom", "--fields",
                    ",".join(BOM_FIELDS), "--labels",
                    ",".join(BOM_FIELDS), "--ref-range-delimiter", "",
                    "-o", bom, schematic],
                   check=True, capture_output=True, timeout=120)
    subprocess.run([cli, "sch", "export", "netlist", "--format", "kicadxml",
                    "-o", net, schematic],
                   check=True, capture_output=True, timeout=120)
    return bom, net


def strip_func(func, num):
    # KiCad appends "_<pin>" to the function of pins that share a name.
    return re.sub(r"_%s$" % re.escape(num), "", func or "")


def load_netlist(path):
    root = ET.parse(path).getroot()
    parts = {}
    for c in root.iter("comp"):
        props = {p.get("name"): p.get("value") for p in c.findall("property")}
        fields = {f.get("name"): (f.text or "") for f in c.iter("field")}
        lib = c.find("libsource")
        parts[c.get("ref")] = Part(
            ref=c.get("ref"),
            value=c.findtext("value") or "",
            footprint=c.findtext("footprint") or "",
            lcsc=(fields.get("LCSC Part #") or "").strip(),
            lib=lib.get("lib") if lib is not None else "",
            symbol=lib.get("part") if lib is not None else "",
            description=c.findtext("description") or "",
            dnp="dnp" in props,
            in_bom="exclude_from_bom" not in props,
            in_pos="exclude_from_pos_files" not in props,
        )
    for n in root.iter("net"):
        name = n.get("name")
        for node in n.findall("node"):
            p = parts.get(node.get("ref"))
            if p is None:
                continue
            num = node.get("pin")
            p.pins[num] = Pin(num, strip_func(node.get("pinfunction"), num),
                              node.get("pintype") or "", name)
    return parts


def load_bom(path):
    with open(path, newline="") as f:
        rows = list(csv.DictReader(f))
    out = []
    for r in rows:
        refs = [x for x in r["Reference"].split(",") if x]
        out.append({"refs": refs, "value": r["Value"],
                    "footprint": r["Footprint"],
                    "lcsc": r["LCSC Part #"].strip(),
                    "qty": int(r["QUANTITY"] or len(refs))})
    return out


def load(schematic=SCHEMATIC, keep=None):
    """Export and load. Returns (cli, bom rows, parts by reference)."""
    cli = find_kicad_cli()
    outdir = keep or tempfile.mkdtemp(prefix="bom-audit-")
    os.makedirs(outdir, exist_ok=True)
    bom, net = export(cli, schematic, outdir)
    return cli, load_bom(bom), load_netlist(net)


# --- footprints --------------------------------------------------------

def _tokens(text):
    return re.findall(r'"(?:[^"\\]|\\.)*"|\(|\)|[^\s()"]+', text)


def parse_sexpr(text):
    stack = [[]]
    for t in _tokens(text):
        if t == "(":
            stack.append([])
        elif t == ")":
            done = stack.pop()
            stack[-1].append(done)
        else:
            stack[-1].append(t[1:-1] if t.startswith('"') else t)
    return stack[0][0]


def children(node, name):
    return [c for c in node if isinstance(c, list) and c and c[0] == name]


def first(node, name):
    found = children(node, name)
    return found[0] if found else None


@dataclass
class Pad:
    num: str
    kind: str        # smd, thru_hole, np_thru_hole, connect
    shape: str
    at: tuple
    size: tuple
    layers: tuple


@dataclass
class Footprint:
    name: str
    path: str
    pads: list
    layers: set      # layers that carry graphics
    attrs: set
    description: str

    def pad_numbers(self):
        return {p.num for p in self.pads if p.num and p.kind != "np_thru_hole"}


def load_footprint(path):
    tree = parse_sexpr(open(path, encoding="utf-8").read())
    pads, layers = [], set()
    for pad in children(tree, "pad"):
        at = first(pad, "at")
        size = first(pad, "size")
        lay = first(pad, "layers")
        pads.append(Pad(num=pad[1], kind=pad[2], shape=pad[3],
                        at=tuple(float(x) for x in at[1:3]) if at else (0, 0),
                        size=tuple(float(x) for x in size[1:3]) if size
                        else (0, 0),
                        layers=tuple(lay[1:]) if lay else ()))
    for node in tree:
        if isinstance(node, list) and node and node[0] in (
                "fp_line", "fp_rect", "fp_circle", "fp_arc", "fp_poly",
                "fp_text", "property"):
            lay = first(node, "layer")
            if lay:
                layers.add(lay[1])
    attr = first(tree, "attr")
    descr = first(tree, "descr")
    return Footprint(name=tree[1], path=path, pads=pads, layers=layers,
                     attrs=set(attr[1:]) if attr else set(),
                     description=descr[1] if descr else "")


def resolve_footprint(dirs, libid):
    if ":" not in libid:
        return None
    lib, name = libid.split(":", 1)
    d = dirs.get(lib)
    if not d:
        return None
    path = os.path.join(d, name + ".kicad_mod")
    return load_footprint(path) if os.path.exists(path) else None
