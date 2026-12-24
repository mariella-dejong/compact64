#!/usr/bin/env python3
"""Audit the main board's BOM and footprints before an order (#238).

Exports the BOM and the netlist with the KiCad 10 CLI, looks every LCSC
number up on JLCPCB's public part pages (cached), and checks:

  P  package: the footprint matches the LCSC part's package
  V  value: resistance, capacitance, inductance or impedance match
  U  voltage: a capacitor's rating covers the voltage of its nets
  S  stock: enough for --boards boards, with a margin
  E  extended parts (setup fee), with a basic drop-in where one exists
  F  footprint: pads match the symbol's pins; courtyard and fab layer
  N  pin functions of transistors, diodes, regulators and ICs against the
     manufacturer's pinout in pinouts.toml
  M  missing LCSC numbers, parts not fitted or placed by hand
  T  JLCPCB placement rotation corrections (rotations.toml)

Usage: tools/bom/audit.py [--offline] [--boards N] [--suggest] [-o report.md]
Exit status 1 if there is an error-level finding.
"""

import argparse
import collections
import math
import os
import re
import sys

try:
    import tomllib
except ImportError:  # Python < 3.11
    import tomli as tomllib

sys.path.insert(0, os.path.dirname(os.path.abspath(__file__)))
import jlcpcb  # noqa: E402
import kicad  # noqa: E402

HERE = os.path.dirname(os.path.abspath(__file__))

# --- footprint to package ------------------------------------------------

# Footprint name pattern -> pattern the JLCPCB package must match.
PACKAGES = [
    (r"^[RCL]_0402_|^D_0402_", r"^0402$|^DFN1006"),
    (r"^[RCL]_0603_", r"^0603$"),
    (r"^[RCL]_0805_", r"^0805$"),
    (r"^[RCL]_1206_", r"^1206$"),
    (r"^[RCL]_1210_", r"^1210$"),
    (r"^Fuse_1812_", r"^1812$"),
    (r"^SOT-23$", r"^SOT-23(-3)?$"),
    (r"^SOT-23-5", r"^SOT-23-5|^SOT-25"),
    (r"^SOT-23-6", r"^SOT-23-6|^SOT-26"),
    (r"^TSOT-23-6", r"^SOT-6$|^TSOT-23-6|^SOT-23-6"),
    (r"^SOT-89-3", r"^SOT-89"),
    (r"^TO-252-2", r"^TO-252"),
    (r"^D_SMA$", r"SMA"),
    (r"^D_SOD-123$", r"^SOD-123$"),
    (r"^SOIC-8_", r"^SOIC-8|^SOP-8"),
    (r"^SOIC-14_", r"^SOIC-14|^SOP-14"),
    (r"^SOIC-20W_", r"^SO(IC)?-20|^SOP-20"),
    (r"^TSSOP-20_", r"^TSSOP-20"),
    (r"^MSOP-10_", r"^MSOP-10"),
    (r"^TQFP-100_14x14", r"^TQFP-100\(14x14\)|^LQFP-100"),
    (r"^QFN-80-1EP_10x10", r"^QFN-80"),
    (r"^WSON-6-1EP_2x2", r"^WSON-6"),
    (r"^DHVQFN-16-1EP_2.5x3.5", r"^DHVQFN-16\(2.5x3.5\)"),
    (r"^USON-10_2.5x1.0", r"^USON-10\(1x2.5\)"),
    (r"^Texas_VQFN-HR-14_4x3.5", r"^VQFN-14-HR\(3.5x4\)"),
    (r"^Crystal_SMD_3225-4Pin", r"^SMD3225-4P"),
    (r"^CP_Elec_(\d+(?:\.\d)?)x(\d+(?:\.\d)?)", None),  # checked by size
    (r"^DIP-(\d+)_W15.24mm_Socket", None),             # checked by pins
]

# Packages that are a good match although the names differ; reviewed.
PACKAGE_OK = {
    ("L_Abracon_AOTA-B201610", "0806"),
    ("L_Fangcheng_FCH0650", "SMD,7.5x6.8mm"),
    ("L_Sunlord_SWPA4030S", "SMD,4x4mm"),
    ("SW_Push_1P1T_XKB_TS-1187A", "SMD-4P,5.1x5.1mm"),
}


