#!/usr/bin/env python3
"""trackgen.py -- the collectible tracker's and the loot window's tables for the PC port (port/sdk/tracker.cpp).

    python3 port/tools/trackgen.py --out <build>/gen/tracker_data.c     # CMake runs this at build time
    python3 port/tools/trackgen.py --list                                 # per-zone totals, for checking

Joins the tables of $SOAL_TOOLS; without it every table comes out empty.
  - zones:    docs/data/zones.json (tools/gamedata/zones.py): zone -> its areas.  The first zone that lists an area owns it.
  - chests:   docs/data/chests.tsv (chests.py): flag 0x800 + n set = opened; areas = a<stage><variant> for every variant
              (the `also` column, a second placement, is not counted).
  - moonfish: docs/data/moonfish.tsv (collectibles.py): one row per map variant, the absolute flag set = caught;
              one fish = one flag per zone (the rows of one fish in several variants are deduped).
  - chams:    docs/data/chams.tsv (collectibles.py): scptChamGet sets 0xA00 + n; area = the script's map (me103b -> a103b);
              deduped by flag per zone.
  - loot:     docs/data/area_loot.tsv (tools/gamedata/arealoot.py): the random encounters' drop tables per field area
              (merged per zone, like the collectibles) and per world-map table (band*15 + region - 1, fldEncountSelect).
              One row per (zone or world-map table, item, enemy), the highest % kept.  Bosses / scripted fights are not in it.
              Class: 0 equipment (weapon / armor / accessory ids < 240), 1 consumable, 2 rare (RARE below: what no shop
              sells, and the key items).
  - discoveries: docs/data/discoveries.tsv (index, deadline = the StoryProgress `point`: found when the progress is
              already > point = "late") x notes/discovery_gates.tsv (hand: log slot, gate, sky, Legends-only) x
              notes/discovery_gate_flags.tsv (hand: gate -> the story flag that opens it) x docs/data/guide.json
              milestones (StoryProgress {flag, value} x 20).
A zone name that is not ASCII becomes "[unnamed] aNNN" (ImGui's font has no kana).  The output goes to the build dir only.
Not in the tables: a chest placed only through `also`, a cham given without a constant script call site.
"""
import argparse
import csv
import json
import os
import sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
DATA = os.path.join(soapaths.TOOLS or "", "docs", "data")
KIND_CHEST, KIND_MOONFISH, KIND_CHAM = 0, 1, 2
CLS_EQUIP, CLS_ITEM, CLS_RARE = 0, 1, 2
# the rare consumables: 240 + the index in items.tsv
RARE = {240 + i for i in (6, 7, 8, 15, 16, 17, 18, 19, 20, 21, 22, 23, 24, 25, 26, 43, 44, 49, 50, 51, 53, 59, 60, 61, 65)}
WM_REGIONS = 15


def item_class(item):
    if item < 240:
        return CLS_EQUIP
    if item >= 320:
        return CLS_RARE
    return CLS_RARE if item in RARE else CLS_ITEM


def tsv(name):
    with open(os.path.join(DATA, name + ".tsv"), encoding="utf-8") as f:
        rows = [[c.strip() for c in r] for r in csv.reader(f, delimiter="\t")]
    return [dict(zip(rows[0], r)) for r in rows[1:] if r]


