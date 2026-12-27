#!/usr/bin/env python3
"""colorpun.py -- find packed-colour BYTE/WORD puns in src/.

The GameCube is big-endian: a colour built byte by byte (u8 c[4] = A,R,G,B) and
then read as one u32 (or a u32 colour picked apart through a u8 pointer) is the
same value there; on the little-endian PC the channels come out reversed.  The fix
is the `ARGB_B(k)` index from port/include/hooks/be.h (3-k on the PC), or a BE32
when the bytes are disc data.

What it reports, per .c file under src/ (and port/override/):
  A  a `u8 NAME[N]` (N = 4, or a [..][4] row) that the same file also reads or
     writes through a `(u32*)` / `(s32*)` cast AND indexes with a literal 0..3
     that is not wrapped in ARGB_B()
  B  a byte view of a word: `((u8*)&X)[k]` / `((u8*)X)[k]` with a literal k, or
     a `u8*` local set from `(u8*)&X` then indexed by a literal;
  C  a struct with four consecutive single-byte members whose names spell a
     colour (r g b a / a r g b) in a file that also casts it to u32 or unions it with one;
  D  a `u8 NAME[4]` indexed by a literal in a file that calls one of the
     packed-ARGB vertex drawers (SINKS: they read the vertex colour as a native
     u32 and rotate it to RGBA) -- the vertex record may be built byte-wise here
     and read as a word there.  Highest false-positive rate.

Limits (regex scan, no type checker):
  * it cannot tell a colour from any other 4-byte array (tags, ids): read each hit;
  * a u8[4] passed to another TU and read there as a word is not followed, and a wrapper of a
    drawer that is not in SINKS hides its callers;
  * a pun through memcpy/sysMemCopy, or a colour written through a byte POINTER with a literal
    offset (`c[0x3c]`), is not seen.
usage: colorpun.py [--all] [paths...]   (default: src port/override)
"""
import os
import re
import sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
SKIP = ("src/dolphin/", "src/metrowerks/", "src/musyx/")

RE_U8ARR = re.compile(r"\bu8\s+(\w+)\s*(?:\[[^\]]*\])?\s*\[\s*4\s*\]")
RE_WORDCAST = re.compile(r"\(\s*(?:const\s+)?(?:volatile\s+)?(?:u32|s32|unsigned\s+int|int|GXColor)\s*\*\s*\)")
RE_BYTEVIEW = re.compile(r"\(\s*\(\s*(?:const\s+)?u8\s*\*\s*\)\s*&?\s*([\w\.\->\[\]]+)\s*\)\s*\[\s*([0-3])\s*\]")
RE_BYTEPTR = re.compile(r"\bu8\s*\*\s*(\w+)\s*=\s*\(\s*u8\s*\*\s*\)\s*&\s*([\w\.\->\[\]]+)")
RE_STRUCT = re.compile(r"(typedef\s+)?struct\s*(\w*)\s*\{(.*?)\}\s*(\w*)\s*;", re.S)
SINKS = ("gfxDrawLineList2D", "gfxDrawLineList", "gfxColorStrip2DPrim", "gfxColorStripPrim", "gfxDrawColorStrip",
         "gfxTexStrip2DPrim", "gfxTexStripPrim", "gfxDrawTexStrip", "gfxLayerDrawLinePrims",
         "gfxLayerDrawSprite", "gfxLayerDrawTexture2D", "gfxLayerDrawPolygon2D",
         "gfxLayerDrawLines", "gfxLayerDrawPolyC", "gfxLayerDrawPolyTex", "gfxDrawLinePrims",
         "gfxDrawTexture2D", "gfxDrawPolygon2D", "gfxDrawLines", "btlEffQuadDraw",
         "btlEffQuadDrawFlags", "prim2DDrawPoly",
         # wrappers that hand a byte-built quad to btlEffQuadDraw: a file that draws only through them never names it
         "btlEffCmdPolyBordDraw")
RE_SINKCALL = re.compile(r"\b(%s)\s*\(" % "|".join(SINKS))
COLOUR4 = [("r", "g", "b", "a"), ("a", "r", "g", "b")]


def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), s, flags=re.S)
    return re.sub(r"//[^\n]*", "", s)


