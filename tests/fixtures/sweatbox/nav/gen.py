#!/usr/bin/env python3
# SPDX-FileCopyrightText: 2026 Reese Norris
# SPDX-License-Identifier: MIT

"""An invented piece of the world as navigation data, for the tests of what reads it.

Nothing in it exists: not the airports XXDB and XXNB, their fixes, frequencies or
procedures. It is written here from one table

    xplane/         in the format of X-Plane 11 and 12 (earth_*.dat, CIFP/ICAO.dat, airspaces/airspace.txt)
    arinc424.txt    as ARINC 424 records of 132 columns
    expected.txt    what both have to become (tests/unit/test_sbx_navimport.c)

by encoders that know nothing of the C code. Never put anything from real data here:
it belongs to whoever publishes it.

    python3 tests/fixtures/sweatbox/nav/gen.py          # write them
    python3 tests/fixtures/sweatbox/nav/gen.py --check  # fail if anything would change
"""
import math
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
CYCLE, REGION, VAR = "2601", "XX", -3.0  # a variation of 3 degrees west
ARP = (52.5, -14.25)  # nothing is there but the sea

# ---- places ------------------------------------------------------------------------------


def snap(p):
    """To hundredths of a second, the finest that ARINC 424 has."""
    return tuple(round(v * 360000) / 360000 for v in p)


def go(p, mag, nm):
    """So many miles on a magnetic bearing."""
    a, d = math.radians(mag + VAR), math.radians(nm / 60)
    la, lo = map(math.radians, p)
    lb = math.asin(math.sin(la) * math.cos(d) + math.cos(la) * math.sin(d) * math.cos(a))
    lc = lo + math.atan2(math.sin(a) * math.sin(d) * math.cos(la), math.cos(d) - math.sin(la) * math.sin(lb))
    return snap((math.degrees(lb), math.degrees(lc)))


FT = 1 / 6076.1155
NB = go(ARP, 208, 40)
# airport, runway, magnetic course, place of its landing threshold, displaced ft, elevation, crossing height, length
T28L, T16 = go(ARP, 98, 0.7), go(go(ARP, 158, 0.3), 338, 0.6)
RUNWAYS = [
    ("XXDB", "28L", 278, T28L, 0, 210, 52, 8500),
    ("XXDB", "10R", 98, go(T28L, 278, 8500 * FT), 0, 230, 0, 8500),
    ("XXDB", "16", 158, T16, 0, 240, 50, 7000),
    ("XXDB", "34", 338, go(T16, 158, 6400 * FT), 600, 200, 0, 7000),
    ("XXNB", "07", 71, go(NB, 251, 0.4), 0, 95, 45, 4800),
    ("XXNB", "25", 251, go(go(NB, 251, 0.4), 71, 4800 * FT), 0, 90, 0, 4800),
]
AIRPORTS = [  # id, place, elevation, transition altitude and level, longest runway, name
    ("XXDB", snap(ARP), 242, 5000, 7000, 8500, "MADE UP"),
    ("XXNB", NB, 95, 5000, 0, 4800, "MADE UP NEARBY"),
    ("XXFA", go(ARP, 98, 700), 12, 0, 0, 9000, "MADE UP FAR"),
]


def final(rw, nm):
    r = next(r for r in RUNWAYS if r[1] == rw)
    return go(r[3], r[2] + 180, nm)


XDB = go(ARP, 338, 0.45)
FIXES = {  # id: (airport or "", place, name)
    "QUMIX": ("", go(XDB, 270, 32), ""), "TEVQA": ("", go(XDB, 285, 58), ""), "NOLDA": ("", go(XDB, 170, 25), ""),
    "GERPA": ("", go(XDB, 60, 28), "GERPA POINT"), "BANQX": ("", go(XDB, 10, 45), ""),
    "QX701": ("XXDB", go(XDB, 128, 12), ""), "QX702": ("XXDB", go(XDB, 98, 12), ""),
    "QI28L": ("XXDB", final("28L", 9), ""), "QF28L": ("XXDB", final("28L", 6), "FINAL 28L"), "SD28L": ("XXDB", final("28L", 3), ""),
    "QX710": ("XXDB", go(XDB, 278, 7), ""), "QXCTR": ("XXDB", go(go(XDB, 278, 7), 68, 5), ""),
    "QX711": ("XXDB", go(go(go(XDB, 278, 7), 68, 5), 308, 5), ""),
    "QX720": ("XXDB", go(XDB, 338, 14), ""), "QX721": ("XXDB", go(XDB, 338, 20), ""),
    "NB101": ("XXNB", go(NB, 251, 10), ""), "NB102": ("XXNB", go(NB, 251, 5), ""),
}
# id: airport, place, kHz, DME, elevation, name
VORS = {"XDB": ("", XDB, 114900, True, 238, "MADE UP"), "XPV": ("", go(XDB, 200, 60), 112350, False, 500, "PLAIN")}
DMES = {"XTC": ("", go(XDB, 90, 70), 110600, 50, "SEA")}
NDBS = {"XB": ("", go(XDB, 98, 8), 339, "BEACON"), "XE": ("XXNB", go(NB, 71, 4), 412, "NEARBY")}
# id: airport, runway, kHz, category as ARINC has it, DME, glide slope
LOCS = {"IXL": ("XXDB", "28L", 108900, "3", True, 3.0), "IXC": ("XXDB", "10R", 109350, "1", False, 3.25),
        "IXN": ("XXDB", "34", 110100, "0", False, 0)}