def package_check(fp, pkg):
    if (fp, pkg) in PACKAGE_OK:
        return True
    for fpat, ppat in PACKAGES:
        m = re.search(fpat, fp)
        if not m:
            continue
        if fpat.startswith("^CP_Elec_"):
            d, h = m.groups()
            return bool(re.search(r"D%s[x*]L?%s" % (re.escape(d), re.escape(h)),
                                  pkg.replace("mm", ""))) or \
                pkg.replace(" ", "") == "%sx%s" % (d, h)
        if fpat.startswith("^DIP-"):
            return pkg == "DIP-%s" % m.group(1)
        return bool(re.search(ppat, pkg))
    return None  # not in the table: no automatic check


# --- values ----------------------------------------------------------------

SI = {"p": 1e-12, "n": 1e-9, "u": 1e-6, "µ": 1e-6, "m": 1e-3, "": 1,
      "k": 1e3, "K": 1e3, "M": 1e6, "R": 1}


def parse_value(text):
    """'4.7k', '3k3', '100n', '0.1uF', '47', '600R@100MHz' -> float."""
    t = text.strip().replace("Ω", "").replace("Ohm", "")
    t = t.split("@")[0]
    t = re.sub(r"(F|H)$", "", t)
    m = re.fullmatch(r"(\d+)([pnuµmkKMR])(\d+)", t)
    if m:
        return float(m.group(1) + "." + m.group(3)) * SI[m.group(2)]
    m = re.fullmatch(r"(\d+(?:\.\d+)?)\s*([pnuµmkKMR]?)", t)
    if m:
        return float(m.group(1)) * SI[m.group(2)]
    return None


def close(a, b):
    return a is not None and b is not None and math.isclose(a, b,
                                                            rel_tol=0.005)


def value_check(part, d):
    a = d.get("attributes", {})
    kind = re.match(r"[A-Z]+", part.ref).group(0)
    if part.symbol in ("R", "R_Small") or kind == "R" and part.lib == "Device":
        want, got = parse_value(part.value), parse_value(a.get("Resistance",
                                                                ""))
    elif is_cap(part):
        want, got = parse_value(part.value), parse_value(a.get("Capacitance",
                                                                ""))
    elif part.symbol.startswith("FerriteBead"):
        want = parse_value(part.value)
        got = parse_value(a.get("Impedance @ Frequency", ""))
    elif part.symbol in ("L", "L_Small"):
        want, got = parse_value(part.value), parse_value(a.get("Inductance",
                                                                ""))
    else:
        return None
    if want is None or got is None:
        return "cannot compare %r with the LCSC part" % part.value
    return None if close(want, got) else "value %s, LCSC part %s" % (
        part.value, d.get("description"))


# --- voltages --------------------------------------------------------------

def load_toml(name):
    with open(os.path.join(HERE, name), "rb") as f:
        return tomllib.load(f)


def net_voltages(parts, rails):
    """Upper bound of each net's voltage: rails, then through R, FB, L, D."""
    volts = {}
    for p in parts.values():
        for pin in p.pins.values():
            if pin.net == "GND":
                volts[pin.net] = 0.0
            if short(pin.net) in rails:
                volts[pin.net] = float(rails[short(pin.net)])
    fixed = set(volts)
    passive = re.compile(r"^(R|FB|L|D)\d")
    changed = True
    while changed:
        changed = False
        for p in parts.values():
            if not passive.match(p.ref) or len(p.pins) != 2:
                continue
            a, b = [pin.net for pin in p.pins.values()]
            for x, y in ((a, b), (b, a)):
                if x in volts and y not in fixed and \
                        volts[x] > volts.get(y, -1):
                    volts[y] = volts[x]
                    changed = True
    return volts


def cap_voltage(p, nets, volts, over):
    if p.ref in over:
        return float(over[p.ref])
    if "GND" in nets:
        other = [n for n in nets if n != "GND"]
        return volts.get(other[0]) if other else 0
    return max((volts.get(n, 0) for n in nets), default=0) or None


def short(net):
    return net.rsplit("/", 1)[-1] if net.startswith("/") else net


def rating(d, *names):
    for n in names:
        v = d.get("attributes", {}).get(n)
        if v:
            m = re.match(r"([\d.]+)\s*(k?)V", v)
            if m:
                return float(m.group(1)) * (1000 if m.group(2) else 1)
    return None