def build():
    with open(os.path.join(DATA, "zones.json"), encoding="utf-8") as f:
        zj = json.load(f)
    zones, area_zone = [], {}
    for z in zj["zones"]:
        if z.get("kind") == "debug":
            continue
        zi = len(zones)
        name = z["zone"]
        if not name.isascii():
            name = "[unnamed] " + (z["areas"][0][:4] if z["areas"] else "")
        zones.append(name)
        for a in z["areas"]:
            area_zone.setdefault(a, zi)
    items, seen = [], set()

    def add(zi, kind, flag, label, area):
        key = (zi, kind, flag)
        if key in seen:
            return
        seen.add(key)
        items.append((zi, kind, flag, label, area))

    for c in tsv("chests"):
        areas = ["a%s%s" % (c["stage"], v) for v in c["variants"]]
        for a in areas:
            if a in area_zone:
                add(area_zone[a], KIND_CHEST, int(c["flag"]), c["contents"], areas[0])
    for m in tsv("moonfish"):
        if m["map"] in area_zone:
            add(area_zone[m["map"]], KIND_MOONFISH, int(m["flag"]), "Moonfish", m["map"])
    for c in tsv("chams"):
        s = c["script"]
        a = "a" + s[2:] if s.startswith("me") else ""
        if a in area_zone:
            add(area_zone[a], KIND_CHAM, int(c["flag"]), c["item"] or "Cham", a)
    items.sort(key=lambda t: (t[0], t[1], t[4], t[2]))
    return zones, area_zone, items


def build_loot(area_zone):
    """[(zone, wm, item, pct, count, class, enemy, item_name)]: zone = -1 for a world-map row, wm = -1 for a field row."""
    best = {}
    for r in tsv("area_loot"):
        m = r["map"]
        if m.startswith("wm"):
            band, region = (int(x) for x in m[2:].split("."))
            zone, wm = -1, band * WM_REGIONS + region - 1
        elif m in area_zone:
            zone, wm = area_zone[m], -1
        else:
            continue
        enemy = r["enemy"] if r["enemy"].isascii() and r["enemy"] else "[unnamed] #%s" % r["enemy_id"]
        item, pct, count = int(r["item"]), int(r["pct"]), int(r["count"])
        key = (zone, wm, item, enemy)
        if key not in best or best[key][3] < pct:
            best[key] = (zone, wm, item, pct, count, item_class(item), enemy, r["item_name"])
    return sorted(best.values(), key=lambda t: (t[0], t[1], t[5], t[2], -t[3], t[6]))


def notes_tsv(name):
    path = os.path.join(soapaths.TOOLS or "", "notes", name + ".tsv")
    with open(path, encoding="utf-8") as f:
        lines = [ln.rstrip("\n") for ln in f if ln.strip() and not ln.startswith("#")]
    head = lines[0].split("\t")
    return [dict(zip(head, ln.split("\t") + [""] * len(head))) for ln in lines[1:]]


def build_disc():
    """([(index, log, gate, deadline, gc, name, sky)], [gate flag x 24 (index = gate)], [milestone flag x 20])"""
    dl = {int(r["index"]): int(r["deadline"]) for r in tsv("discoveries")}
    rows = []
    for r in notes_tsv("discovery_gates"):
        i = int(r["index"])
        rows.append((i, int(r["log"]), int(r["gate"]), dl.get(i, 20), 1 if r["gc"] else 0, r["name"], r["sky"]))
    gates = [-1] * 24
    for r in notes_tsv("discovery_gate_flags"):
        gates[int(r["gate"])] = int(r["flag"])
    with open(os.path.join(DATA, "guide.json"), encoding="utf-8") as f:
        ms = sorted(json.load(f)["milestones"], key=lambda m: m["value"])
    return sorted(rows, key=lambda t: t[1]), gates, [m["flag"] for m in ms]


def cstr(s):
    return '"' + s.replace("\\", "\\\\").replace('"', '\\"').encode("ascii", "replace").decode() + '"'


