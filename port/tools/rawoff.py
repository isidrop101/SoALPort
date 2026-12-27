#!/usr/bin/env python3
"""rawoff.py -- raw GC-offset reads through a byte pointer: `*(T*)((u8*)p + 0x1C8)`.

The matching C often reaches a struct member by a hand-computed GC byte offset
(`*(s32*)((u8*)w + 0x2C)`, `res + 0xC`, `((char*)c)[0x40]`).  On the 64-bit host every
pointer member before that offset is 8 bytes, so the member sits at a different HOST
offset and the read lands in other bytes.  hostcheck, viewcheck and declcheck see no record here.

For every file in the given dirs (default: the boot->battle dirs) it finds
  (u8|s8|char|void *)BASE + OFFSET        and        BASE[OFFSET]  with BASE a byte pointer
for a constant OFFSET >= 4, resolves BASE's static type by a textual scan of the file's
declarations (identifier, then ->/. member chains through the host record dump), lays the
type out for i386 (GC) and x86_64 (host) with clang, and classifies each site:
  DRIFT    BASE has a record type and the member containing GC offset OFFSET sits at a
           different host offset: the raw read is wrong on PC (fix: name the member /
           NJPTR / offsetof).
  PAST     OFFSET is past the end of the GC record: the base is a view of a bigger object
           (listed with the record's sizes; check the real owner).
  UNTYPED  BASE is a byte/void pointer or s32/u32 (a loaded blob, a heap block, an
           opaque handle): the owner is unknown here -- listed, ranked last; read the site.
  ok       the offset falls in a member whose host offset equals the GC one (hidden unless -v).
Output is ranked DRIFT, PAST, UNTYPED, ordered by directory priority (battle first).

Limits: an UNTYPED/ok site can still be wrong (a blob read at an offset the loader laid out
for 32-bit pointers is invisible here; see port/sdk/loader_*.c); the declaration scan can find
the wrong type (shadowed names, macros; typedef'd pointers it cannot resolve are UNTYPED); of an
offset built from variables (`p + i * 0x20 + 4`) only the constant tail is checked; and a DRIFT
may stand in code that never runs.

usage: rawoff.py [-v] [--min 4] [--dirs src/game/battle src/game/sys ...] [FILE.c ...]
"""
import argparse
import concurrent.futures as cf
import os
import re
import sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
sys.path.insert(0, os.path.join(soapaths.PORT, "tools"))
import viewcheck  # noqa: E402

DEFAULT_DIRS = ["src/game/battle", "src/game/sys", "src/game/gfx", "src/game/menu", "src/game/sound", "src/game/model", "src/game/effect", "src/game/collision",
                "src/game/shop", "src/game/save", "src/game/title", "src/game/io",
                "src/game/field", "src/game/party", "src/game/script", "src/ninja"]
BYTE = r"(?:u8|s8|char|void|unsigned char|signed char)"
OFF = r"(0x[0-9A-Fa-f]+|\d+)"
CHAIN = r"[A-Za-z_]\w*(?:\s*(?:->|\.)\s*[A-Za-z_]\w*)*"
RX_CAST = re.compile(r"\(\s*(?:const\s+)?(?:volatile\s+)?" + BYTE + r"\s*\*\s*\)\s*\(?\s*(" + CHAIN + r")\s*\)?\s*\+\s*" + OFF + r"\b")
RX_PLUS = re.compile(r"(?<![\w>.])(" + CHAIN + r")\s*\+\s*" + OFF + r"\b")
RX_IDX = re.compile(r"(?<![\w>.])(" + CHAIN + r")\s*\[\s*" + OFF + r"\s*\]")


def strip_comments(t):
    t = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), t, flags=re.S)
    return re.sub(r"//[^\n]*", "", t)


RX_MACRO = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)\(\s*(\w+)\s*,\s*(\w+)\s*\)[ \t]*(.*?)(?<!\\)$", re.M | re.S)


def byte_macros(text):
    """function-like macros `M(p, off)` whose body is a byte-pointer + off access -> {name}."""
    out = set()
    for m in RX_MACRO.finditer(text.replace("\\\n", " ")):
        name, p, o, body = m.groups()
        body = body.split("\n")[0]
        if re.search(r"\(\s*" + BYTE + r"\s*\*\s*\)\s*\(?\s*" + p + r"\s*\)?\s*\+\s*\(?\s*" + o + r"\b", body):
            out.add(name)
    return out


_hdr_macros = None


def header_macros():
    global _hdr_macros
    if _hdr_macros is None:
        _hdr_macros = set()
        for dp, _, fs in os.walk(os.path.join(ROOT, "include")):
            for f in fs:
                if f.endswith(".h"):
                    _hdr_macros |= byte_macros(open(os.path.join(dp, f), errors="replace").read())
    return _hdr_macros


def decl_type(text, ident):
    """last declaration of `ident` as `<type tokens> [*]+ ident` before use; -> (type, stars)."""
    best = None
    for m in re.finditer(r"(?:^|[(,;{]\s*|\n\s*)((?:const\s+|volatile\s+|struct\s+|unsigned\s+)*[A-Za-z_]\w*)\s*(\*+)?\s*"
                         + re.escape(ident) + r"\s*(?:\[[^\]]*\])?\s*(?=[,;)=])", text):
        ty = m.group(1).split()[-1]
        if ty in ("return", "else", "case", "goto", "sizeof"):
            continue
        best = (ty, len(m.group(2) or ""), "[" in m.group(0))
    return best