# --- report ----------------------------------------------------------------

class Report:
    def __init__(self):
        self.lines = []
        self.errors = 0

    def head(self, text):
        self.lines += ["", "## " + text, ""]

    def add(self, text, error=False):
        self.lines.append(text)
        if error:
            self.errors += 1

    def table(self, header, rows):
        if not rows:
            self.add("None.")
            return
        self.add("| " + " | ".join(header) + " |")
        self.add("|" + "|".join(" --- " for _ in header) + "|")
        for r in rows:
            self.add("| " + " | ".join(str(x).replace("|", "/")
                                        for x in r) + " |")


def refs_text(refs, n=12):
    refs = sorted(refs, key=lambda r: (re.sub(r"\d", "", r),
                                       int(re.sub(r"\D", "", r) or 0)))
    return ", ".join(refs[:n]) + (" and %d more" % (len(refs) - n)
                                  if len(refs) > n else "")


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--offline", action="store_true",
                    help="use only cached part data")
    ap.add_argument("--max-age", type=float, default=30,
                    help="days before cached part data is fetched again")
    ap.add_argument("--boards", type=int, default=5,
                    help="boards per order, for the stock check")
    ap.add_argument("--suggest", action="store_true",
                    help="search JLCPCB for basic drop-ins of extended "
                    "passives")
    ap.add_argument("--keep", help="directory for the exported BOM and "
                    "netlist")
    ap.add_argument("-o", "--output", help="write the report here")
    args = ap.parse_args()

    cli, bom, parts = kicad.load(keep=args.keep)
    dirs = kicad.footprint_dirs(cli)
    cfg = load_toml("pinouts.toml")
    rot = load_toml("rotations.toml")
    rails = load_toml("rails.toml")
    rep = Report()
    rep.add("# BOM and footprint audit")
    rep.add("")
    rep.add("Generated by `tools/bom/audit.py` from "
            "`hardware/main-board/compact64.kicad_sch`, %d boards per order."
            % args.boards)

    fitted = [p for p in parts.values() if p.fitted]
    lines = collections.defaultdict(list)
    for p in fitted:
        lines[p.lcsc].append(p)
    data = {}
    for code in sorted(c for c in lines if c):
        data[code] = jlcpcb.detail(code, args.max_age, args.offline)

    # M: missing numbers, not fitted, by hand
    rep.head("M: LCSC numbers, parts not fitted and parts placed by hand")
    missing = [p for p in fitted if not p.lcsc]
    for p in missing:
        rep.add("- **error:** %s (%s) has no LCSC number" % (p.ref, p.value),
                error=True)
    nofetch = [c for c, d in data.items() if not d or d.get("error")
               or d.get("missing")]
    for c in nofetch:
        rep.add("- **error:** %s (%s) could not be checked: %s" % (
            c, refs_text(p.ref for p in lines[c]),
            (data[c] or {}).get("error", "not found on JLCPCB")), error=True)
    if not missing and not nofetch:
        rep.add("Every fitted part has an LCSC number that JLCPCB knows.")
    rep.add("")
    notfit = [p for p in parts.values() if not p.fitted and p.footprint]
    groups = collections.defaultdict(list)
    for p in notfit:
        why = "DNP" if p.dnp else "excluded from the BOM"
        if not p.in_pos:
            why += ", not in the position file"
        groups[(why, p.value if not p.ref.startswith(("TP", "H")) else
                p.footprint.split(":")[-1])].append(p.ref)
    rep.add("Not fitted by JLCPCB:")
    rep.add("")
    rep.table(["Parts", "Value or footprint", "Why"],
              [(refs_text(r), v, w) for (w, v), r in sorted(groups.items())])
    rep.add("")
    tht = [(c, d) for c, d in data.items() if d and d.get("process") == "THT"]
    rep.add("Through-hole parts (JLCPCB solders them by hand at extra cost, "
            "or they are soldered at home):")
    rep.add("")
    rep.table(["LCSC", "Part", "Parts"],
              [(c, d["mpn"], refs_text(p.ref for p in lines[c]))
               for c, d in tht])
    socketed = [p for p in fitted if p.footprint.endswith("_Socket")]
    rep.add("")
    rep.add("Sockets (the LCSC part is the socket; the chip is fitted by "
            "hand): " + refs_text(p.ref for p in socketed) + ".")

    # P and V
    rep.head("P and V: package and value")
    rows = []
    for code, ps in sorted(lines.items()):
        d = data.get(code)
        if not d or d.get("error") or d.get("missing"):
            continue
        for fp in sorted({p.footprint.split(":")[-1] for p in ps}):
            ok = package_check(fp, d["package"])
            note = cfg.get("footprint_review", {}).get(fp)
            if note and ok is not False:
                rows.append(("reviewed", code, refs_text(p.ref for p in ps),
                             "%s: %s" % (fp, note)))
                continue
            if ok is False:
                rows.append(("error", code, refs_text(p.ref for p in ps
                             if p.footprint.endswith(fp)),
                             "footprint %s, LCSC package %s" % (fp,
                                                                d["package"])))
            elif ok is None:
                rows.append(("check", code, refs_text(p.ref for p in ps),
                             "footprint %s, LCSC package %s (not in the "
                             "table; compare by hand)" % (fp, d["package"])))
        for value in sorted({p.value for p in ps}):
            p = next(x for x in ps if x.value == value)
            msg = value_check(p, d)
            if msg:
                rows.append(("error", code, refs_text(x.ref for x in ps
                             if x.value == value), msg))
    for r in rows:
        if r[0] == "error":
            rep.errors += 1
    rep.table(["Level", "LCSC", "Parts", "Finding"], rows)

    # U: capacitor voltage
    rep.head("U: capacitor voltage ratings")
    volts = net_voltages(parts, rails["rails"])
    peaks = net_voltages(parts, dict(rails["rails"], **rails.get("transient",
                                                                  {})))
    over = rails.get("across", {})
    rows = []
    for p in fitted:
        if not is_cap(p):
            continue
        d = data.get(p.lcsc) or {}
        r = rating(d, "Voltage Rating", "Voltage Rating (Max)")
        nets = [pin.net for pin in p.pins.values()]
        v = cap_voltage(p, nets, volts, over)
        vt = cap_voltage(p, nets, peaks, over)
        if v is None or r is None:
            rows.append(("check", p.ref, p.value, " / ".join(map(short, nets)),
                         "?" if v is None else "%.1f V" % v,
                         "?" if r is None else "%g V" % r))
        elif r < v:
            rows.append(("error", p.ref, p.value,
                         " / ".join(map(short, nets)), "%.1f V" % v,
                         "%g V" % r))
            rep.errors += 1
        elif vt is not None and r < vt:
            rows.append(("transient", p.ref, p.value,
                         " / ".join(map(short, nets)),
                         "%.1f V, %.1f V peak" % (v, vt), "%g V" % r))
        elif r < 1.5 * v:
            rows.append(("margin", p.ref, p.value,
                         " / ".join(map(short, nets)), "%.1f V" % v,
                         "%g V" % r))
    rep.add("Voltage: the highest steady voltage of its nets (from "
            "`rails.toml`, carried through resistors, ferrite beads, "
            "inductors and diodes), or the voltage across it where "
            "`rails.toml` gives one. *transient* means a rating below the "
            "21.5 V that the input TVS lets through; *margin* a rating "
            "below 1.5 times the steady voltage.")
    rep.add("")
    rep.table(["Level", "Part", "Value", "Nets", "Voltage", "Rating"],
              sorted(rows, key=lambda r: (r[0], r[1])))

    # S: stock
    rep.head("S: stock")
    rows = []
    for code, ps in sorted(lines.items()):
        d = data.get(code) or {}
        need = len(ps) * args.boards
        stock = d.get("stock") or 0
        if stock < 2 * need or stock < 100:
            level = "error" if stock < need else "low"
            rows.append((level, code, d.get("mpn", ""),
                         refs_text(p.ref for p in ps), need, stock))
            if level == "error":
                rep.errors += 1
    rep.add("Flagged when the stock is under twice the need or under 100. "
            "JLCPCB's data has no life-cycle status, so end-of-life parts "
            "only show as low stock.")
    rep.add("")
    rep.table(["Level", "LCSC", "Part", "Parts", "Need", "Stock"], rows)

    # E: extended parts
    rep.head("E: extended parts")
    rows = []
    for code, ps in sorted(lines.items()):
        d = data.get(code) or {}
        if not d or d.get("error") or d.get("missing") or jlcpcb.is_basic(d):
            continue  # not fetched: listed under M
        kind = "preferred extended (no setup fee)" if d.get("preferred") \
            else "extended" if d.get("preferred") is not None \
            else "extended (Preferred unknown: the search failed)"
        sugg = cfg.get("dropin", {}).get(code, "")
        if args.suggest and not sugg and not d.get("preferred"):
            sugg = suggest(ps[0], d)
        rows.append((code, d["mpn"], refs_text(p.ref for p in ps), kind,
                     sugg))
    n = sum(1 for r in rows if r[3].startswith("extended"))
    rep.add("%d extended parts with a setup fee, %d preferred extended, %d "
            "basic." % (n, len(rows) - n,
                        sum(1 for c in lines if data.get(c)
                            and jlcpcb.is_basic(data[c]))))
    rep.add("")
    rep.table(["LCSC", "Part", "Parts", "Type", "Basic drop-in"], rows)

    # F: footprints
    rep.head("F: footprints")
    rows = []
    seen = {}
    for p in sorted(parts.values(), key=lambda p: p.ref):
        if not p.footprint:
            continue
        fp = seen.get(p.footprint)
        if fp is None:
            fp = seen[p.footprint] = kicad.resolve_footprint(dirs,
                                                             p.footprint)
        if fp is None:
            rows.append(("error", p.ref, p.footprint, "footprint not found"))
            rep.errors += 1
            continue
        pins = set(p.pins)
        pads = fp.pad_numbers()
        if pins - pads:
            rows.append(("error", p.ref, p.footprint.split(":")[-1],
                         "pins without a pad: " + ", ".join(sorted(
                             pins - pads, key=natural))))
            rep.errors += 1
        extra = pads - pins - set(cfg.get("extra_pads", {}).get(
            p.footprint.split(":")[-1], []))
        if extra:
            rows.append(("check", p.ref, p.footprint.split(":")[-1],
                         "pads without a pin: " + ", ".join(sorted(
                             extra, key=natural))))
    for libid, fp in sorted(seen.items()):
        if fp is None:
            continue
        miss = []
        if not fp.layers & {"F.CrtYd", "B.CrtYd"}:
            miss.append("courtyard")
        if not fp.layers & {"F.Fab", "B.Fab"}:
            miss.append("fab layer")
        if miss:
            rows.append(("error" if libid.startswith("compact64:") else
                         "check", "", libid, "no " + " and no ".join(miss)))
            if libid.startswith("compact64:"):
                rep.errors += 1
    rep.add("Every footprint's pads against the symbol's pins, and every "
            "footprint for a courtyard and a fab layer.")
    rep.add("")
    rep.table(["Level", "Part", "Footprint", "Finding"], rows)

    # N: pin functions
    rep.head("N: pin functions against the manufacturer's pinout")
    rows, checked, unchecked = [], [], set()
    pin_cfg = cfg.get("pinout", {})
    for p in sorted(fitted, key=lambda p: p.ref):
        want = pin_cfg.get(p.lcsc)
        if want is None:
            if needs_pinout(p):
                unchecked.add((p.lcsc, data.get(p.lcsc, {}).get("mpn", "")
                               if data.get(p.lcsc) else "", p.ref))
            continue
        checked.append(p.ref)
        for num, func in want["pins"].items():
            pin = p.pins.get(num)
            got = (pin.func or "type:" + pin.type) if pin else None
            if not pin_ok(pin, func):
                rows.append(("error", p.ref, data.get(p.lcsc, {}).get("mpn"),
                             num, func, got))
                rep.errors += 1
    rep.add("Checked %d parts against `pinouts.toml`." % len(checked))
    rep.add("")
    rep.table(["Level", "Part", "Device", "Pin", "Datasheet", "Symbol"], rows)
    if unchecked:
        byc = collections.defaultdict(list)
        for c, m, r in unchecked:
            byc[(c, m)].append(r)
        rep.add("")
        rep.add("Not in `pinouts.toml` yet:")
        rep.add("")
        rep.table(["LCSC", "Part", "Parts"],
                  [(c, m, refs_text(r)) for (c, m), r in sorted(byc.items())])

    # T: rotations
    rep.head("T: JLCPCB placement rotation")
    rows = []
    fps = collections.defaultdict(list)
    for p in fitted:
        if p.in_pos:
            fps[p.footprint.split(":")[-1]].append(p.ref)
    for fp, refs in sorted(fps.items()):
        for entry in rot["rotation"]:
            if re.search(entry["pattern"], fp):
                rows.append((fp, refs_text(refs, 6), entry["degrees"],
                             entry.get("note", "")))
                break
    rep.add("Footprints whose JLCPCB rotation differs from KiCad's, from "
            "`rotations.toml`. Add the angle to KiCad's rotation in the "
            "position file, and check every part in JLCPCB's placement "
            "preview before ordering.")
    rep.add("")
    rep.table(["Footprint", "Parts", "Correction", "Note"], rows)

    text = "\n".join(rep.lines) + "\n"
    if args.output:
        open(args.output, "w").write(text)
    else:
        sys.stdout.write(text)
    print("%d errors" % rep.errors, file=sys.stderr)
    return 1 if rep.errors else 0