LOC_NAME = {"0": ("LOC", "LOC"), "1": ("ILS-cat-I", "ILS CAT I"), "3": ("ILS-cat-III", "ILS CAT III")}


def loc_place(i):
    a, rw = LOCS[i][:2]
    r = next(r for r in RUNWAYS if r[0] == a and r[1] == rw)
    return go(r[3], r[2], r[7] * FT + 0.15), r[2]


def place_of(i, apt="XXDB"):
    for t in (FIXES, VORS, DMES, NDBS):
        if i in t:
            return t[i][1]
    if i.startswith("RW"):
        return next(r[3] for r in RUNWAYS if r[0] == apt and r[1] == i[2:])
    return next(a[1] for a in AIRPORTS if a[0] == i)


# ---- airways, holds, minimum altitudes ---------------------------------------------------

AIRWAYS = [  # name, its points, of each piece: lowest, highest, direction (N both, F onwards, B back)
    ("Q10", ["TEVQA", "QUMIX", "XDB", "GERPA"], [(6000, 24500, "N"), (4000, 24500, "F"), (5000, 24500, "B")]),
    ("UQ20", ["BANQX", "XDB", "NOLDA", "XPV"], [(24500, 46000, "N"), (24500, 46000, "N"), (24500, 46000, "N")]),
]
HOLDS = [  # fix, airport, inbound, turn, minutes, miles, lowest, highest, knots
    ("NOLDA", "", 350, "R", 1.0, 0, 4000, 14000, 230), ("GERPA", "", 240.5, "L", 0, 5.0, 0, 0, 0),
    ("XDB", "", 278, "R", 1.5, 0, 3000, 0, 0), ("QX720", "XXDB", 158, "L", 1.0, 0, 3000, 8000, 210)]
MORA = {(52, -15): 3500, (52, -14): 2900, (51, -15): 4700}

# ---- procedures --------------------------------------------------------------------------


def L(path, fix="", **k):
    """A leg. over, begin (end of the route is worked out), what: IAF, IF, FAF, MAP, both (IAF and IF), hold (IAF with one);
    step, missed; turn; rnp; rec with theta and rho; crs, true; nm or min; alt: ARINC's code and one or two altitudes;
    spd: its code and knots; vpa; center, radius; ta."""
    d = dict(path=path, fix=fix)
    d.update(k)
    return d


