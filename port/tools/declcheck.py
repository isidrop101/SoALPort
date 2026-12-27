#!/usr/bin/env python3
"""declcheck.py -- do all C declarations of one DOL data label agree on the HOST layout?

A .data/.bss object is declared `extern` in many TUs, each with its own struct view
(port/data/types.tsv keeps one `src-decl` row per distinct declaration).  On the GC every
view with the right GC offsets works.  On the 64-bit PC a view that pads over a pointer
(`u8 pad00[0x10]` over `{u32; u32; Vec*; s32*}`) puts every later member at a different
host offset than the TU that declares the pointers -- they read and write different bytes
of the one object.

For each label with 2+ src-decl rows it lays every desc out twice (GC: ptr = 4, PC: ptr = 8,
natural alignment) and reports:
  - leaf members that start at the same GC offset with the same GC size but at different HOST offsets,
    and different host sizes for one GC size;
  - an unsized array (`extern T label[]`) whose element stride is the same on the GC and differs on the host;
  - a bare array of 4-byte ints (`extern u32 fldTileHandle[6][7]`) over a record that holds pointers;
  - with --scalars (info, not counted): a scalar label declared as a pointer in one TU and as a 4-byte int in
    another.  Harmless ALONE while the image and MEM1 sit below 4 GB (the high half is 0), but a struct member that
    stores the int copy is 4 bytes where the pointer readers expect 8: check where each int copy goes.

The tsv descs come from a GC-target parse, where a 4-byte NJPTR handle slot reads as `ptr`.  Every candidate is
therefore RE-CHECKED with the real compilers (viewcheck.dump: i386 and x86_64 with the port include path) in every
file that declares the label; only labels that still drift are reported (--raw skips the re-check).

It reads port/data/types.tsv only: regenerate that first (`data2c.py types --write`) after editing declarations, or
pass --tsv.  Not seen: local views of heap blocks (viewcheck.py), casts, raw byte offsets.

usage: declcheck.py [--tsv port/data/types.tsv] [--label fldCamView] [--raw] [--scalars] [-v]
"""
import argparse
import os
import sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
PRIM = {"s8": 1, "u8": 1, "char": 1, "s16": 2, "u16": 2, "s32": 4, "u32": 4, "f32": 4,
        "s64": 8, "u64": 8, "f64": 8}


def parse(s, i=0):
    """desc -> (node, next index). node: ('p', name) | ('a', n, node) | ('s'|'u', [(name, node)])"""
    if s.startswith("[", i):
        j = s.index("]", i)
        n = int(s[i + 1:j], 0) if j > i + 1 else 1  # "[]": an unsized extern array; element 0 is compared, the stride below
        sub, k = parse(s, j + 1)
        return ("a", n, sub), k
    if s.startswith("{", i) or s.startswith("U{", i):
        kind = "u" if s[i] == "U" else "s"
        i += 2 if kind == "u" else 1
        mem = []
        while s[i] != "}":
            j = s.index(":", i)
            name = s[i:j]
            node, i = parse(s, j + 1)
            mem.append((name, node))
            if s[i] == ",":
                i += 1
        return (kind, mem), i + 1
    j = i
    while j < len(s) and (s[j].isalnum() or s[j] == "_"):
        j += 1
    return ("p", s[i:j]), j


def size_align(node, ptr):
    if node[0] == "p":
        sz = ptr if node[1] == "ptr" else PRIM.get(node[1], 4)
        return sz, sz
    if node[0] == "a":
        sz, al = size_align(node[2], ptr)
        return sz * node[1], al
    off, al = 0, 1
    for _, m in node[1]:
        sz, a = size_align(m, ptr)
        al = max(al, a)
        if node[0] == "s":
            off = (off + a - 1) // a * a + sz
        else:
            off = max(off, sz)
    return (off + al - 1) // al * al, al


def leaves(node, ptr, base=0, path=""):
    """yield (path, offset, size, prim) for scalar leaves (arrays of scalars as one leaf)"""
    if node[0] == "p":
        yield path, base, size_align(node, ptr)[0], node[1]
        return
    if node[0] == "a":
        if node[2][0] == "p":
            yield path, base, size_align(node, ptr)[0], "[%d]%s" % (node[1], node[2][1])
            return
        esz = size_align(node[2], ptr)[0]
        for k in range(node[1]):
            yield from leaves(node[2], ptr, base + k * esz, "%s[%d]" % (path, k))
        return
    off = 0
    for name, m in node[1]:
        sz, a = size_align(m, ptr)
        if node[0] == "s":
            off = (off + a - 1) // a * a
        yield from leaves(m, ptr, base + (off if node[0] == "s" else 0), (path + "." if path else "") + name)
        if node[0] == "s":
            off += sz