def line_of(s, pos):
    return s.count("\n", 0, pos) + 1


def scan(path, rel):
    src = strip_comments(open(path, encoding="latin-1").read())
    hits = []
    # A: u8 NAME[4] + word cast touching NAME + literal index not in ARGB_B
    names = set(RE_U8ARR.findall(src))
    stmts = re.split(r";", src)
    sink = RE_SINKCALL.search(src)
    for name in sorted(names):
        word = False
        for st in stmts:
            if RE_WORDCAST.search(st) and re.search(r"\b%s\b" % re.escape(name), st):
                # the cast must precede the name in the statement
                m = RE_WORDCAST.search(st)
                if re.search(r"\b%s\b" % re.escape(name), st[m.end():]):
                    word = True
                    break
        if not word and not sink:
            continue
        # a literal index on the LEFT of '=' (a write): reads of data bytes are fine
        bad = [m for m in re.finditer(r"\b%s\s*(?:\[[^\]]*\])?\s*\[\s*([0-3])\s*\]\s*(?:=[^=]|[-+*/&|^]=)" % re.escape(name), src)]
        if bad:
            ln = sorted({line_of(src, m.start()) for m in bad})
            what = "read/written as a word" if word else "in a file that calls %s" % sink.group(1)
            hits.append(("A" if word else "D", ln[0], "u8 %s[4] %s, written by literal index (lines %s)"
                         % (name, what, ",".join(map(str, ln[:8])) + ("..." if len(ln) > 8 else ""))))
    # B: byte views of words
    for m in RE_BYTEVIEW.finditer(src):
        hits.append(("B", line_of(src, m.start()), "byte %s of word %s" % (m.group(2), m.group(1))))
    for m in RE_BYTEPTR.finditer(src):
        p = m.group(1)
        idx = re.findall(r"\b%s\s*\[\s*[0-3]\s*\]" % re.escape(p), src[m.end():])
        if idx:
            hits.append(("B", line_of(src, m.start()), "u8* %s over %s indexed by literal (%d uses)" % (p, m.group(2), len(idx))))
    # C: colour structs of 4 single bytes punned to a word
    for m in RE_STRUCT.finditer(src):
        body = m.group(3)
        mem = re.findall(r"\bu8\s+([\w\s,]+);", body)
        flat = [x.strip() for grp in mem for x in grp.split(",") if x.strip()]
        for i in range(len(flat) - 3):
            if tuple(n.lower()[-1:] for n in flat[i:i + 4]) in COLOUR4 or tuple(flat[i:i + 4]) in COLOUR4:
                tname = m.group(4) or m.group(2)
                # also a union of the struct with a u32 (fldQmenuDraw's `union { FldMenuColor c; u32 w; }`)
                union_pun = tname and any(re.search(r"\b%s\b" % re.escape(tname), src[u.end():u.end() + 400]) and
                                          re.search(r"\b(?:u32|s32)\s+\w+\s*;", src[u.end():u.end() + 400])
                                          for u in re.finditer(r"\bunion\b[^;{]*\{", src))
                if tname and (re.search(r"\(\s*(?:u32|s32)\s*\*\s*\)\s*&?\s*\w*", src) or union_pun) and \
                        re.search(r"\b%s\b" % re.escape(tname), src[m.end():]):
                    hits.append(("C", line_of(src, m.start()), "struct %s has byte channels %s" % (tname, "/".join(flat[i:i + 4]))))
                break
    return hits


def main(argv):
    paths = [a for a in argv if not a.startswith("--")] or ["src", "port/override"]
    total = 0
    for base in paths:
        base = str(soapaths.locate(base)) if not os.path.isabs(base) else base
        files = [base] if os.path.isfile(base) else [
            os.path.join(d, f) for d, _, fs in os.walk(base) for f in fs if f.endswith(".c")]
        for p in sorted(files):
            rel = soapaths.rel(p)
            if rel.startswith(SKIP):
                continue
            for kind, ln, msg in scan(p, rel):
                print("%s:%d: %s %s" % (rel, ln, kind, msg))
                total += 1
    print("colorpun: %d hit(s); each needs a read (see the docstring for what is not covered)" % total, file=sys.stderr)


if __name__ == "__main__":
    main(sys.argv[1:])