F = "XXDB"
PROCS = [  # airport, kind, name, route type, qualifiers, transition, legs
    (F, "SID", "QUMI1A", "4", "  ", "RW28B", [
        L("CA", crs=278, alt=("+", 740)), L("DF", "QX710", turn="R", alt=(" ", 3000), rnp="010")]),
    (F, "SID", "QUMI1A", "5", "  ", "", [
        L("IF", "QX710"), L("RF", "QX711", turn="R", center="QXCTR", radius=5.0, nm=5.2, spd=("-", 220), rnp="031"),
        L("TF", "QUMIX", over=1, alt=("B", 9000, 6000), rnp="010")]),
    (F, "SID", "QUMI1A", "6", "  ", "TEVQA", [L("IF", "QUMIX"), L("TF", "TEVQA", alt=("-", "FL240"))]),
    (F, "SID", "NOLD1E", "2", "  ", "RW10R", [
        L("FA", "RW10R", crs=98, alt=("+", 700), rec="XDB"), L("CD", crs=98, nm=3.5, rec="XDB", turn="E"),
        L("VI", crs=128, turn="R"), L("CF", "NOLDA", rec="XDB", theta=170, rho=25, crs=170, nm=20, over=1)]),
    (F, "SID", "NOLD1W", "2", "  ", "RW16", [
        L("CI", crs=158, alt=("+", 800)), L("CR", crs=190, rec="XDB", theta=180), L("VR", crs=200, rec="XDB", theta=190),
        L("VD", crs=210, rec="XDB", nm=15), L("VA", crs=170, alt=("+", 5000), turn="L"), L("VM", crs=170)]),
    (F, "SID", "BANQ1N", "1", "  ", "RW34", [
        L("CA", crs=338, alt=("+", 700)), L("FC", "QX720", crs=338, nm=6.0, rec="XDB"), L("FD", "QX721", crs=338, nm=26.0, rec="XDB"),
        L("CF", "BANQX", crs=15, true=1, nm=20, rec="XDB")]),
    (F, "SID", "QUMI1A", "0", "  ", "RW28L", [L("CA", crs=278, alt=("+", 1000)), L("DF", "QUMIX")]),  # with an engine out: left out
    (F, "STAR", "TEVQ2R", "4", "  ", "TEVQA", [L("IF", "TEVQA", alt=("+", "FL100")), L("TF", "QUMIX", nm=26.5, spd=(" ", 250))]),
    (F, "STAR", "TEVQ2R", "5", "  ", "ALL", [L("IF", "QUMIX"), L("TF", "QX721", alt=("@", 7000)), L("TF", "QX720", spd=("+", 180))]),
    (F, "STAR", "TEVQ2R", "6", "  ", "RW10R", [L("IF", "QX720"), L("FM", "QX720", crs=278, rec="XDB")]),
    # Every code that an altitude can have.
    (F, "STAR", "CODE1Z", "2", "  ", "ALL", [
        L("IF", "TEVQA", alt=("G", 9000, 8700)), L("TF", "QUMIX", alt=("H", 8000, 7700)), L("TF", "QX721", alt=("I", 7000, 6800)),
        L("TF", "BANQX", alt=("J", 6500, 6300)), L("TF", "GERPA", alt=("V", 6000, 5900)), L("TF", "NOLDA", alt=("X", 5500, 5400)),
        L("TF", "QX701", alt=("Y", 5000, 4900)), L("TF", "QX702", alt=("C", 0, 4000)), L("TF", "XPV", alt=("G", 3900)),
        L("TF", "XTC", alt=("J", 3800))]),
    (F, "APPCH", "I28L", "A", "  ", "GERPA", [
        L("IF", "GERPA", what="IAF", alt=("+", 4000)), L("TF", "QI28L", what="IF", alt=("+", 3000))]),
    (F, "APPCH", "I28L", "A", "  ", "NOLDA", [
        L("IF", "NOLDA", what="hold"), L("HF", "NOLDA", turn="R", crs=350, min=1.0, alt=("+", 4000)), L("TF", "QI28L", alt=("+", 3000))]),
    (F, "APPCH", "I28L", "A", "  ", "QX701", [
        L("IF", "QX701", what="IAF", rec="XDB", theta=128, rho=12), L("AF", "QX702", turn="L", rec="XDB", theta=98, rho=12, crs=128, alt=("+", 2500)),
        L("CF", "QI28L", crs=278, nm=2.6, rec="IXL", theta=278, rho=10)]),
    (F, "APPCH", "I28L", "I", "DS", "", [
        L("IF", "QI28L", what="IF", rec="IXL", theta=278, rho=10.2, alt=("+", 3000)),
        L("CF", "QF28L", what="FAF", rec="IXL", theta=278, rho=7.2, crs=278, nm=3.0, alt=("G", 2180, 2180), ta=5000),
        L("CF", "SD28L", step=1, crs=278, nm=3.0, rec="IXL", alt=("+", 1170)),
        L("CF", "RW28L", what="MAP", over=1, crs=278, nm=3.0, rec="IXL", alt=(" ", 262), vpa=-3.0),
        L("CA", missed=1, crs=278, alt=("+", 1500)), L("DF", "XDB", turn="R", over=1, alt=("+", 3000)),
        L("HM", "XDB", turn="R", crs=278, nm=4.0, alt=("+", 3000), spd=("-", 210), rec="XDB")]),
    # The same name again, for helicopters: left out, because there is one for aeroplanes.
    (F, "APPCH", "I28L", "I", "DH", "", [L("IF", "QI28L"), L("CF", "RW28L", what="MAP", crs=278, nm=9.0, rec="IXL"), L("DF", "XDB", missed=1)]),
    # The missed approach as a route of its own.
    (F, "APPCH", "N28L", "A", "  ", "XB", [
        L("IF", "XB", what="both"), L("PI", "XB", crs=53, nm=10.0, turn="L", rec="XB", alt=("+", 2000)), L("CF", "XB", crs=278, rec="XB")]),
    (F, "APPCH", "N28L", "N", " C", "", [L("IF", "XB", what="FAF", alt=("+", 1800)), L("CF", "RW28L", what="MAP", over=1, crs=278, nm=5.0, rec="XB")]),
    (F, "APPCH", "N28L", "Z", " C", "", [L("CA", crs=278, alt=("+", 1500)), L("DF", "NOLDA"), L("HA", "NOLDA", turn="R", crs=350, min=1.0, alt=("+", 4000))]),
    (F, "APPCH", "R16-Z", "A", "F ", "QX721", [L("IF", "QX721", what="IAF"), L("TF", "QX720", what="IF", rnp="031")]),
    (F, "APPCH", "R16-Z", "R", "FS", "", [
        L("IF", "QX720"), L("TF", "RW16", what="MAP", over=1, vpa=-3.15, rnp="301", alt=(" ", 290)), L("DF", "NOLDA", missed=1, alt=("+", 4000)),
        L("HM", "NOLDA", turn="R", crs=350, min=1.0, alt=("+", 4000))]),
    (F, "APPCH", "VORA", "V", " C", "", [L("IF", "QX701", what="FAF"), L("CF", "XDB", what="MAP", crs=308, nm=12.0, rec="XDB"), L("DF", "NOLDA", missed=1)]),
    ("XXNB", "APPCH", "R07", "R", "JS", "", [
        L("IF", "NB101", what="both"), L("TF", "NB102", what="FAF", alt=("+", 1700)), L("TF", "RW07", what="MAP", over=1, alt=(" ", 140)),
        L("DF", "XE", missed=1, alt=("+", 2000)), L("HM", "XE", turn="L", crs=251, min=1.0)]),
]
SECTION = {}


def section(i):
    """The section of a point: "EA", "PC", "D ", "DB", "PN", "PG", "PA", "PI"."""
    if not i:
        return "  "
    if i in FIXES:
        return "PC" if FIXES[i][0] else "EA"
    if i in VORS or i in DMES:
        return "D "
    if i in NDBS:
        return "PN" if NDBS[i][0] else "DB"
    return "PG" if i.startswith("RW") else "PI" if i in LOCS else "PA"


def desc(leg, last):
    """The four letters of the waypoint description code."""
    s, i, over = section(leg["fix"]), leg["fix"], leg.get("over")
    one = " " if not i else "V" if s == "D " else "N" if s in ("DB", "PN") else "G" if s == "PG" else "E"
    two = "B" if last and over else "E" if last else "Y" if over else " "
    three = "M" if leg.get("missed") else "S" if leg.get("step") else " "
    four = {"IAF": "A", "IF": "I", "FAF": "F", "MAP": "M", "both": "D", "hold": "C", None: " "}[leg.get("what")]
    return one + two + three + four