def declaring_files(label):
    """(file, type name) of every src/*.c that declares `extern [const] T label` itself.

    A types.tsv row stands for every TU whose declaration has the same GC-parse desc, and that parse reads `uptr`
    (pointer-sized) as u32: files that share a row can differ on the host.  So every declaring file is compiled, not
    just the first one a row names."""
    import re
    pat = re.compile(r"^\s*extern\s+(?:const\s+|volatile\s+)*(?:struct\s+)?(\w+)\s+" + re.escape(label) + r"\s*[;\[]")
    out = []
    for d, _, files in os.walk(os.path.join(ROOT, "src")):
        for fn in files:
            if not fn.endswith(".c"):
                continue
            p = os.path.join(d, fn)
            try:
                txt = open(p, encoding="utf-8", errors="replace").read()
            except OSError:
                continue
            if label not in txt:
                continue
            for ln in txt.splitlines():
                m = pat.match(ln)
                if m:
                    out.append((p, m.group(1)))
                    break
    return sorted(out)


def recheck(lst, label=None):
    """compile every declaring file (GC + host layouts), compare top-level members"""
    sys.path.insert(0, os.path.join(soapaths.PORT, "tools"))
    import viewcheck  # noqa: E402
    lay = []
    seen = set()
    cand = []
    arr = {t[:-2] for t, d, _ in lst if t.endswith("[]")}  # struct types a row declares as an unsized array
    for tname, desc, note in lst:
        m = note.split("file(s): ")
        if len(m) < 2:
            continue
        cand.append((str(soapaths.locate(m[1].split()[0].rstrip(","))), tname[:-2] if tname.endswith("[]") else tname))
    if label:
        cand += declaring_files(label)
    for f, tname in cand:
        if f.endswith(".h") or (f, tname) in seen:
            continue  # a header view is checked through the .c files that include it
        seen.add((f, tname))
        g, h = viewcheck.dump(f, "gc"), viewcheck.dump(f, "host")
        if tname not in g or tname not in h or g[tname]["size"] is None:
            continue
        lay.append((tname, f, g[tname], h[tname]))
    msgs = []
    for i in range(len(lay)):
        for j in range(i + 1, len(lay)):
            ta, fa, ga, ha = lay[i]
            tb, fb, gb, hb = lay[j]
            if ga["size"] == gb["size"] and ha["size"] != hb["size"] and ta in arr and tb in arr:
                msgs.append("  host element stride %s 0x%X vs %s 0x%X (same GC size 0x%X)   [%s | %s]"
                            % (ta, ha["size"], tb, hb["size"], ga["size"], soapaths.rel(fa), soapaths.rel(fb)))
            sa, sb = viewcheck.sizes(ga), viewcheck.sizes(gb)
            hao = {n: o for n, o, _ in ha["members"]}
            hbo = {n: o for n, o, _ in hb["members"]}
            gbo = {o: n for n, o, _ in gb["members"]}
            for n, o, _ in ga["members"]:
                mb = gbo.get(o)
                if mb is not None and sa[n] == sb[mb] and hao.get(n) != hbo.get(mb):
                    msgs.append("  @GC 0x%X: %s.%s host 0x%X vs %s.%s host 0x%X   [%s | %s]"
                                % (o, ta, n, hao[n], tb, mb, hbo[mb], soapaths.rel(fa), soapaths.rel(fb)))
                    break
    return msgs


