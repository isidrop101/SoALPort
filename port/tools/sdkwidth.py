#!/usr/bin/env python3
"""sdkwidth: GC SDK structs whose size or layout differs between the game's headers and Aurora's.

The game declares its SDK structs in include/dolphin/*.h with the GC layout; the PC port links Aurora, which
declares the same-named structs in its own headers (wider on the host, or with extra members).  A game record that
EMBEDS such a struct, or a struct ARRAY the game hands to an Aurora entry point (PADRead(PADStatus[4]),
DVDOpen(&DVDFileInfo), CARDGetStatus(.., &CARDStat), GXInitTexObj(&GXTexObj, ...)), is then read with the wrong stride or
overrun by the native side.

For every struct name defined in BOTH header sets (game: include/ + port/include/, host x86_64;
Aurora: $AURORA/include, host x86_64) the tool compares sizeof and the offset of every same-named
member, and with --users lists the game-source sites (file:line) that declare a variable, member or
array of that type, or take its address into a call -- the places to check by hand.

The Aurora side MUST be parsed with -DTARGET_PC=1, as Aurora itself is built: dolphin/types.h then makes s32/u32 32-bit.
Without it s32 is `long` (8 bytes) and every struct of s32 members looks twice as wide.  See SHIMMED below for the
genuine mismatches.

Limits:
  - a struct that only the game's own code touches is harmless: the tool does not know what reaches Aurora;
  - not seen: structs the game declares under another name, or defines in a .c file;
  - opaque structs Aurora keeps private are printed as "game only";
  - src/dolphin, src/metrowerks, src/musyx are replaced by Aurora / MusyX in the PC build; --users skips them;
  - a same-size struct can hold different things (GXTexObj is an opaque blob here and a real struct there).
usage: sdkwidth.py [--aurora DIR] [--users] [--all]
"""
import argparse
import pathlib
import re
import subprocess
import sys
import os

HERE = pathlib.Path(__file__).resolve().parent
import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(HERE))
import portsrc  # noqa: E402

LINE = re.compile(r"^\s*(\d+)(?::\d+-\d+)? \|( +)(.*\S)\s*$")
SIZE = re.compile(r"\[sizeof=(\d+)")
GAME_HDRS = ["pad", "dvd", "card", "os", "gx", "mtx", "vi", "ai", "ar", "arq"]
TMP = pathlib.Path(os.environ.get("SDKWIDTH_TMP", "/tmp"))


def dump(src, flags):
    p = TMP / ("sdkwidth_%d.c" % os.getpid())
    p.write_text(src)
    out = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete",
                          "-target", "x86_64-linux-gnu"] + flags + [str(p)], capture_output=True, text=True).stdout
    p.unlink()
    recs, cur = {}, None
    for ln in out.splitlines():
        if ln.startswith("*** Dumping AST Record Layout"):
            cur = None
            continue
        m = LINE.match(ln)
        if m:
            off, ind, body = int(m.group(1)), len(m.group(2)), m.group(3)
            if ind == 1:
                name = body.split()[-1]
                cur = None if ("(unnamed" in body or name in recs) else {"m": {}, "size": None}
                if cur is not None:
                    recs[name] = cur
            elif ind == 3 and cur is not None:
                t = body.split()
                cur["m"][t[-1]] = (off, " ".join(t[:-1]))
            continue
        m = SIZE.search(ln)
        if m and cur is not None and cur["size"] is None:
            cur["size"] = int(m.group(1))
    return recs


# Genuine mismatches and why each is harmless.  The tool prints this beside the DIFFERS line so the
# report stays true; a name missing from here is [UNHANDLED] and makes the exit code 1.
SHIMMED = {
    "PADStatus": "shimmed: port/sdk/pad_input.c __wrap_PADRead/__wrap_PADClampCircle convert to the GC 12-byte record",
    "CARDControl": "not shared: the game's CARDControl lives in src/dolphin/card, which the PC build does not link (Aurora implements CARD)",
    "OSFontHeader": "not written by Aurora: OSLoadFont/OSGetFontEncode are port stubs (port/sdk/os_extra.c)",
}


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--aurora", default=os.environ.get("AURORA_SRC", str(soapaths.WORK / "build-us/_deps/aurora-src")))
    ap.add_argument("--users", action="store_true")
    ap.add_argument("--all", action="store_true", help="also print same-size structs")
    a = ap.parse_args()
    aur = pathlib.Path(a.aurora) / "include"
    game = dump("".join('#include "dolphin/%s.h"\n' % h for h in GAME_HDRS), portsrc.game_cflags(ROOT))
    auro = dump('#include <stdint.h>\n#include "dolphin/dolphin.h"\n', ["-I", str(aur), "-include", "stdint.h", "-DTARGET_PC=1"])
    bad = []
    for n in sorted(set(game) & set(auro)):
        g, o = game[n], auro[n]
        if g["size"] is None or o["size"] is None:
            continue
        diff = []
        if g["size"] != o["size"]:
            diff.append("sizeof game %d vs aurora %d" % (g["size"], o["size"]))
        for mn, (off, t) in g["m"].items():
            if mn in o["m"] and o["m"][mn][0] != off:
                diff.append("%s: game +0x%X vs aurora +0x%X" % (mn, off, o["m"][mn][0]))
        if diff:
            bad.append((n, diff))
            key = n.split()[-1]
            print("%s: DIFFERS: %s  [%s]" % (n, "; ".join(diff[:4]), SHIMMED.get(key, "UNHANDLED")))
        elif a.all:
            print("%s: same (%d)" % (n, g["size"]))
    print("game only (opaque or renamed in Aurora): %s" % ", ".join(sorted(n for n in set(game) - set(auro) if n[0:6] == "struct" or n[:2] in ("GX", "OS", "DV", "CA", "PA"))[:40]), file=sys.stderr)
    if a.users and bad:
        names = [n.split()[-1] for n, _ in bad]
        pat = re.compile(r"\b(%s)\b" % "|".join(map(re.escape, names)))
        # data symbols (port/data/types.tsv: addr, sym, section, GC size, type): a GC-sized buffer
        # that an Aurora call fills at ITS sizeof
        asz = {n.split()[-1]: auro[n]["size"] for n, _ in bad}
        tsv = soapaths.PORT / "data" / "types.tsv"
        if tsv.exists():
            for ln in tsv.read_text().splitlines():
                c = ln.split("\t")
                if len(c) > 4 and c[4] in asz:
                    print("  data %s %s %s: GC size %s, Aurora sizeof(%s) = %d" % (c[0], c[1], c[2], c[3], c[4], asz[c[4]]))
        # src/dolphin, src/metrowerks and src/musyx are the decompiled SDK: the PC build replaces them with Aurora / MusyX
        for p in sorted(soapaths.glob("src/game/**/*.c")) + sorted(soapaths.glob("include/game/**/*.h")):
            for i, ln in enumerate(p.read_text(errors="replace").splitlines(), 1):
                m = pat.search(ln)
                if m and not ln.lstrip().startswith(("//", "/*", "*")) and "typedef" not in ln:
                    print("  %s:%d: %s" % (soapaths.rel(p), i, ln.strip()[:100]))
    sys.exit(1 if [n for n, _ in bad if n.split()[-1] not in SHIMMED] else 0)


if __name__ == "__main__":
    main()