def emit(path, zones, area_zone, items, loot, disc):
    out = ["/* GENERATED by port/tools/trackgen.py from docs/data (zones.json, chests/moonfish/chams/area_loot.tsv): do not edit. */",
           '#include "tracker_data.h"', "",
           "const char* const soa_trk_zone_name[] = {"]
    out += ["    %s," % cstr(z) for z in zones]
    out += ["};", "const int soa_trk_zone_n = %d;" % len(zones), "",
            "const SoaTrkArea soa_trk_area[] = {"]
    for a, zi in sorted(area_zone.items()):
        if len(a) == 5 and a[1:4].isdigit():
            out.append("    {%d, '%s', %d}," % (int(a[1:4]), a[4], zi))
    out += ["};", "const int soa_trk_area_n = sizeof soa_trk_area / sizeof soa_trk_area[0];", "",
            "const SoaTrkItem soa_trk_item[] = {"]
    out += ["    {%d, %d, %d, %s, %s}," % (zi, k, fl, cstr(lb), cstr(ar)) for zi, k, fl, lb, ar in items]
    out += ["};", "const int soa_trk_item_n = sizeof soa_trk_item / sizeof soa_trk_item[0];", "",
            "const SoaTrkLoot soa_trk_loot[] = {"]
    out += ["    {%d, %d, %d, %d, %d, %d, %s, %s}," % (z, w, it, pc, cn, cl, cstr(en), cstr(nm))
            for z, w, it, pc, cn, cl, en, nm in loot]
    out += ["};", "const int soa_trk_loot_n = sizeof soa_trk_loot / sizeof soa_trk_loot[0];", ""]
    drows, gates, miles = disc
    out += ["const SoaTrkDisc soa_trk_disc[] = {"]
    out += ["    {%d, %d, %d, %d, %d, %s, %s}," % (i, lg, g, d, gc, cstr(nm), cstr(sky)) for i, lg, g, d, gc, nm, sky in drows]
    out += ["};", "const int soa_trk_disc_n = sizeof soa_trk_disc / sizeof soa_trk_disc[0];",
            "const int soa_trk_gate_flag[24] = {%s};" % ", ".join(str(g) for g in gates),
            "const int soa_trk_milestone_flag[20] = {%s};" % ", ".join(str(m) for m in miles), ""]
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="ascii") as f:
        f.write("\n".join(out))


def emit_empty(path):
    """Without $SOAL_TOOLS: every table empty (one row of zeros, count 0)."""
    out = ['#include "tracker_data.h"', "const char* const soa_trk_zone_name[] = {0};", "const int soa_trk_zone_n = 0;"]
    for typ, name in (("Area", "area"), ("Item", "item"), ("Loot", "loot"), ("Disc", "disc")):
        out += ["const SoaTrk%s soa_trk_%s[1];" % (typ, name), "const int soa_trk_%s_n = 0;" % name]
    out += ["const int soa_trk_gate_flag[24];", "const int soa_trk_milestone_flag[20];", ""]
    os.makedirs(os.path.dirname(os.path.abspath(path)), exist_ok=True)
    with open(path, "w", encoding="ascii") as f:
        f.write("\n".join(out))


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--out")
    ap.add_argument("--list", action="store_true")
    a = ap.parse_args()
    if soapaths.TOOLS is None:
        if a.out:
            emit_empty(a.out)
        print("trackgen: no $SOAL_TOOLS: empty tables")
        return 0
    zones, area_zone, items = build()
    loot = build_loot(area_zone)
    disc = build_disc()
    if a.list:
        for zi, z in enumerate(zones):
            n = [sum(1 for t in items if t[0] == zi and t[1] == k) for k in range(3)]
            nl = len({t[2] for t in loot if t[0] == zi})
            if any(n) or nl:
                print("%-22s chests %2d  moonfish %d  chams %d  loot items %d" % (z, *n, nl))
        print("world map: %d tables, %d loot rows" % (len({t[1] for t in loot if t[1] >= 0}), sum(1 for t in loot if t[1] >= 0)))
    if a.out:
        emit(a.out, zones, area_zone, items, loot, disc)
        print("trackgen: %d zones, %d areas, %d collectibles, %d loot rows -> %s" % (
            len(zones), len(area_zone), len(items), len(loot), a.out))
    return 0


if __name__ == "__main__":
    sys.exit(main())