def tenths(v, w=4):
    return " " * w if v is None else "%0*d" % (w, round(v * 10))


def altitude(v):
    return "     " if v in (None, 0) else v if isinstance(v, str) else "%05d" % v


def raw(leg, last):
    """The fields that both formats have, as they write them."""
    a = leg.get("alt", (" ",))
    sp = leg.get("spd", (" ", None))
    crs = leg.get("crs")
    return dict(
        fix=leg["fix"], sec=section(leg["fix"]), desc=desc(leg, last), turn=leg.get("turn", " "), rnp=leg.get("rnp", "   "), path=leg["path"],
        tdv="Y" if leg.get("turn") in ("L", "R") and leg["path"] in ("CF", "DF", "VI") else " ", rec=leg.get("rec", ""), rsec=section(leg.get("rec", "")),
        radius="%06d" % round(leg["radius"] * 1000) if "radius" in leg else " " * 6, theta=tenths(leg.get("theta")), rho=tenths(leg.get("rho")),
        crs="%03dT" % crs if leg.get("true") else tenths(crs), dist="T%03d" % round(leg["min"] * 10) if "min" in leg else tenths(leg.get("nm")),
        ac=a[0], a1=altitude(a[1] if len(a) > 1 else None), a2=altitude(a[2] if len(a) > 2 else None), ta=altitude(leg.get("ta")),
        sc=sp[0], sp="   " if sp[1] is None else "%03d" % sp[1], vpa="%04d" % round(leg["vpa"] * 100) if "vpa" in leg else "    ",
        ctr=leg.get("center", ""), csec=section(leg.get("center", "")))


# ---- X-Plane ------------------------------------------------------------------------------


# Airspaces: class, lowest and highest level as in the file, those in feet (None: no rule asks about it, or it is no airspace
# of a class), and the outline: a circle ("C", middle, NM), a part of one ("S", middle, from bearing, to, NM) or corners.
# The variation does not matter here: all bearings are magnetic, and written as true ones.
AIRSPACES = [
    ("C", "GND", "2500 MSL", (0, 2500), ("C", ARP, 12)),
    ("C", "2500ft AMSL", "FL 95", (2500, 9500), ("S", ARP, 183, 3, 32)),
    ("B", "1500 AGL", "UNL", (1595, 100000), ("P", [go(NB, 45, 9), go(NB, 135, 9), go(NB, 225, 9), go(NB, 315, 9)])),
    ("A", "7000 ALT", "FL195", (7000, 19500), ("B", ARP, 93, 63, 45)),
    ("A", "FL 195", "FL 460", None, ("C", ARP, 60)),       # above every rule
    ("D", "SFC", "2000 AGL", None, ("C", NB, 5)),          # there no rule asks about D
    ("CTR", "GND", "1500 AGL", None, ("C", NB, 5)),
    ("R", "GND", "FL 95", None, ("C", ARP, 30)),
    ("C", "GND", "FL 95", None, ("C", go(ARP, 98, 900), 9)), # too far away
]