def is_cap(part):
    return part.lib == "Device" and bool(re.match(
        r"^(C|C_Small|C_Polarized(_Small)?(_US)?|CP|CP_Small)$", part.symbol))


def natural(s):
    return [int(t) if t.isdigit() else t for t in re.split(r"(\d+)", s)]


def needs_pinout(p):
    return bool(re.match(r"^(Q|U|D|Y)\d", p.ref)) and len(p.pins) > 1 and \
        not p.footprint.endswith("_Socket")


def norm(f):
    f = (f or "").upper()
    f = re.sub(r"[~{}()\s]", "", f)
    return f


def pin_match(got, want):
    """`want` is a name or a list of acceptable names (case-insensitive)."""
    options = want if isinstance(want, list) else [want]
    return any(norm(got) == norm(w) for w in options)


def pin_ok(pin, want):
    options = want if isinstance(want, list) else [want]
    for w in options:
        if w.startswith("type:"):
            if pin and pin.type.split("+")[0] == w[5:]:
                return True
        elif pin_match(pin.func if pin else None, w):
            return True
    return False


DIELECTRIC = {"C0G": 4, "NP0": 4, "X7R": 3, "X7S": 3, "X6S": 2, "X5R": 2,
              "Y5V": 0, "Z5U": 0}


def dielectric(attrs):
    t = (attrs.get("Temperature Coefficient") or "").upper()
    return next((v for k, v in DIELECTRIC.items() if k in t), -1 if not t
                else 0)


