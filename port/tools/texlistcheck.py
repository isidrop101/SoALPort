#!/usr/bin/env python3
"""texlistcheck.py -- views of a Ninja texlist that use native pointers.

    python3 port/tools/texlistcheck.py [-j N] [FILE.c ...]   default: every PC game TU
    exit 1 when a candidate is found

WHY.  A Ninja texture list (NJS_TEXLIST: {entries, count}, 8 bytes; each entry
NJS_TEXNAME {name, attr, texaddr}, 12 bytes) lives in disc bytes (MLD texture
banks, chunk texlists) or in DOL data, ALWAYS in the GC shape.  On the PC port the
`entries` slot is a 4-byte NJPTR handle (include/ninja/texlist.h ResList / ResEnt,
the canonical view; recGroupBind binds through it).  A TU-local view that declares
`entries` as a native `T*` reads 8 bytes on the host: the handle plus the count, a
garbage pointer, and its `count` lands at +8.

WHAT IT FLAGS (clang i386 record dumps = the GC layout, port include path):
  A. a record of GC size 8 whose +0 member is a native pointer to a record of GC
     size 0xC and whose +4 member is a 4-byte integer  (a texlist view);
  B. a member typed `T **` where T is a record of GC size 0xC, or `T **` where T is
     a type-A record (`*e->res` reads an entries slot as a native pointer).

  C. a record shaped like NJS_OBJECT (GC 0x34, members at +0/+4/+0x2C/+0x30)
     or NJS_CNK_MODEL (GC 0x18, two pointers then floats) with NATIVE pointers: the engine
     builds/reads these with NJPTR slots (include/ninja/simple_light.h); runtime-built copies
     (the cloud layer, battle node clones) must keep that shape too.

A hit is reported only for a file that USES it: an A view whose members are
accessed (`->m` / `.m` outside NJP/NJD), a B member dereferenced natively
(`x->m[i]`, `*x->m`; `NJD(x->m)` is the right spelling and is not reported).
Pointees made only of floats (Vec3f) are skipped.  Each hit lists file:lines.

  D. a view of a loaded MLD IMAGE (what mldLoadFile / mldLoadFromMem return): a record
     of GC size 8 whose +0 is a count/pad and whose +4 is a NATIVE pointer (the image's `recs`
     slot, include/game/field/map/fld_map.h MldImage), when the pointee record has a member at +0x20 (the
     MldRec::texGroup slot, the argument of recGroupBind).  Both slots are 4 bytes on disc (NJPTR).  Reported only when the +4 / +0x20
     member is used (`->m`) outside NJP.

LIMITS.  It is a shape heuristic: a RUNTIME {T*, count} pair whose T happens to be 12 bytes (a heap array) is a
false positive -- read the users before fixing.  Texlists reached through a `void*`/`u32` and raw offsets, views
whose entries pointee is not a 12-byte record, and texlists inside larger records are invisible.
"""
import argparse
import concurrent.futures as cf
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(soapaths.PORT / "tools"))
import portsrc  # noqa: E402
import viewcheck  # noqa: E402

INT4 = {"u32", "s32", "int", "unsigned int", "Uint32", "Sint32", "uptr", "sptr", "long", "unsigned long"}


def base(t):
    t = re.sub(r"\b(struct|const|volatile)\b", "", t)
    return t.replace("*", "").strip(), t.count("*")


def used(src, members):
    """lines of src that touch one of `members` through -> or . (not inside NJP/NJD)"""
    out = []
    for i, ln in enumerate(src.splitlines(), 1):
        for m in members:
            if re.search(r"(->|\.)\s*%s\b" % re.escape(m), ln) and not re.search(r"NJ[PD]\([^)]*%s" % re.escape(m), ln):
                out.append(i)
                break
    return out


def deref(src, member):
    """lines that dereference a T** member natively: x->m[i] or *x->m (not via NJD)"""
    out = []
    pat = re.compile(r"->\s*%s\s*\[|\*\s*\(?\s*[\w.>-]*->\s*%s\b" % (re.escape(member), re.escape(member)))
    for i, ln in enumerate(src.splitlines(), 1):
        if pat.search(ln) and "NJD(" not in ln:
            out.append(i)
    return out


def floaty(rec):
    return rec and all(base(t)[0] in ("f32", "float", "Float") for _, _, t in rec["members"])


