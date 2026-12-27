#!/usr/bin/env python3
"""bytelabels.py -- data labels declared u8/s8/char[] that are read as wider types.

data2c emits a DOL data label with the C type some src/ declaration gives it (port/data/types.tsv, `src-decl` rows).  A label
declared `u8 lbl_X[]` therefore keeps the big-endian BYTES of the DOL.  When a use site reads it as f32/s16/s32/u16/u32
(`(f32*)lbl_X`, `*(s16*)(lbl_X + 8)`, or a typed pointer initialised from it), the host reads byte-swapped values.

usage: bytelabels.py [--tsv port/data/types.tsv] [-v] [--dol] [--floatish]

Three ways to find them:
  (default)   greps src/ (game + ninja) for wide casts applied to the name of a byte-array label (const rows included); prints
              label, element sizes and file:line.  Labels with only byte-sized uses are not listed.  Also:
              OVERRUN   a constant offset at or past the label's symbol size.  Each label is emitted on its own, so these
                        bytes are another object's.
              CONFLICT  data2c emits the label as bytes, but another TU declares it wider.
  --dol       scans the DOL's code (symaccess.py's register tracker) for WIDE loads (lhz/lha/lwz/lfs/lfd ...) from each
              byte-array label.  Sees what the text scan misses: a struct cast, a table passed by pointer, a cast in a macro.
              Offsets past the end of the symbol belong to the next object: only -v lists them.
  --floatish  lists u8/s8 labels (not text, size % 4 == 0, <= 0x400 bytes) at least half of whose non-zero words are ordinary
              floats read big-endian (1e-3 .. 1e7) and denormal / huge / NaN read little-endian.  For a label that is handed
              to a callee by pointer, where the two others lose track.

A hit is a lead, not a proof: a cast for an address compare, a memcpy of raw bytes or a word-wise compare of a string also
match, and a byte table may look like floats.  Read the line.
Not seen: a label reached through an alias pointer more than one assignment away ('alias' rows), a pointer that a function
received, .sdata/.sdata2 labels in --dol (small-data register), tables with mixed words or .bss in --floatish.
"""
import argparse, os, re, sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
WIDE = r"(?:f32|float|s16|u16|short|s32|u32|int|f64|double|s64|u64|void\s*\*|[A-Za-z_]\w*\s*\*)"
BYTE_ROW = re.compile(r"^(?:const\s+)?(?:volatile\s+)?(u8|s8|char|unsigned char|signed char)\[")