def tolerance(attrs):
    m = re.search(r"([\d.]+)%", attrs.get("Tolerance") or "")
    return float(m.group(1)) if m else 0


def power(attrs):
    m = re.match(r"([\d.]+)\s*(m?)W", attrs.get("Power(Watts)") or "")
    return float(m.group(1)) / (1000 if m.group(2) else 1) if m else 0


def suggest(part, d):
    """Search JLCPCB for a basic part with the same value and package."""
    a = d.get("attributes", {})
    key = (a.get("Resistance") or a.get("Capacitance") or
           a.get("Impedance @ Frequency") or "")
    if not key:
        return ""
    try:
        hits = jlcpcb.search("%s %s" % (key, d["package"]), basic_only=True)
    except Exception:  # network problems only cost the suggestion
        return "search failed"
    for h in hits:
        attrs = {x.get("attribute_name_en"): x.get("attribute_value_name")
                 for x in h.get("attributes") or []}
        if h.get("componentSpecificationEn") != d["package"]:
            continue
        if any(attrs.get(k) != a.get(k) for k in ("Resistance",
                                                   "Capacitance",
                                                   "Impedance @ Frequency")
               if a.get(k)):
            continue
        if a.get("Voltage Rating") and rating({"attributes": attrs},
                                              "Voltage Rating") is not None \
                and rating({"attributes": attrs}, "Voltage Rating") < \
                rating(d, "Voltage Rating"):
            continue
        if dielectric(attrs) < dielectric(a):
            continue
        if tolerance(attrs) > tolerance(a):
            continue
        if power(attrs) < power(a):
            continue
        return "%s %s (%s)" % (h.get("componentCode"),
                               h.get("componentModelEn"),
                               h.get("describe") or "")[:90]
    return ""


if __name__ == "__main__":
    sys.exit(main())
