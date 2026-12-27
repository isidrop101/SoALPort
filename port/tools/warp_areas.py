#!/usr/bin/env python3
"""warp_areas.py -- the area names that SOA_WARP / F2 (port/sdk/warp.c) accept, from the table of the game's debug stage
select (fldStageNames).

usage: python3 port/tools/warp_areas.py [--write]      --write: into .reports/warp_areas.tsv, else to the screen

It lists what that screen names; an area may still be missing on the disc.  name_en is a translation by hand
(STAGE_EN in tools/gamedata/chests.py, per stage, not per letter).  Needs $SOAL_TOOLS."""
import os
import sys

HERE = os.path.dirname(os.path.abspath(__file__))
import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
sys.path.insert(0, os.path.join(soapaths.need_tools(), "tools", "gamedata"))
sys.path.insert(0, os.path.join(ROOT, "tools"))
import chests  # noqa: E402


def main():
    d = chests.Dol(chests.DOL)
    ex, _ = chests.stage_names(d)
    lines = ["area\tname_jp\tname_en"]
    for (s, l), n in sorted(ex.items()):
        lines.append("me%03d%s\t%s\t%s" % (s, l, n, chests.STAGE_EN.get(s, "")))
    text = "\n".join(lines) + "\n"
    if "--write" in sys.argv:
        with open(soapaths.report("warp_areas.tsv"), "w", encoding="utf-8") as f:
            f.write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
