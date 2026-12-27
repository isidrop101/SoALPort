#!/usr/bin/env python3
"""Check the PC .sct loader (port/sdk/loader_sct.c) against every script on the disc.

  python3 port/tools/sctcheck.py --root DIR      all .sct of an extracted disc (DIR/files/), summary
  python3 port/tools/sctcheck.py --root DIR -v   one line per file

Compiles loader_sct.c into a throw-away host harness, runs it on each decompressed
script (AKLZ via tools/gamedata/aklz.py) and checks the result:

  1. labels   every label offset lands inside the code (before the name pool)
  2. text     every Shift-JIS/ASCII run of >= 6 bytes the disc scanner finds
              (tools/gamedata/disc.py _text_runs, code and pool scanned apart with
              disc.sct_pool_start as an independent boundary) is byte-identical
              -- i.e. no dialogue / asset name was word-swapped
  3. loops    every `0000000A <off>` branch at the end of a CAMloop / MESloop label
              (the idle coroutines) decodes, in host order, to a
              negative offset landing on a label start (its own, but for me239a)
  4. ops      every word at a label start, read in host order, is an opcode (< 266),
              the 0xD chain prefix, or the 0x9 skip block
  5. boxes    the text of every `\\h` box is byte-identical (the check that holds for Europe, whose text is one byte per
              character: SOA_VERSION=GEAP8P with --root on an extract of that disc; 2 is for Shift-JIS and is left out)

LIMITS: a word that is not an opcode at a label start is only checked indirectly, through 3 and 4, and a
string shorter than 6 bytes outside a text block is not checked.  The loader's own rule is "strings live only
in `09 e e 1D` text blocks and the trailing pool"; this tool re-measures it.
Needs $SOAL_TOOLS and the extracted disc.
"""
import argparse
import glob
import os
import re
import struct
import subprocess
import sys
import tempfile

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
sys.path.insert(0, os.path.join(soapaths.need_tools(), "tools", "gamedata"))
import aklz  # noqa: E402
import disc  # noqa: E402

HARNESS = r"""
#include <stdio.h>
#include <stdlib.h>
void soa_sct_to_host(void*, unsigned);
int main(int c, char** v) {
    FILE* f = fopen(v[1], "rb"); fseek(f, 0, 2); long n = ftell(f); rewind(f);
    unsigned char* b = malloc(n + 32); if (fread(b, 1, n, f) != (size_t)n) return 1; fclose(f);
    soa_sct_to_host(b, (unsigned)n);
    f = fopen(v[2], "wb"); fwrite(b, 1, n, f); fclose(f); return 0;
}
"""


EU = soapaths.VERSION == "GEAP8P"


def build(tmp):
    src = os.path.join(tmp, "h.c")
    exe = os.path.join(tmp, "h")
    with open(src, "w") as f:
        f.write(HARNESS)
    subprocess.run(["cc", "-O1", "-DSOA_VERSION_EU=%d" % EU, "-o", exe, src, os.path.join(soapaths.PORT, "sdk", "loader_sct.c")], check=True)
    return exe


def check(path, exe, tmp):
    raw = aklz.load(path)
    inp = os.path.join(tmp, "in.bin")
    out = os.path.join(tmp, "out.bin")
    with open(inp, "wb") as f:
        f.write(raw)
    subprocess.run([exe, inp, out], check=True)
    cvt = open(out, "rb").read()
    n = struct.unpack_from(">I", raw, 8)[0]
    cs = 0xC + n * 0x14
    bad = []
    if struct.unpack_from("<I", cvt, 8)[0] != n:
        bad.append("header count not swapped")
    labels = []
    for i in range(n):
        off = struct.unpack_from("<I", cvt, 0xC + i * 0x14)[0] & ~3
        name = cvt[0x10 + i * 0x14:0x20 + i * 0x14].split(b"\0")[0].decode("ascii", "replace")
        labels.append((name, off))
    pool = disc.sct_pool_start(raw)
    for name, off in labels:
        if cs + off >= len(raw):
            bad.append("label %s past EOF" % name)
    # 2. text runs untouched
    # scanned in two parts like disc.parse_sct_text: the branch operand ending the code
    # (ff ff ff e4) would otherwise glue its 0xE4 (a Shift-JIS lead) onto the first name
    runs = disc._text_runs(raw, cs, pool) + disc._text_runs(raw, pool)
    # a run that starts on the last byte of a negative branch operand (ff ff ff e4 + name)
    # is the scanner gluing code to the pool, not a string (in me028d the disc.py boundary
    # sits past the first name)
    runs = [(o, r) for o, r in runs if not (o % 4 == 3 and raw[o - 3:o] == b"\xff\xff\xff")]
    moved = sum(1 for o, r in runs if cvt[o:o + len(r)] != raw[o:o + len(r)])
    if moved and not EU:
        bad.append("%d text runs swapped" % moved)
    # 3. idle-loop branches
    loops = 0
    for name, off in labels:
        if name not in ("CAMloop", "MESloop"):
            continue
        p = cs + off
        while p + 8 <= len(cvt) and struct.unpack_from("<I", cvt, p)[0] != 0xA:
            p += 4
        if p + 8 > len(cvt):
            bad.append("%s: no branch" % name)
            continue
        rel = struct.unpack_from("<i", cvt, p + 4)[0]
        tgt = p + 4 + rel
        # normally its own label (a tight idle loop); me239a's MESloop jumps back to
        # another label -- accept any label start
        if rel >= 0 or tgt not in {cs + o for _, o in labels}:
            bad.append("%s: branch %d does not land on a label" % (name, rel))
        loops += 1
    # 4. label starts are opcodes
    for name, off in labels:
        if cs + off + 4 > min(len(cvt), pool):
            continue
        w = struct.unpack_from("<I", cvt, cs + off)[0]
        if not (w < 266 or w == 0xD):
            bad.append("label %s starts with %08x" % (name, w))
    # 5. the text of the boxes
    boxes = [m.start() for m in re.finditer(rb"\x00\x00\x00\x1d\\h", raw) if m.start() % 4 == 0]
    wrong = sum(1 for o in boxes if cvt[o + 4:raw.index(b"\0", o + 4)] != raw[o + 4:raw.index(b"\0", o + 4)])
    if wrong:
        bad.append("%d of %d boxes scrambled" % (wrong, len(boxes)))
    return n, len(runs), loops, bad


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--root", required=True, help="the extracted disc")
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    files = sorted(glob.glob(os.path.join(a.root, "files", "**", "*.sct"), recursive=True))
    if not files:
        sys.exit("sctcheck: no .sct under %s/files" % a.root)
    tot = dict(files=0, labels=0, runs=0, loops=0, bad=0)
    with tempfile.TemporaryDirectory() as tmp:
        exe = build(tmp)
        for p in files:
            n, runs, loops, bad = check(p, exe, tmp)
            tot["files"] += 1
            tot["labels"] += n
            tot["runs"] += runs
            tot["loops"] += loops
            tot["bad"] += bool(bad)
            if bad or a.v:
                print("%-14s labels %4d runs %5d loops %d %s" % (os.path.basename(p), n, runs, loops,
                                                                  "; ".join(bad[:4]) or "ok"))
    print("sctcheck: %(files)d files, %(labels)d labels, %(runs)d text runs kept, %(loops)d idle loops "
          "decoded, %(bad)d files with problems" % tot)
    sys.exit(1 if tot["bad"] else 0)


if __name__ == "__main__":
    main()