def host_member(recs, rec, name):
    for n, o, t in recs.get(rec, {}).get("members", []):
        if n == name:
            return o, t
    return None


def rec_of(t):
    m = re.match(r"(?:const |volatile )*(?:struct |union )?([A-Za-z_]\w*)\s*(\*+)?$", t.strip())
    return (m.group(1), len(m.group(2) or "")) if m else (None, 0)


def resolve(chain, text, host):
    parts = [p.strip() for p in re.split(r"->|\.", chain)]
    d = decl_type(text, parts[0])
    if d is None:
        return None
    ty, stars, arr = d
    for p in parts[1:]:
        m = host_member(host, ty, p)
        if not m:
            return None
        ty, stars = rec_of(m[1])
        if ty is None:
            return None
    return ty, stars


def classify(ty, stars, off, gc, host):
    if ty in ("u8", "s8", "char", "void", "s32", "u32", "int", "uptr", "sptr", "unsigned") or ty not in gc:
        return "UNTYPED", ty
    g, h = gc[ty], host.get(ty)
    if not h:
        return "UNTYPED", ty
    if off >= (g["size"] or 0):
        if g["size"] == h["size"]:
            return "ok", f"{ty}: end of a pointer-free record (payload follows)"
        return "PAST", f"{ty} gc {g['size']:#x} host {h['size']:#x}"
    cont = None
    for (n, o, t) in g["members"]:
        if o <= off:
            cont = (n, o, t)
    if cont is None:
        return "ok", ty
    hm = host_member(host, ty, cont[0])
    if hm and hm[0] != cont[1]:
        return "DRIFT", f"{ty}.{cont[0]} gc {cont[1]:#x} host {hm[0]:#x}"
    return "ok", ty


def scan(path, mn):
    raw = open(path, errors="replace").read()
    text = strip_comments(raw)
    cands = []
    macros = header_macros() | byte_macros(raw)
    if macros:
        rxm = re.compile(r"(?<![\w#])(" + "|".join(sorted(macros)) + r")\s*\(\s*(" + CHAIN + r")\s*,\s*" + OFF + r"\s*\)")
        for m in rxm.finditer(text):
            off = int(m.group(3), 0)
            if off >= mn:
                cands.append((text.count("\n", 0, m.start()) + 1, "cast", m.group(2), off))
    for rx, kind in ((RX_CAST, "cast"), (RX_PLUS, "plus"), (RX_IDX, "idx")):
        for m in rx.finditer(text):
            off = int(m.group(2), 0)
            pre = text[max(0, m.start() - 40):m.start()].rstrip()
            if kind != "cast" and re.search(r"[\w*]$", pre) and not re.search(r"\b(return|case|else|sizeof)$", pre):
                continue                      # `s8 list[14]` / `extern u8 tab[0x20]`: a declaration
            if off < mn or off > 0x100000:
                continue
            cands.append((text.count("\n", 0, m.start()) + 1, kind, m.group(1), off))
    if not cands:
        return []
    gc = viewcheck.dump(path, "gc")
    host = viewcheck.dump(path, "host")
    lines = raw.split("\n")
    out, seen = [], set()
    for ln, kind, chain, off in cands:
        if (ln, chain, off) in seen:
            continue
        seen.add((ln, chain, off))
        r = resolve(chain, text, host)
        if r is None:
            # a plus/idx form on an undeclared identifier (global, macro): not a byte pointer we know
            if kind != "cast":
                continue
            verdict, why = "UNTYPED", "?"
        else:
            ty, stars = r
            if kind != "cast":
                # `p + 0x10` / `p[0x10]`: only a byte/void pointer is a raw byte offset
                if not (stars == 1 and ty in ("u8", "s8", "char", "void")):
                    continue
                verdict, why = "UNTYPED", ty + "*"
            elif stars == 0 and ty not in gc:
                continue
            else:
                verdict, why = classify(ty, stars, off, gc, host)
        out.append((verdict, soapaths.rel(path), ln, off, chain, why, lines[ln - 1].strip()[:100]))
    return out


def prio(rel):
    for i, d in enumerate(DEFAULT_DIRS):
        if rel.startswith(d):
            return i
    return 99


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="*")
    ap.add_argument("--dirs", nargs="*", default=DEFAULT_DIRS)
    ap.add_argument("--min", type=int, default=4)
    ap.add_argument("-v", action="store_true")
    ap.add_argument("-j", type=int, default=8)
    a = ap.parse_args()
    files = [os.path.abspath(f) for f in a.files]
    if not files:
        for d in a.dirs:
            for dp, _, fs in os.walk(os.path.join(ROOT, d)):
                files += [os.path.join(dp, f) for f in fs if f.endswith(".c")]
    res = []
    with cf.ThreadPoolExecutor(a.j) as ex:
        for r in ex.map(lambda f: scan(f, a.min), sorted(files)):
            res += r
    order = {"DRIFT": 0, "PAST": 1, "UNTYPED": 2, "ok": 3}
    res.sort(key=lambda r: (order[r[0]], prio(r[1]), r[1], r[2]))
    cnt = {}
    for r in res:
        cnt[r[0]] = cnt.get(r[0], 0) + 1
        if r[0] == "ok" and not a.v:
            continue
        print(f"{r[0]:8} {r[1]}:{r[2]} +{r[3]:#x} {r[4]} [{r[5]}]  {r[6]}")
    print("-- " + ", ".join(f"{k} {v}" for k, v in sorted(cnt.items())) + f" ({len(files)} files)", file=sys.stderr)


if __name__ == "__main__":
    main()