def src_files():
    for d in ("src/game", "src/ninja", "src/musyx"):
        for dp, _, fs in os.walk(os.path.join(ROOT, d)):
            for f in fs:
                if f.endswith(".c"):
                    yield os.path.join(dp, f)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--tsv", default=os.path.join(soapaths.PORT, "data/types.tsv"))
    ap.add_argument("-v", action="store_true")
    ap.add_argument("--dol", action="store_true", help="also scan the DOL code for wide loads of each label")
    ap.add_argument("--bss", action="store_true", help="also .bss/.sbss labels (zero-filled: BE bytes do not matter there)")
    ap.add_argument("--floatish", action="store_true", help="list byte-array labels whose bytes are big-endian float data")
    a = ap.parse_args()
    rows = {}
    for ln in open(a.tsv):
        if ln.startswith("#"):
            continue
        c = ln.rstrip("\n").split("\t")
        if len(c) < 7:
            continue
        rows.setdefault(c[1], []).append(c)
    # data2c's chosen type = the first (best) row; hand rows win.  Only labels whose chosen
    # row is a byte array keep BE bytes (a struct row byte-swaps its typed members).
    labels = {}
    for n, r in rows.items():
        d = sorted([x for x in r if x[6] in ("hand", "src-decl")], key=lambda x: x[6] != "hand")
        if d and BYTE_ROW.match(d[0][4]) and (a.bss or d[0][2] not in (".bss", ".sbss")):
            labels[n] = d
    if a.floatish:
        floatish(labels)
        return
    pats = {}
    for n in labels:
        e = re.escape(n)
        pats[n] = [
            # (T*)lbl, (T*)(lbl + k), (T*)&lbl[k]
            re.compile(r"\(\s*(?:const\s+)?(?:volatile\s+)?(\w+)\s*\*\s*\)\s*\(?\s*&?\s*" + e + r"\b"),
        ]
    # a label that heads a data2c span (port/notes/data2c_spans.tsv) is one object of the span's size
    spans = {}
    sp = os.path.join(soapaths.PORT, "notes/data2c_spans.tsv")
    if os.path.exists(sp):
        for ln in open(sp):
            c = ln.rstrip("\n").split("\t")
            if len(c) > 9 and c[7] == "(start)":
                spans[c[2]] = int(c[8], 0)
    nfiles = 0
    hits = {}
    over = {}
    for n, d in labels.items():
        pats[n].append(re.compile(r"\b" + re.escape(n) + r"\s*(?:\+\s*|\[\s*)(0x[0-9A-Fa-f]+|\d+)\b"))
    byte_types = {"u8", "s8", "char", "unsigned", "signed", "void"}
    for f in src_files():
        nfiles += 1
        try:
            lines = open(f, errors="replace").read().split("\n")
        except OSError:
            continue
        txt = "\n".join(lines)
        for n in labels:
            if n not in txt:
                continue
            for i, ln in enumerate(lines, 1):
                if n not in ln or ln.lstrip().startswith(("extern", "//")):
                    continue
                for m in pats[n][1].finditer(ln):
                    off = int(m.group(1), 0)
                    if off >= max(int(labels[n][0][3], 0), spans.get(n, 0)):
                        over.setdefault(n, []).append((soapaths.rel(f), i, off, ln.strip()[:110]))
                am = re.match(r"\s*(?:const\s+)?(?:\w+\s*\*\s*)?(\w+)\s*=\s*&?" + re.escape(n) + r"\s*(?:\+[^;]*)?;", ln)
                if am:
                    al = am.group(1)
                    # constant offsets taken from the alias: past the label's end = a neighbour read
                    arx = re.compile(r"(?<![\w.>])" + re.escape(al) + r"\s*(?:\+\s*|\[\s*)(0x[0-9A-Fa-f]+|\d+)\b")
                    for j, l2 in enumerate(lines, 1):
                        for m3 in arx.finditer(l2):
                            off = int(m3.group(1), 0)
                            if off >= max(int(labels[n][0][3], 0), spans.get(n, 0)):
                                over.setdefault(n, []).append((soapaths.rel(f), j, off, "[via " + al + "] " + l2.strip()[:90]))
                    for j, l2 in enumerate(lines, 1):
                        for m2 in re.finditer(r"\(\s*(?:const\s+)?(\w+)\s*\*\s*\)\s*\(?\s*&?" + al + r"\b", l2):
                            if m2.group(1) not in byte_types:
                                hits.setdefault(n, []).append((soapaths.rel(f), j, m2.group(1) + " (alias " + al + ")", l2.strip()[:110]))
                for p in pats[n][:1]:
                    for m in p.finditer(ln):
                        t = m.group(1)
                        if t in byte_types or t in ("u8", "s8"):
                            continue
                        hits.setdefault(n, []).append((soapaths.rel(f), i, t, ln.strip()[:110]))
    for n in sorted(hits, key=lambda k: labels[k][0][0]):
        r = labels[n][0]
        ts = sorted({h[2] for h in hits[n]})
        print(f"{r[0]} {n} size={r[3]} decl={'/'.join(sorted({x[4] for x in labels[n]}))} wide={','.join(ts)}")
        for h in (hits[n] if a.v else hits[n][:3]):
            print(f"    {h[0]}:{h[1]}  {h[3]}")
    for n in sorted(over):
        r = labels[n][0]
        print(f"OVERRUN {r[0]} {n} section={r[2]} size={r[3]}: constant offset past the label's end "
              f"(reads the NEIGHBOUR object; on the GC they are adjacent, in the port they are not)")
        for h in over[n][:6]:
            print(f"    {h[0]}:{h[1]}  +{h[2]:#x}  {h[3]}")
    print(f"-- {len(labels)} byte-array labels, {len(hits)} read wider ({nfiles} files)", file=sys.stderr)
    # CONFLICT: the chosen (first) row is a byte array but another TU declares the label wider -- data2c
    # emits the byte row, the other TU reads host-endian words.  .bss/.sbss labels are zero: harmless unless written.
    for n, r in sorted(rows.items(), key=lambda kv: kv[1][0][0]):
        d = sorted([x for x in r if x[6] in ("hand", "src-decl")], key=lambda x: x[6] != "hand")
        if d and BYTE_ROW.match(d[0][4]):
            wide = [x for x in d[1:] if x[4] and not BYTE_ROW.match(x[4])]
            if wide:
                print(f"CONFLICT {d[0][0]} {n} {d[0][2]} size={d[0][3]} chosen={d[0][4]} other={[x[4] for x in wide][:3]} "
                      f"{'(zero-filled, harmless)' if d[0][2] in ('.bss', '.sbss') else '<- data2c emits BYTES'}")
    if a.dol:
        global VERBOSE
        VERBOSE = a.v
        dol_scan(labels)