def openair():
    def at(p):
        def one(v, hemi, w):
            s = round(abs(v) * 36000)
            return "%0*d:%02d:%02d.%d %s" % (w, s // 36000, s // 600 % 60, s // 10 % 60, s % 10, hemi[v < 0])
        return one(p[0], "NS", 2) + " " + one(p[1], "EW", 3)
    t = ["* Invented for the tests of openfsd.\n"]
    for n, (kind, low, high, _, shape) in enumerate(AIRSPACES):
        t.append("\nAC %s\nAN MADE UP %d\nAL %s\nAH %s\n" % (kind, n, low, high))
        if shape[0] == "P":
            t += ["DP %s\n" % at(p) for p in shape[1]]
            continue
        t.append("V X=%s\n" % at(shape[1]))
        if shape[0] == "C":
            t.append("DC %g\n" % shape[2])
        elif shape[0] == "S":  # and back in a straight line
            t.append("V D=+\nDA %g,%g,%g\n" % (shape[4], (shape[2] + VAR) % 360, (shape[3] + VAR) % 360))
        else:  # the other way round, by its two ends
            t.append("V D=-\nDB %s,%s\nDP %s\n" % (at(go(shape[1], shape[3], shape[4])), at(go(shape[1], shape[2], shape[4])), at(shape[1])))
    return "".join(t)


def is_in(p, shape):
    """Not near an edge: there it would depend on how round a circle is."""
    if shape[0] == "P":  # a square on its corner, seen from its middle
        lat = sum(q[0] for q in shape[1]) / 4
        lon = sum(q[1] for q in shape[1]) / 4
        k = math.cos(math.radians(lat))
        half = 9 * math.cos(math.pi / 4)
        y, x = (p[0] - lat) * 60, (p[1] - lon) * 60 * k
        a = math.radians(VAR)
        return max(abs(x * math.cos(a) - y * math.sin(a)), abs(x * math.sin(a) + y * math.cos(a))) < half
    y, x = (p[0] - shape[1][0]) * 60, (p[1] - shape[1][1]) * 60 * math.cos(math.radians(shape[1][0]))
    crs, d = (math.degrees(math.atan2(x, y)) - VAR) % 360, math.hypot(x, y)
    if shape[0] == "C":
        return d < shape[2]
    return d < shape[4] and (crs - shape[2]) % 360 < (shape[3] - shape[2]) % 360


# Where expected.txt says whether they are inside
PROBES = [go(ARP, crs, nm) for nm in (5, 20, 40) for crs in range(20, 380, 45)] + [NB]


def xplane():
    out = {}
    head = "I\n%d Version - data cycle " + CYCLE + ", build 20260101, metadata MadeUp. Invented for the tests of openfsd.\n\n"
    num = lambda p: "%14.9f %14.9f" % p
    t = [head % 1200]
    for i, (a, p, name) in FIXES.items():
        t.append("%s %6s %4s %s 4530263 %s\n" % (num(p), i, a or "ENRT", REGION, name or i))
    out["earth_fix.dat"] = "".join(t) + "99\n"

    t = [head % 1200]
    row = lambda k, p, elev, freq, rng, v, i, a, rest: t.append("%2d %s %6d %8d %5d %13.3f %5s %4s %s %s\n" % (k, num(p), elev, freq, rng, v, i, a or "ENRT", REGION, rest))
    for i, (a, p, khz, name) in NDBS.items():
        row(2, p, 0, khz, 50, 0, i, a, name + " NDB")
    for i, (a, p, khz, dme, elev, name) in VORS.items():
        row(3, p, elev, khz // 10, 130, VAR, i, a, name + (" VOR/DME" if dme else " VOR"))
        if dme:
            row(12, p, elev, khz // 10, 130, 0, i, a, name + " VOR/DME DME")
    for i, (a, p, khz, elev, name) in DMES.items():
        row(13, p, elev, khz // 10, 130, 0, i, a, name + " DME")
    for i, (a, rw, khz, cat, dme, gs) in LOCS.items():
        p, crs = loc_place(i)
        elev = next(r[5] for r in RUNWAYS if r[0] == a and r[1] == rw)
        row(5 if cat == "0" else 4, p, elev, khz // 10, 25, crs * 360 + (crs + VAR) % 360, i, a, rw + " " + LOC_NAME[cat][0])
        if gs:
            row(6, final(rw, -0.17), elev, khz // 10, 10, gs * 100000 + (crs + VAR) % 360, i, a, rw + " GS")
        if dme:
            row(12, p, elev, khz // 10, 25, 0, i, a, "MADE UP DME-ILS")
    for a, rw, crs, p, disp, elev, tch, length in RUNWAYS:
        if tch:
            t.append("16 %s %6d %8d %5.1f %13.3f %5s %4s %s %s WAAS LP\n" % (num(p), elev, 40000 + tch, tch, 300000 + (crs + VAR) % 360, "W" + rw + "A", a, REGION, rw))
    row(8, final("28L", 4), 200, 0, 0, 275, "MM", F, "28L MM")
    out["earth_nav.dat"] = "".join(t) + "99\n"

    t = [head % 1100]
    kind = lambda i: "3" if i in VORS or i in DMES else "2" if i in NDBS else "11"
    for name, pts, pieces in AIRWAYS:
        for a, z, (lo, hi, d) in zip(pts, pts[1:], pieces):
            t.append("%6s %s %2s %6s %s %2s %s %d %3d %3d %s\n" % (a, REGION, kind(a), z, REGION, kind(z), d, 2 if lo >= 24500 else 1, lo // 100, hi // 100, name))
    out["earth_awy.dat"] = "".join(t) + "99\n"

    t = [head % 1140]
    for i, a, crs, turn, minutes, miles, lo, hi, kt in HOLDS:
        t.append("%6s %s %4s %2s %6.1f %4.1f %4.1f %s %6d %6d %4d\n" % (i, REGION, a or "ENRT", kind(i), crs, minutes, miles, turn, lo, hi, kt))
    out["earth_hold.dat"] = "".join(t) + "99\n"

    t = [head % 1150]
    for lat in sorted({k[0] for k in MORA}):
        t.append("%+03d %+04d %s\n" % (lat, -30, " ".join("%03d" % (MORA[(lat, o)] // 100) if (lat, o) in MORA else "UNK" for o in range(-30, 0))))
    out["earth_mora.dat"] = "".join(t) + "99\n"

    t = [head % 1200]
    for i, p, elev, ta, tl, longest, name in AIRPORTS:
        t.append("%4s %s %s %6d C %5d %s %6d %6s\n" % (i, REGION, num(p), elev, longest, "R" if i == "XXNB" else "I", ta or -1, "FL%03d" % (tl // 100) if tl else "-1"))
    out["earth_aptmeta.dat"] = "".join(t) + "99\n"
    out["airspaces/airspace.txt"] = openair()
    out["cycle_info.txt"] = "AIRAC cycle    : %s\nVersion        : 1\nInvented for the tests of openfsd.\n" % CYCLE

    for apt in ("XXDB", "XXNB"):
        t = []
        for a, k, name, rt, q, trans, legs in PROCS:
            if a != apt:
                continue
            for n, leg in enumerate(legs):
                f = raw(leg, n == len(legs) - 1)
                reg = lambda i: REGION if i else "  "
                t.append(k + ":" + ",".join([
                    "%03d" % (10 * n + 10), rt, name.ljust(6), trans.ljust(5), f["fix"].ljust(5), reg(f["fix"]), f["sec"][0], f["sec"][1], f["desc"], f["turn"], f["rnp"],
                    f["path"], f["tdv"], f["rec"].ljust(4), reg(f["rec"]), f["rsec"][0], f["rsec"][1], f["radius"], f["theta"], f["rho"], f["crs"], f["dist"], f["ac"],
                    f["a1"], f["a2"], f["ta"], f["sc"], f["sp"], f["vpa"], "   ", f["ctr"].ljust(5), reg(f["ctr"]), f["csec"][0], f["csec"][1], " ", " ",
                    q[0], q[1]]) + ";\n")
        for a, rw, crs, p, disp, elev, tch, length in RUNWAYS:
            if a == apt:
                t.append("RWY:RW%s,     ,      ,%05d, ,    , ,   ;%s,%s,%04d;\n" % (rw.ljust(3), elev, *dms(p), disp))
        if apt == "XXDB":
            t.append("HSID:010,5,HELI1 ,     ,QUMIX;\nPRDAT:010,I,I28L  ;\n")
        out["CIFP/%s.dat" % apt] = "".join(t)
    return {"xplane/" + k: v for k, v in out.items()}


# ---- ARINC 424 ------------------------------------------------------------------------------


def dms(p):
    def one(v, hemi, w):
        n = round(abs(v) * 360000)
        return hemi[v < 0] + "%0*d%02d%04d" % (w, n // 360000, n // 6000 % 60, n % 6000)
    return one(p[0], "NS", 2), one(p[1], "EW", 3)


def variation(v):
    return "%s%04d" % ("W" if v < 0 else "E", round(abs(v) * 10))


class Records:
    def __init__(self):
        self.t, self.n = [], 0

    def add(self, section, **at):
        """at: c14="..." puts a text at column 14."""
        s = [" "] * 132
        self.n += 1
        at = dict(c1="SXXX", c5=section, c124="%05d" % self.n, c129=CYCLE, **at)
        for k, v in at.items():
            c = int(k[1:]) - 1
            s[c:c + len(v)] = v
        assert len(s) == 132
        self.t.append("".join(s) + "\r\n")


def arinc():
    r = Records()
    r.t.append(("HDR01MADEUPFOR   001P000000000" + " " * 5 + CYCLE + "  01-JAN-202600:00:00  INVENTED FOR THE TESTS OF OPENFSD").ljust(132) + "\r\n")
    for lat in sorted({k[0] for k in MORA}):
        r.add("AS", c14="N%02dW030" % lat, c31="".join("%03d" % (MORA[(lat, o)] // 100) if (lat, o) in MORA else "UNK" for o in range(-30, 0)))
    for i, (a, p, khz, dme, elev, name) in VORS.items():
        la, lo = dms(p)
        r.add("D ", c14=i, c20=REGION, c22="0", c23="%05d" % (khz // 10), c28="VDHW " if dme else "V HW ", c33=la, c42=lo, c52=i if dme else "", c56=la if dme else "",
              c65=lo if dme else "", c75=variation(VAR), c80="%05d" % elev, c94=name)
    for i, (a, p, khz, elev, name) in DMES.items():
        la, lo = dms(p)
        r.add("D ", c14=i, c20=REGION, c22="0", c23="%05d" % (khz // 10), c28=" DHW ", c52=i, c56=la, c65=lo, c75=variation(0), c80="%05d" % elev, c94=name)
    for i, (a, rw, khz, cat, dme, gs) in LOCS.items():
        if dme:
            la, lo = dms(loc_place(i)[0])
            elev = next(x[5] for x in RUNWAYS if x[0] == a and x[1] == rw)
            r.add("D ", c7=a + REGION, c14=i, c20=REGION, c22="0", c23="%05d" % (khz // 10), c28=" ITWN", c52=i, c56=la, c65=lo, c75=variation(VAR), c80="%05d" % elev, c94="MADE UP")
    beacon = lambda s, i, v, **k: r.add(s, c14=i, c20=REGION, c22="0", c23="%05d" % (v[2] * 10), c28="HO  B", c33=dms(v[1])[0], c42=dms(v[1])[1], c75=variation(VAR), c94=v[3], **k)
    point = lambda s, i, v, **k: r.add(s, c14=i, c20=REGION, c22="0", c27="W", c33=dms(v[1])[0], c42=dms(v[1])[1], c75=variation(VAR), c99=v[2] or i, **k)
    for i, v in NDBS.items():
        if not v[0]:
            beacon("DB", i, v)
    for i, v in FIXES.items():
        if not v[0]:
            point("EA", i, v, c7="ENRT")
    for i, a, crs, turn, minutes, miles, lo, hi, kt in HOLDS:
        r.add("EP", c7=a or "ENRT", c28="00", c30=i, c35=REGION, c37=section(i), c39="0", c40=tenths(crs), c44=turn, c45="%03d" % (miles * 10) if miles else "   ",
              c48="%02d" % (minutes * 10) if minutes else "  ", c50=altitude(lo), c55=altitude(hi), c60="%03d" % kt if kt else "")
    for name, pts, pieces in AIRWAYS:
        for n, i in enumerate(pts):
            lo, hi, d = pieces[n] if n < len(pieces) else (0, 0, "N")
            r.add("ER", c14=name, c26="%04d" % (10 * n + 10), c30=i, c35=REGION, c37=section(i), c39="0", c40=("V" if section(i) == "D " else "E") + ("E" if n == len(pts) - 1 else " "),
                  c45="O", c46="H" if lo >= 24500 else "L", c47=" " if d == "N" else d, c84=altitude(lo), c94=altitude(hi))
    for apt, p, elev, ta, tl, longest, name in AIRPORTS:
        at = dict(c7=apt + REGION)
        la, lo = dms(p)
        r.add("P ", c13="A", c14="XDB", c22="0", c28="%03d" % (longest // 100), c31="Y", c33=la, c42=lo, c52=variation(VAR), c57="%05d" % elev, c71=altitude(ta), c76=altitude(tl), c94=name, **at)
        for i, v in FIXES.items():
            if v[0] == apt:
                point("P ", i, v, c13="C", **at)
        for i, v in NDBS.items():
            if v[0] == apt:
                beacon("PN", i, v, **at)
        for kind, letter in (("SID", "D"), ("STAR", "E"), ("APPCH", "F")):
            for a, k, name, rt, q, trans, legs in PROCS:
                if a != apt or k != kind:
                    continue
                for n, leg in enumerate(legs):
                    f = raw(leg, n == len(legs) - 1)
                    reg = lambda i: REGION if i else "  "
                    c = dict(c13=letter, c14=name, c20=rt, c21=trans, c27="%03d" % (10 * n + 10), c30=f["fix"], c35=reg(f["fix"]), c37=f["sec"], **at)
                    more = n == 0 and rt == "I"
                    r.add("P ", c39="1" if more else "0", c40=f["desc"], c44=f["turn"], c45=f["rnp"], c48=f["path"], c50=f["tdv"], c51=f["rec"], c55=reg(f["rec"]), c57=f["radius"],
                          c63=f["theta"], c67=f["rho"], c71=f["crs"], c75=f["dist"], c79=f["rsec"], c83=f["ac"], c85=f["a1"], c90=f["a2"], c95=f["ta"], c100=f["sp"], c103=f["vpa"],
                          c107=f["ctr"], c113=reg(f["ctr"]), c115=f["csec"], c118=f["sc"], c119=q, **c)
                    if more:  # what goes on in a second record is nothing of the leg's
                        r.add("P ", c39="2", c40="W", c48="ZZ", **c)
        for a, rw, crs, p, disp, elev, tch, length in RUNWAYS:
            if a == apt:
                la, lo = dms(p)
                r.add("P ", c13="G", c14="RW" + rw, c22="0", c23="%05d" % length, c28=tenths(crs), c33=la, c42=lo, c67="%05d" % elev, c72="%04d" % disp, c76="%02d" % tch if tch else "", **at)
        for i, (a, rw, khz, cat, dme, gs) in LOCS.items():
            if a == apt:
                p, crs = loc_place(i)
                la, lo = dms(p)
                elev = next(x[5] for x in RUNWAYS if x[0] == a and x[1] == rw)
                r.add("P ", c13="I", c14=i, c18=cat, c22="0", c23="%05d" % (khz // 10), c28="RW" + rw, c33=la, c42=lo, c52=tenths(crs), c88="%03d" % (gs * 100) if gs else "",
                      c91=variation(VAR), c98="%05d" % elev, **at)
        if apt == "XXDB":
            r.add("P ", c13="V", c14="TWR", **at)  # its frequencies: passed over
    r.add("UC", c7=REGION, c14="MADE UP CTA")
    return {"arinc424.txt": "".join(r.t)}


# ---- what it all means ---------------------------------------------------------------------------

KINDS = {"EA": 1, "PC": 1, "D ": 2, "DB": 4, "PN": 4, "PI": 5, "PA": 7, "PG": 8}
MEANS = {  # an altitude's code: what it is with one or two altitudes
    " ": "at", "@": "at", "X": "at", "+": "above", "V": "above", "-": "below", "Y": "below", "B": "between", "C": "second", "G": "glide at", "I": "glide at",
    "H": "glide above", "J": "glide above"}


def feet(v):
    return int(v[2:]) * 100 if isinstance(v, str) else v


def said(alt):
    if not alt:
        return "- 0 0"
    code, one, two = alt[0], feet(alt[1]), feet(alt[2]) if len(alt) > 2 else 0
    m = MEANS[code]
    if m == "between":
        return "between %d %d" % (max(one, two), min(one, two))
    if m == "second":
        return "above %d 0" % two
    if m.startswith("glide"):
        return "glide %d %d" % (one, two) if two else "%s %d 0" % (m.split()[1], one)
    return "%s %d 0" % (m, one)


def expected():
    out = ["about %s 2026-01-22 2026-02-18" % CYCLE]
    pts = []
    for i, (a, p, name) in FIXES.items():
        pts.append((i, 1, a, p, "", name))
    for i, (a, p, khz, dme, elev, name) in VORS.items():
        pts.append((i, 2, a, p, "%d dme%d var%.1f elev%d" % (khz, dme, VAR, elev), name))
    for i, (a, p, khz, elev, name) in DMES.items():
        pts.append((i, 3, a, p, "%d dme1 elev%d" % (khz, elev), name))
    for i, (a, p, khz, name) in NDBS.items():
        pts.append((i, 4, a, p, "%d" % khz, name))
    for i, (a, rw, khz, cat, dme, gs) in LOCS.items():
        p, crs = loc_place(i)
        elev = next(x[5] for x in RUNWAYS if x[0] == a and x[1] == rw)
        pts.append((i, 5, a, p, "%d dme%d crs%.1f var%.1f gs%.2f elev%d" % (khz, dme, crs, VAR, gs, elev), rw + " " + LOC_NAME[cat][1]))
        if dme:
            pts.append((i, 3, a, p, "%d dme1 elev%d" % (khz, elev), "MADE UP"))
    for i, p, elev, ta, tl, longest, name in AIRPORTS:
        if i != "XXFA":
            pts.append((i, 7, "", p, "elev%d ta%d tl%d" % (elev, ta, tl), ""))
    for a, rw, crs, p, disp, elev, tch, length in RUNWAYS:
        pts.append((rw, 8, a, p, "true%d elev%d tch%d length%d" % (crs + VAR, elev, tch, length), ""))
    for i, k, a, p, more, name in sorted(pts, key=lambda v: (v[0], v[1], v[2])):
        out.append(" ".join(("point %s %d %s %.5f %.5f %s |%s" % (i, k, a or "-", p[0], p[1], more or "-", name)).split(" ")))
    for name, line, pieces in sorted(AIRWAYS):
        t = "airway " + name
        for n, i in enumerate(line):
            lo, hi, d = pieces[n] if n < len(pieces) else (0, 0, "N")
            t += " %s %d %d %d" % (i, lo, hi, "NFB".index(d)) if n < len(pieces) else " " + i + " end"
        out.append(t)
    for i, a, crs, turn, minutes, miles, lo, hi, kt in sorted(HOLDS):
        out.append("hold %s %.1f %s %.1f %.1f %d %d %d" % (i, crs, turn, minutes, miles, lo, hi, kt))
    for (la, lo), ft in sorted(MORA.items()):
        out.append("mora %d %d %d" % (la, lo, ft))
    parts = {"SID": {"1": 1, "4": 1, "2": 2, "5": 2, "3": 3, "6": 3}, "STAR": {"1": 3, "4": 3, "2": 2, "5": 2, "3": 1, "6": 1}}
    routes = []
    for a, k, name, rt, q, trans, legs in PROCS:
        if rt == "0" or q[1] == "H" or rt == "Z":
            continue
        typ, rwy, part = "-", "", 0
        if k == "APPCH":
            part = 4 if rt == "A" else 5
            typ = next(x[3] for x in PROCS if x[0] == a and x[2] == name and x[3] not in "AZ")
            typ = "H" if typ == "R" and q[0] == "F" else typ
            rwy = "" if name.startswith("VOR") else name[1:].split("-")[0]
            legs = legs + [dict(z, missed=n == 0) for x in PROCS if x[0] == a and x[2] == name and x[3] == "Z" and rt != "A" for n, z in enumerate(x[6])]
        else:
            part = parts[k][rt]
        trans = trans[2:] if trans.startswith("RW") else trans
        routes.append((a, ["SID", "STAR", "APPCH"].index(k) + 1, name, part, trans, typ, rwy, legs))
    for a, k, name, part, trans, typ, rwy, legs in sorted(routes, key=lambda v: v[:5]):
        out.append("route %s %d %s %d %s type%s runway%s" % (a, k, name, part, trans or "-", typ, rwy or "-"))
        for leg in legs:
            what = leg.get("what")
            flags = [n for n, on in (("over", leg.get("over")), ("iaf", what in ("IAF", "both", "hold")), ("if", what in ("IF", "both")), ("faf", what == "FAF"),
                                     ("map", what == "MAP"), ("missed", leg.get("missed")), ("true", leg.get("true")), ("step", leg.get("step"))) if on]
            pt = lambda i: "-" if not i else (i[2:] if i.startswith("RW") else i) + "/%d" % (3 if i in DMES else KINDS[section(i)])
            sp = leg.get("spd")
            rnp = leg.get("rnp")
            opt = lambda v, f: f % v if v is not None else "-"
            out.append("  %s %s rec %s %s %s center %s %.1f turn%s crs %s dist %s alt %s spd %s vpa %.2f rnp %.3f %s" % (
                leg["path"], pt(leg["fix"]), pt(leg.get("rec")), opt(leg.get("theta"), "%.1f"), opt(leg.get("rho"), "%.1f"),
                pt(leg.get("center")), leg.get("radius", 0), leg.get("turn", "-").replace("E", "-"), opt(leg.get("crs"), "%.1f"),
                "%.1fmin" % leg["min"] if "min" in leg else opt(leg.get("nm"), "%.1f"), said(leg.get("alt")),
                "-" if sp is None else {"-": "most", "+": "least", " ": "at"}[sp[0]] + " %d" % sp[1], leg.get("vpa", 0),
                int(rnp[:2]) / 10 ** int(rnp[2]) if rnp else 0, ",".join(flags) or "-"))
    for kind, low, _, ft, shape in sorted((a for a in AIRSPACES if a[3] is not None), key=lambda a: (a[0], a[1] == "GND", a[3])):
        out.append("space %s %s %d %d %s" % (kind, "ground" if low == "GND" else "above", ft[0], ft[1], "".join("01"[is_in(p, shape)] for p in PROBES)))
    return {"expected.txt": "\n".join(out) + "\n"}


def main():
    files = {**xplane(), **arinc(), **expected()}
    bad = 0
    for name, text in files.items():
        path, data = os.path.join(HERE, name), text.encode("ascii")
        old = open(path, "rb").read() if os.path.exists(path) else None
        if old == data:
            continue
        if "--check" in sys.argv:
            print("would change: " + name)
            bad = 1
            continue
        os.makedirs(os.path.dirname(path), exist_ok=True)
        with open(path, "wb") as f:
            f.write(data)
        print("written: " + name)
    return bad


if __name__ == "__main__":
    sys.exit(main())