def nonstruct_drift(lst, label, raw):
    """raw drift messages that survive for rows with no struct to compile (bare arrays/scalars)"""
    import re
    keep = []
    for tname, desc, note in lst:
        # only a bare array/scalar of 4-byte ints over a row that holds pointers (the u8[]/u16[] blob
        # views are the pad class, reported elsewhere: viewcheck / rawoff)
        if not re.fullmatch(r"(\[\d+\])*(s32|u32)", desc) or not any("ptr" in d for _, d, _ in lst if d != desc):
            continue
        m = note.split("file(s): ")
        if len(m) < 2:
            continue
        f = str(soapaths.locate(m[1].split()[0].rstrip(",")))
        try:
            txt = open(f, encoding="utf-8", errors="replace").read()
        except OSError:
            continue
        decl = [ln for ln in txt.splitlines() if re.search(r"\bextern\b.*\b" + re.escape(label) + r"\b", ln)]
        if decl and not any(re.search(r"NJPTR|\buptr\b|NJ_SLOT", ln) for ln in decl):
            mine = [x for x in raw if tname + "." in x]
            if not mine:
                continue
            keep.extend(mine[:2])
            keep.append("  (bare declaration `%s` in %s)" % (decl[0].strip(), soapaths.rel(f)))
    return keep


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tsv", default=os.path.join(soapaths.PORT, "data/types.tsv"))
    ap.add_argument("--label")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("--raw", action="store_true", help="tsv layouts only, no compiler re-check")
    ap.add_argument("--scalars", action="store_true",
                    help="also list scalar labels declared ptr in one TU and int in another (info)")
    a = ap.parse_args()
    rows = {}
    for ln in open(a.tsv):
        if ln.startswith("#") or not ln.strip():
            continue
        f = ln.rstrip("\n").split("\t")
        if len(f) < 7 or f[6] != "src-decl" or not f[5]:
            continue
        if a.label and f[1] != a.label:
            continue
        rows.setdefault(f[1], []).append((f[4], f[5], f[7] if len(f) > 7 else ""))
    bad = 0
    for label, lst in sorted(rows.items()):
        if len(lst) < 2:
            continue
        # a SCALAR global declared as a pointer in one TU and as a 4-byte int
        # in another (gPartyTables: PartyTables* vs s32) -- 8 vs 4 bytes on the PC.
        scal = {d for _, d, _ in lst if "{" not in d and "[" not in d}
        if "ptr" in scal and scal & {"s32", "u32"}:
            if not a.scalars:
                continue
            print("%s: scalar declared both as a pointer and as a 4-byte int (host 8 vs 4 bytes;"
                  " the ptr row may be an NJPTR handle -- read it)" % label)
            for t, d, n in lst:
                print("  %-4s %-20s %s" % (d, t, n[:90]))
            continue
        lay = []
        for tname, desc, note in lst:
            try:
                node, _ = parse(desc)
            except (ValueError, IndexError):
                continue
            gc = {o: (p, s) for p, o, s, _ in leaves(node, 4)}
            pc = {p: o for p, o, _, _ in leaves(node, 8)}
            lay.append((tname, note, gc, pc, size_align(node, 4)[0], size_align(node, 8)[0]))
        msgs = []
        for i in range(len(lay)):
            for j in range(i + 1, len(lay)):
                ta, na, ga, pa, gsa, psa = lay[i]
                tb, nb, gb, pb, gsb, psb = lay[j]
                for o, (p, s) in sorted(ga.items()):
                    if o in gb and gb[o][1] == s and pa[p] != pb[gb[o][0]]:
                        msgs.append("  @GC 0x%X: %s.%s host 0x%X vs %s.%s host 0x%X   [%s | %s]"
                                    % (o, ta, p, pa[p], tb, gb[o][0], pb[gb[o][0]], na[:60], nb[:60]))
                        break
                if gsa == gsb and psa != psb and (a.verbose or (lst[i][1].startswith("[]") and lst[j][1].startswith("[]"))):
                    msgs.append("  host element stride %s 0x%X vs %s 0x%X (same GC size 0x%X)   [%s | %s]" % (ta, psa, tb, psb, gsa, na[:60], nb[:60]))
        if msgs and not a.raw:
            raw = msgs
            msgs = recheck(lst, label)
            if not msgs:
                # recheck() compiles STRUCT views by name, so a label declared as a bare array in one TU
                # (`extern u32 fldTileHandle[6][7]` over the FldTileGrid struct) finds nothing there: keep the raw
                # drift, unless that row's own declaration is a 4-byte handle slot (NJPTR / uptr).
                msgs = nonstruct_drift(lst, label, raw)
        if msgs:
            bad += 1
            print("%s: %d declarations disagree on the host layout" % (label, len(lay)))
            for m in msgs[:12]:
                print(m)
            if len(msgs) > 12:
                print("  ... %d more" % (len(msgs) - 12))
    print("declcheck: %d label(s) with drifting declarations" % bad, file=sys.stderr)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