def _scan_one(args):
    global _DOL
    n, lo, size = args
    sys.path.insert(0, os.path.join(soapaths.PORT, "tools"))
    import symaccess
    if _DOL is None:  # spawned workers do not inherit the parent's globals
        _DOL = symaccess.load_dol()
    raw, secs = _DOL
    rows, funcs = symaccess.scan(raw, secs, lo, lo + max(size, 1))
    wide = {}
    for (kind, o), ws in rows.items():
        for (w, ld, fl), cnt in ws.items():
            if w >= 2:
                wide.setdefault(w, []).append((kind, o, ld, fl, cnt, len(funcs[(kind, o)])))
    return n, lo, size, wide


_DOL = None
VERBOSE = False


def floatish(labels):
    """byte-array labels whose DOL bytes are big-endian float data (see the module docstring)."""
    import math
    import struct
    sys.path.insert(0, os.path.join(soapaths.PORT, "tools"))
    import symaccess
    raw, _text = symaccess.load_dol()  # load_dol keeps the 7 TEXT sections only: the labels live in the 11 DATA ones
    offs = struct.unpack(">18I", raw[0x00:0x48])
    addrs = struct.unpack(">18I", raw[0x48:0x90])
    sizes = struct.unpack(">18I", raw[0x90:0xD8])
    secs = [(a, z, o) for o, a, z in zip(offs, addrs, sizes) if z]

    def rd(addr, n):
        for a0, s0, o in secs:
            if a0 <= addr and addr + n <= a0 + s0:
                return raw[o + addr - a0:o + addr - a0 + n]
        return None

    def nice(v):
        return math.isfinite(v) and 1e-3 <= abs(v) <= 1e7

    def odd(v):
        return (not math.isfinite(v)) or abs(v) > 1e12 or (v != 0 and abs(v) < 1e-20)

    hits = 0
    for n, d in sorted(labels.items(), key=lambda kv: int(kv[1][0][0], 16)):
        r = d[0]
        size = int(r[3], 0)
        if size % 4 or not 0 < size <= 0x400:
            continue
        b = rd(int(r[0], 16), size)
        if not b or sum(1 for x in b if 0x20 <= x < 0x7F) >= size // 2:
            continue
        be = [struct.unpack(">f", b[i:i + 4])[0] for i in range(0, size, 4)]
        le = [struct.unpack("<f", b[i:i + 4])[0] for i in range(0, size, 4)]
        k = [i for i in range(len(be)) if be[i] != 0 and nice(be[i]) and odd(le[i])]
        if k and 2 * len(k) >= sum(1 for w in be if w != 0):
            hits += 1
            print(f"FLOATISH {r[0]} {n} {r[2]} size={r[3]} decl={r[4]} floats={[round(be[i], 4) for i in k][:4]}")
    print(f"-- floatish: {hits} of {len(labels)} byte-array labels hold big-endian float data", file=sys.stderr)


def dol_scan(labels):
    import concurrent.futures
    todo = []
    for n, d in labels.items():
        r = d[0]
        todo.append((n, int(r[0], 16), int(r[3], 0)))
    out = []
    with concurrent.futures.ProcessPoolExecutor(max_workers=int(os.environ.get("SOA_JOBS", "4"))) as ex:
        for res in ex.map(_scan_one, todo, chunksize=8):
            if res[3]:
                out.append(res)
    for n, lo, size, wide in sorted(out, key=lambda x: x[1]):
        r = labels[n][0]
        ws = sorted(wide)
        loads = sum(c for w in wide.values() for (_, _, ld, _, c, _) in w if ld)
        stores = sum(c for w in wide.values() for (_, _, ld, _, c, _) in w if not ld)
        offs = sorted({o for w in wide.values() for (_, o, *_x) in w})
        inside = [o for o in offs if 0 <= o < size]
        if not inside and not VERBOSE:
            continue  # only offsets at/after the label's end: the NEIGHBOUR object addressed through this base
        print(f"DOL {r[0]} {n} {r[2]} size={r[3]} decl={r[4]} wide widths={ws} loads={loads} stores={stores} "
              f"INSIDE={[hex(o) for o in inside[:8]]} past-end={len(offs) - len(inside)} row={r[5][:24]}")
    print(f"-- DOL scan: {len(out)} of {len(todo)} byte-array labels have a wide access in code", file=sys.stderr)


if __name__ == "__main__":
    main()