def scan(path):
    recs = viewcheck.dump(path, "gc")
    src = path.read_text(errors="replace")
    hits = []
    texlists = set()
    for name, r in recs.items():
        ms = r["members"]
        if r["size"] != 8 or len(ms) != 2 or ms[0][1] != 0 or ms[1][1] != 4:
            continue
        pb, pn = base(ms[0][2])
        ib, _ = base(ms[1][2])
        if pn == 1 and recs.get(pb, {}).get("size") == 0xC and (ib in INT4 or ms[1][2].strip() in INT4) \
                and not floaty(recs.get(pb)):
            texlists.add(name)
            lines = used(src, [ms[0][0], ms[1][0]])
            if lines:
                hits.append((f"A {name}: +0 {ms[0][2]} {ms[0][0]} -> {pb} (0xC), +4 {ms[1][2]} {ms[1][0]}", lines))
    # C. NJS_OBJECT / NJS_CNK_MODEL views with native pointers: the engine and
    # the disc data use NJPTR slots (include/ninja/simple_light.h), so `obj->child` read through
    # a native `T*` at +0x2C lands on child+sibling on the host.
    for name, r in recs.items():
        ms = {off: (mn, t) for mn, off, t in r["members"]}
        fl = lambda o: o in ms and ("float" in ms[o][1] or "f32" in ms[o][1] or "Vec" in ms[o][1])
        if r["size"] in (0x34, 0x38) and all(o in ms for o in (0, 4, 0x2C, 0x30)) and \
                ((fl(8) and (fl(0x20) or 0x20 not in ms)) or re.search(r"(?i)nj.*obj|^njs_object", name)):
            nat = [o for o in (4, 0x2C, 0x30) if "*" in ms[o][1]]
            if nat:
                lines = used(src, [ms[o][0] for o in nat])
                if lines:
                    hits.append((f"C {name}: NJS_OBJECT view, native pointer(s) at " +
                                 ", ".join(f"+0x{o:X} {ms[o][0]}" for o in nat), lines))
        if r["size"] == 0x18 and all(o in ms for o in (0, 4)) and "*" in ms[0][1] and "*" in ms[4][1] \
                and any(o in ms and ("float" in ms[o][1] or "f32" in ms[o][1]) for o in (0x8, 0x14)):
            lines = used(src, [ms[0][0], ms[4][0]])
            if lines:
                hits.append((f"C {name}: NJS_CNK_MODEL view, native vlist/plist", lines))
    # D. MLD image views: {pad/count; native recs pointer at +4} -> record with a +0x20 member
    for name, r in recs.items():
        ms = {off: (mn, t) for mn, off, t in r["members"]}
        if r["size"] == 8 and 4 in ms and (0 not in ms or "*" not in ms[0][1]):
            pb, pn = base(ms[4][1])
            tgt = recs.get(pb)
            if pn == 1 and tgt and 0x20 in {o for _, o, _ in tgt["members"]} and tgt["size"] >= 0x24:
                lines = used(src, [ms[4][0]])
                if lines:
                    hits.append((f"D {name}: MLD image view, native recs pointer +4 {ms[4][0]} -> {pb}", lines))
    for name, r in recs.items():
        for mn, off, t in r["members"]:
            b, n = base(t)
            if n == 2 and (recs.get(b, {}).get("size") == 0xC or b in texlists) and not floaty(recs.get(b)):
                lines = deref(src, mn)
                if lines:
                    hits.append((f"B {name}.{mn} (+0x{off:X}): {t}", lines))
    return path, hits


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("files", nargs="*")
    ap.add_argument("-j", type=int, default=12)
    a = ap.parse_args()
    files = [pathlib.Path(f) for f in a.files] or portsrc.sources()
    found = {}
    with cf.ThreadPoolExecutor(a.j) as ex:
        for path, hits in ex.map(scan, files):
            for h, lines in hits:
                rel = str(soapaths.rel(path)) if path.is_absolute() else str(path)
                found.setdefault(h, []).append(rel + ":" + ",".join(map(str, lines[:8])))
    for h, fs in sorted(found.items()):
        print(h)
        for f in sorted(set(fs))[:6]:
            print("    " + f)
        if len(set(fs)) > 6:
            print(f"    ... {len(set(fs)) - 6} more")
    print(f"texlistcheck: {len(found)} candidates in {len(files)} TUs", file=sys.stderr)
    return 1 if found else 0


if __name__ == "__main__":
    sys.exit(main())
