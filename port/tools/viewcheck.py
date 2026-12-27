#!/usr/bin/env python3
"""viewcheck: do local struct VIEWS of a canonical struct keep its HOST layout?

Many game TUs declare their own partial view of a shared runtime struct
(FldEnt, the task node, ...) with `u8 padXX[...]` over the members they do not
use.  On the GameCube every pointer is 4 bytes, so any view with the right GC
offsets works.  On a 64-bit host the canonical struct's pointers grow, and a
view that pads over a pointer (or declares a pointer slot as u32) drifts: its
later members no longer sit where the canonical struct's do.

The tool lays each file out twice with clang's record-layout dump: i386 with -malign-double (4-byte pointers, the GC
layout) and x86_64 (the host), both with the port's include path.  A file with a port/override is read from there.  For
each pair of members at one GC offset it compares the two host offsets.  A difference is a drift: the view reads the wrong
bytes on the PC.  A pair at the same host offset of which only one side is a pointer (a native `T*` over a 32-bit NJPTR slot)
is a WIDTH drift.

A listed record is a lead: the tool sees shapes and names, not whether two records really describe one block.  Read the
code before fixing.  Exit status 1 when a drift is found.

usage:
  viewcheck.py --canon include/game/field/object/fld_obj.h:FldEnt [--view NAME] [--min-size 0xE8] [--at 0x1D8] FILE.c...
  viewcheck.py --sweep $(find src/game -name '*.c')        the standard list SWEEP_CANON, and --hostptr
  viewcheck.py --peers [--group A,B ...] FILE.c...
  viewcheck.py --hostptr | --mld | --njp | --casts | --stride | --rawoff FILE.c...
  viewcheck.py --selftest

--canon HEADER:STRUCT: views of one canonical struct.  A record is listed when it drifts and
  (a) is a PAD-VIEW: its first member is a `u8[]` pad, at least half its bytes are pad, and it has a real member past the
      canonical record's first native pointer.  For a canonical record under 0x100 bytes the view must also be as big as
      the record, and half its real members must pair with canonical ones; or
  (b) is ENTITY-SHAPED (canonical >= 0x100 bytes): at least --min-pairs (4) of its real members, and half of them, sit at a
      canonical member's GC offset, size and float-ness; or
  (c) holds a native pointer over a canonical NJPTR slot behind a pad (WIDTH), or is too small on the host (SIZE).
  (a) and (b) are checked with the slot map: the host offset of the canonical member that the GC offset falls in.
  Records that merely pair --min-pairs members are only counted; --all lists them.  --sweep drops records in TUs that never
  name the canonical record (SWEEP_EVIDENCE; --no-evidence keeps them).  --at OFF also checks every record with a pointer
  member at that GC offset.  Without --view, records under --min-size are skipped.
  Not seen: a view whose pad is under half its bytes and whose pairs are under half its members (try --slotmap or --all), raw
  byte offsets, and errors in the canonical struct itself (its pads may hide pointers).

--peers: no canonical struct; records of the given files are compared with each other.  Records pair when their names are in
  one --group, or listed in --pair FILE:NAME,FILE:NAME, or have the same name and IDENTICAL member lists (a copied typedef).
  Another pair with the same name is listed as "unproven" and not compared; --same-name compares it anyway.  Find evidence for a
  --group with blockview.py.  POINTEE drift: both members are pointers, but one points at pointers and the other does not.
--globals (implies --peers): records also pair when two files declare the same `extern T* sym;`, `extern T sym;` or
  `extern T sym[];`.  A pair is listed only when both typedefs are used in their TU and a drifting member is accessed in BOTH files
  (-v names the others, --all-drifts lists them).  The member test is text: a generic name (x, work) counts as used
  when any record's is.  An array of pointers (`extern T* x[]`) is not matched.
--chain (with --globals): also pairs the pointees of a pointer member (same name, same GC offset) of two views of one global:
  `gWshop->work` is one block.  Not true for menuCtx->x24, which points at another record in every menu TU: run it on one
  directory at a time.

--hostptr: views of a task node and of the scptH* request block, which keep pointers in an array or a nested header.
  Every member's GC offset is mapped through the canonical record's flattened layout.  Families (--family):
  task     TaskNode (game/sys/sys_task.h), for records that the TU gets from or hands to the task system.  Give it all of
           src/game: the evidence can lie in another file.  [HEADER OVERLAP] = a payload member lies inside the header
           bytes; [HEADER FIELD] = flags/state/next read from the wrong bytes; untagged = a payload member at another
           offset (harmless while every user shares that view).
  taskptr  the same record by SHAPE only: a leading `u8 pad[0x24..0x3C]` with a native pointer behind it.  For handlers that
           are reached through a table; about half are unrelated records.
  scpth    ScptHouseMsg (game/script/scpt_vm.h, pointers at +8/+0xC), in a TU that names scptH* / ScptHook.  It is the KIND-7
           hook block; the parameter of a handler in sbGeffVerbTable is a kind-6 block without pointers there and is
           skipped, and so are the records in SCPTH_NOT_HOOK.
  taskhdr  (only with --family) a small view with a u8 at GC 0x18/0x19 behind a pad: noisy.
  --view NAME checks that one record without the filters.  Members of a payload past its first byte are not checked.

--mld: records returned by mldLoad* / mldBuild* / mllEntryData / resLoadFile / sysMldLoad* are DISC data: every pointer in them is a
  32-bit slot, so they must lay out the same on both targets.  Not seen: a result that is stored through void* / u8* and cast later.
--njp: --mld, plus every record named as the T of `NJP(T, rec->args|argsB|link|unk20)`, a placement record's data list (disc
  bytes).  NJP(T, x->obj|work) is left out: those are runtime tasks, where native pointers are right.

--casts: a global reached THROUGH A CAST, compared with the global's native pointer slots from port/data/types.tsv:
  - `(T*)&G`: each member of T that the TU accesses, against the place of that GC byte in G on the host.  For a G without
    pointers T's OWN native pointers are the drift.  Fix: give T the pointer slots.
  - `*(f32*)((u8*)&G + 0x3C)`: the byte offset is a GC offset.  (In port-only code it may be meant as a host offset.)
  - `f(.., &G, ..)`: the callee's `T*` parameter is a view of G like a cast.  Callees are found by name in the checked files,
    src/game, src/ninja, src/musyx and port/override; one that is reached through a pointer or a macro is not.
  A slot that is only a 4-byte NJPTR handle is left out (class _Leaves).  Not seen: `(T*)G` of an array symbol, a G without a type.

--stride: records whose host size differs from their GC size, while the GC size appears as a literal stride or allocation.
--rawoff: raw GC offsets on a byte / void pointer: `NAME + 0xNN` with NAME a `u8*` / `char*` / `void*` of the file, (macro)
  `MACRO(expr, 0xNN)` whose definition in the file dereferences a byte offset, (cast) `(u8*)expr + 0xNN` written out.
  Both are AUDIT LISTS, not gates: most --rawoff hits are genuine byte buffers or disc data.  The bug is a RUNTIME record that holds
  a native pointer before the offset.
"""
import argparse
import pathlib
import re
import subprocess
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(soapaths.PORT / "tools"))
import portsrc  # noqa: E402

LINE = re.compile(r"^\s*(\d+)(?::\d+-\d+)? \|( +)(.*\S)\s*$")
SIZE = re.compile(r"\[sizeof=(\d+)")
INTLIKE = re.compile(r"^(const )?(unsigned int|int|u32|s32|uptr|sptr|unsigned long|long)$")


# the canonical records whose pad-views have drifted before (each a GC-shaped struct with
# native pointers): --sweep runs them all.
SWEEP_CANON = [
    "include/game/field/object/fld_obj.h:FldEnt",
    "include/game/field/object/fld_obj.h:FldObjRec",
    "include/game/gfx/gfx_sprite_list.h:SprList",
]

# a pad-view only stands for the canonical record when its TU talks about that record at all: other structs land on
# drifted offsets by chance.  --sweep applies the filter (--no-evidence restores the full list; the dropped count is
# printed).  A view reached through void* in a TU that never names the record is lost by it.
SWEEP_EVIDENCE = {
    "FldEnt": r"\bFldEnt\b|fldobj\.h|\bfldPlayerEnt\b|\bFldTask\b|\bfldEnt\w*",
    "FldObjRec": r"\bFldObjRec\b|fldobj\.h|\bFldObjFile\b",
    "SprList": r"\bSprList\b|sprlist\.h|\bsprList\w*",
}


def _has_evidence(f, cname):
    rx = SWEEP_EVIDENCE.get(cname)
    if not rx:
        return True
    f = str(f)
    k = ("E", f)
    if k not in _TEXT:
        _TEXT[k] = pathlib.Path(f).read_text(errors="replace")
    return re.search(rx, _TEXT[k]) is not None


PTRINT = re.compile(r"^(const )?(uptr|sptr|uintptr_t|intptr_t)$")


def wide(t):
    """pointer-WIDTH on the host: a pointer, or a pointer-sized integer (uptr/sptr)"""
    return "*" in t or bool(PTRINT.match(t))


_SCALAR = {"char": 1, "s8": 1, "u8": 1, "bool": 1, "BOOL": 4, "short": 2, "s16": 2, "u16": 2, "int": 4, "s32": 4, "u32": 4,
           "f32": 4, "float": 4, "unsigned": 4, "signed": 4, "long long": 8, "s64": 8, "u64": 8, "f64": 8, "double": 8}


def pointee(t, g, h):
    """(GC size, host size) of what pointer type `t` points at (one `*` stripped), None when unknown or
    void.  Records come from the file's two layout dumps (g, h)."""
    t = re.sub(r"\b(const|volatile|struct|union)\b", " ", t)
    t = " ".join(t.split())
    if not t.endswith("*"):
        return None
    e = t[:-1].strip()
    if e.endswith("*") or PTRINT.match(e):
        return 4, 8
    if e in _SCALAR:
        return _SCALAR[e], _SCALAR[e]
    if e in g and e in h and g[e]["size"] and h[e]["size"]:
        return g[e]["size"], h[e]["size"]
    return None


def dump(path, arch):
    target = ["-target", "i386-linux-gnu", "-malign-double"] if arch == "gc" else ["-target", "x86_64-linux-gnu"]
    cmd = ["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete"] + target + \
        portsrc.game_cflags(ROOT) + [str(path)]
    out = subprocess.run(cmd, capture_output=True, text=True).stdout
    out = portsrc.slots_as_int(out)
    recs = {}
    cur = None
    for ln in out.splitlines():
        if ln.startswith("*** Dumping AST Record Layout"):
            cur = None
            continue
        m = LINE.match(ln)
        if m:
            off, ind, body = int(m.group(1)), len(m.group(2)), m.group(3)
            if ind == 1:  # the record line itself
                name = body.split()[-1]
                cur = None if name in recs else {"members": [], "size": None}
                if cur is not None:
                    recs[name] = cur
            elif ind == 3 and cur is not None:
                toks = body.split()
                cur["members"].append((toks[-1], off, " ".join(toks[:-1])))
            if cur is not None and ind >= 3:
                cur.setdefault("lines", []).append((off, ind, body))
            continue
        m = SIZE.search(ln)
        if m and cur is not None and cur["size"] is None:
            cur["size"] = int(m.group(1))
    return recs


def _dump_both(f):
    return f, dump(f, "gc"), dump(f, "host")


_CACHE = {}


def prefetch(files):
    """compile every file's two layout dumps on all cores;
    the checking loops then read _CACHE.  Single files stay in-process."""
    import concurrent.futures
    import os
    files = [str(f) for f in files if str(f) not in _CACHE]
    if len(files) < 4:
        return
    with concurrent.futures.ProcessPoolExecutor(max_workers=min(len(files), int(os.environ.get("SOA_JOBS", "4")))) as ex:
        for f, g, h in ex.map(_dump_both, files, chunksize=4):
            _CACHE[f] = (g, h)


def dumps(f):
    f = str(f)
    if f not in _CACHE:
        _CACHE[f] = (dump(f, "gc"), dump(f, "host"))
    return _CACHE[f]


def sizes(rec):
    """member name -> GC size (next member's offset - this one's, last = sizeof - off)"""
    out = {}
    ms = rec["members"]
    for i, (n, o, _) in enumerate(ms):
        end = ms[i + 1][1] if i + 1 < len(ms) else rec["size"]
        out[n] = end - o
    return out


_TEXT = {}


def _typeused(f, name):
    """does file f mention record `name` outside its own definition (a variable, parameter, cast,
    sizeof, a field of another record)?  A typedef nobody names is dead code."""
    f = str(f)
    k = ("T", f)
    if k not in _TEXT:
        t = pathlib.Path(f).read_text(errors="replace")
        t = re.sub(r"/\*.*?\*/|//[^\n]*", " ", t, flags=re.S)
        _TEXT[k] = t
    t = _TEXT[k]
    body = r"\{(?:[^{}]|\{(?:[^{}]|\{[^{}]*\})*\})*\}"  # a brace block, three levels deep
    n = re.escape(name)
    t = re.sub(r"typedef\s+struct\s*\w*\s*" + body + r"\s*" + n + r"\s*;", " ", t)   # typedef struct [Tag] {..} Name;
    t = re.sub(r"struct\s+" + n + r"\s*" + body + r"\s*;", " ", t)                      # struct Name {..};
    return re.search(r"\b%s\b" % re.escape(name), t) is not None


def _uses(f, member):
    """is `member` accessed (`->member` / `.member`) anywhere in file f (comments stripped)?
    Text, not types: a generic member name (x, w, work) counts as used when ANY record's is.  Cached per file."""
    f = str(f)
    if f not in _TEXT:
        t = pathlib.Path(f).read_text(errors="replace")
        t = re.sub(r"/\*.*?\*/|//[^\n]*", " ", t, flags=re.S)
        _TEXT[f] = set(re.findall(r"(?:->|\.)\s*(\w+)", t))
    return member in _TEXT[f]


# --mld: records handed out by the MLD loaders.  An MLD image is DISC data: every pointer in it is a 32-bit
# slot (the PC loader keeps the 4-byte layout, handles in the slots).  A TU that declares the loader's result as `T*` and
# gives T a native pointer member (or an 8-byte-aligned neighbour of one) reads the image's later fields at the wrong
# bytes.
MLD_LOADERS = r"mldLoad\w*|mldBuild\w*|mllEntryData|resLoadFile|sysMldLoad\w*"


def mldcheck(a):
    # --njp = --mld plus every record named as the T of NJP(T, rec->args|argsB|link|unk20) in the file: a placement
    # record's data list is DISC bytes.
    bad = 0
    prefetch(a.files)
    for f in a.files:
        txt = pathlib.Path(f).read_text(errors="replace")
        txt = re.sub(r"/\*.*?\*/|//[^\n]*", " ", txt, flags=re.S)
        names = set(re.findall(r"\b(\w+)\s*\*\s*(?:%s)\s*\(" % MLD_LOADERS, txt))
        names |= set(re.findall(r"\(\s*(\w+)\s*\*\s*\)\s*(?:%s)\s*\(" % MLD_LOADERS, txt))
        if getattr(a, "njp", False):
            # a record read through NJP(T, rec->args|argsB|link|unk20) is a placement record's DATA list: disc bytes
            # (NJP(T, x->obj) / NJP(T, x->work...) are runtime tasks reached by handle: native pointers are right there)
            names |= set(re.findall(r"\bNJ[PU]\s*\(\s*(\w+)\s*,\s*[\w\->\.\[\]\s]*?(?:->|\.)\s*(?:args|argsB|link|unk20)\s*\)", txt))
        names -= {"void", "char", "u8", "u16", "u32", "s8", "s16", "s32", "f32", "const", "unsigned", "int", "short", "long"}
        g, h = dumps(f)
        for n in sorted(names):
            if n not in g or n not in h or g[n]["size"] is None:
                continue
            ho = {m: o for m, o, _ in h[n]["members"]}
            drift = ["@GC 0x%X %s host 0x%X (%s)" % (o, m, ho[m], t) for m, o, t in g[n]["members"] if ho.get(m) != o]
            if g[n]["size"] != h[n]["size"]:
                drift.append("sizeof GC 0x%X host 0x%X" % (g[n]["size"], h[n]["size"]))
            if drift:
                bad += 1
                print("%s:%s (an MLD loader's result) DRIFT: %s" % (f, n, "; ".join(drift[:5])))
    print("viewcheck --mld: %d record(s) with a native layout" % bad, file=sys.stderr)
    return 1 if bad else 0


def peers(a):
    groups = {}
    for g in a.group:
        names = g.split(",")
        for n in names:
            groups[n] = names[0]
    pairs_ok = []  # explicit (file basename, name) sets
    for p in a.pair:
        pairs_ok.append({tuple(x.rsplit(":", 1)) for x in p.split(",")})
    # --globals: EVIDENCE of one block = the same extern global declared as a pointer to a record in two
    # files (`extern BtlCurA* btlCupil;` / `extern BtlCurB* btlCupil;`).  The views then pair whatever their type names are.
    fglob = {}  # (file basename, record name) -> the global's name
    if getattr(a, "globals", False):
        bysym = {}
        for f in a.files:
            txt = pathlib.Path(f).read_text(errors="replace")
            for m in re.finditer(r"^\s*extern\s+(?:const\s+)?(?:struct\s+)?(\w+)\s*\*\s*(\w+)\s*;", txt, re.M):
                bysym.setdefault(m.group(2), set()).add((pathlib.Path(f).name, m.group(1)))
            # the global may also be the OBJECT itself (`extern ScptVM gScpt;`, `extern T tbl[];`): another view
            # of the same symbol in another TU is one block as well (gScpt has ~12 record views, none a pointer)
            for m in re.finditer(r"^\s*extern\s+(?:const\s+)?(?:struct\s+)?(\w+)\s+(\w+)\s*(?:\[[^\]]*\])?\s*;", txt, re.M):
                if m.group(1) not in ("u8", "u16", "u32", "s8", "s16", "s32", "f32", "f64", "char", "int", "short", "long", "void",
                                      "unsigned", "signed", "float", "double", "bool", "BOOL", "u64", "s64", "uptr", "sptr"):
                    bysym.setdefault(m.group(2), set()).add((pathlib.Path(f).name, m.group(1)))
        for sym, fl in bysym.items():
            if len({b for b, _ in fl}) >= 2:
                for k in fl:
                    fglob.setdefault(k, sym)
        # CHAIN evidence.  `gWshop->work` is the same block in every TU that declares `extern WshopCtx* gWshop`, but
        # `work`'s record is reached through a MEMBER.  So a record that is the pointee of a pointer member (same name,
        # same GC offset) of two files' views of one proven global is one block too: key "sym->member@off".
        byfile = {}
        for (b, rec), sym in list(fglob.items() if getattr(a, "chain", False) else []):
            byfile.setdefault(b, []).append((rec, sym))
        if byfile:
            prefetch(a.files)
        for f in a.files:
            b = pathlib.Path(f).name
            if b not in byfile:
                continue
            g, h = dumps(f)
            for rec, sym in byfile[b]:
                if rec not in g:
                    continue
                for mname, off, t in g[rec]["members"]:
                    if "*" not in t:
                        continue
                    pt = re.sub(r"\b(const|struct|volatile)\b|[*\s]", " ", t).split()
                    if len(pt) == 1 and pt[0] in g and pt[0] in h and pt[0] != rec:
                        fglob.setdefault((b, pt[0]), "%s->%s@0x%X" % (sym, mname, off))
        # ... but only where the chain key is seen in >= 2 files
        cnt = {}
        for (b, rec), sym in fglob.items():
            if "->" in sym:
                cnt.setdefault(sym, set()).add(b)
        for k in [k for k, sym in fglob.items() if "->" in sym and len(cnt[sym]) < 2]:
            del fglob[k]
    seen = {}  # key -> list of (file, name, gcrec, hostrec)
    unproven = set()
    skipped = {}
    grp = {}
    prefetch(a.files)
    for f in a.files:
        g, h = dumps(f)
        for vname, vr in g.items():
            if vname not in h or vr["size"] is None or not vr["members"]:
                continue
            key = groups.get(vname, vname)
            gk = fglob.get((pathlib.Path(f).name, vname))
            if gk:
                key = "global " + gk
            if a.view and vname not in a.view and key not in a.view:
                continue
            seen.setdefault(key, []).append((f, vname, vr, h[vname]))
    bad = 0
    for key, lst in sorted(seen.items()):
        if len(lst) < 2:
            continue
        for i in range(len(lst)):
            for j in range(i + 1, len(lst)):
                fa, na, ga, ha = lst[i]
                fb, nb, gb, hb = lst[j]
                if fa == fb and na == nb:
                    continue
                if fa != fb and na == nb and not a.same_name and na not in groups \
                        and fglob.get((pathlib.Path(fa).name, na)) is None:
                    # same name, different files: needs evidence
                    ident = [(n, o) for n, o, _ in ga["members"]] == [(n, o) for n, o, _ in gb["members"]] \
                        and ga["size"] == gb["size"]
                    expl = any((pathlib.Path(fa).name, na) in s_ and (pathlib.Path(fb).name, nb) in s_ for s_ in pairs_ok)
                    if not ident and not expl:
                        unproven.add("%s:%s ~ %s:%s" % (fa, na, fb, nb))
                        continue
                sa, sb = sizes(ga), sizes(gb)
                ga_all, ha_all = dumps(fa)
                gb_all, hb_all = dumps(fb)
                hao = {n: o for n, o, _ in ha["members"]}
                hbo = {n: o for n, o, _ in hb["members"]}
                hat = {n: t for n, o, t in ha["members"]}
                hbt = {n: t for n, o, t in hb["members"]}
                gbo = {o: n for n, o, _ in gb["members"]}
                drift = []
                live = False  # some drifting member is accessed (`->n` / `.n`) in BOTH files
                one = False   # ... in exactly one of them
                for n, o, _ in ga["members"]:
                    m = gbo.get(o)
                    if m is None or sa[n] != sb[m]:
                        continue
                    d = None
                    if hao[n] != hbo[m]:
                        d = "@GC 0x%X: %s.%s host 0x%X vs %s.%s host 0x%X" % (o, na, n, hao[n], nb, m, hbo[m])
                    elif wide(hat[n]) != wide(hbt[m]):
                        # the canon mode's WIDTH rule: a native pointer over a peer's 32-bit slot at the SAME host offset
                        d = "@GC 0x%X: WIDTH %s.%s %s vs %s.%s %s" % (o, na, n, hat[n], nb, m, hbt[m])
                    elif "*" in hat[n] and "*" in hbt[m]:
                        # same slot, both pointers, but the ELEMENTS scale differently GC -> host: `s32* posA`
                        # (4 -> 4) over the builder's `Vec3f** pos` (4 -> 8): posA[k] reads half a host pointer.
                        # Only pointer elements against non-pointer ones: two partial views of one record pointee
                        # differ in size all the time (harmless unless indexed).
                        pa, pb = pointee(hat[n], ga_all, ha_all), pointee(hbt[m], gb_all, hb_all)
                        if pa and pb and (pa == (4, 8)) != (pb == (4, 8)) and pa[0] * pb[1] != pb[0] * pa[1]:
                            d = "@GC 0x%X: POINTEE %s.%s %s (GC %d, host %d) vs %s.%s %s (GC %d, host %d)" % (
                                o, na, n, hat[n], pa[0], pa[1], nb, m, hbt[m], pb[0], pb[1])
                    if d:
                        ua, ub = _uses(fa, n), _uses(fb, m)
                        live |= ua and ub
                        one |= ua != ub
                        drift.append(d + ("" if ua and ub else "   [%s]" % ("used in A only" if ua else "used in B only" if ub else "unused"))
                                     if a.globals else d)
                if drift and a.globals and not (_typeused(fa, na) and _typeused(fb, nb)):
                    live = False
                    drift.append("[unreferenced typedef in %s]" % ("A" if not _typeused(fa, na) else "B"))
                    unref = True
                else:
                    unref = False
                szd = None
                if ga["size"] == gb["size"] and ha["size"] != hb["size"]:
                    szd = "GC sizeof 0x%X both, host sizeof 0x%X vs 0x%X" % (ga["size"], ha["size"], hb["size"])
                    drift.append(szd)
                if drift and a.globals and not a.all_drifts and not live:
                    # a drift on a member nobody reads through both views is not a bug yet
                    cls = "DEADTYPE" if unref else "ONESIDED" if one else "SIZEONLY" if szd and len(drift) == 1 else "UNUSED"
                    skipped[cls] = skipped.get(cls, 0) + 1
                    if a.verbose:
                        print("%s %s:%s vs %s:%s" % (cls, fa, na, fb, nb))
                    continue
                if drift and a.globals:
                    # one block per distinct (record names, drift lines); the files are listed under it
                    bad += 1
                    grp.setdefault((na, nb, tuple(drift), fglob.get((pathlib.Path(fa).name, na)) or ""), []).append((fa, fb))
                elif drift:
                    bad += 1
                    print("%s:%s vs %s:%s DRIFT (%d):" % (fa, na, fb, nb, len(drift)))
                    for d in drift[:8]:
                        print("    " + d)
                    if len(drift) > 8:
                        print("    ... %d more" % (len(drift) - 8))
                elif a.verbose:
                    print("%s:%s vs %s:%s ok" % (fa, na, fb, nb))
    for (na, nb, drift, sym), fl in sorted(grp.items()):
        print("%s vs %s via `%s`: %d pair(s), DRIFT (%d):" % (na, nb, sym, len(fl), len(drift)))
        for d in drift[:8]:
            print("    " + d)
        if len(drift) > 8:
            print("    ... %d more" % (len(drift) - 8))
        fa_s = sorted({x for x, _ in fl})
        fb_s = sorted({y for _, y in fl})
        print("    A: " + " ".join(fa_s[:12]) + (" (+%d)" % (len(fa_s) - 12) if len(fa_s) > 12 else ""))
        print("    B: " + " ".join(fb_s[:12]) + (" (+%d)" % (len(fb_s) - 12) if len(fb_s) > 12 else ""))
    for u in sorted(unproven):
        print("viewcheck --peers: unproven same-name pair, not compared: " + u, file=sys.stderr)
    print("viewcheck --peers: %d drifting pair(s)" % bad, file=sys.stderr)
    if skipped:
        print("viewcheck --peers: not listed (no drifting member read through both views; --all-drifts lists them): " +
              ", ".join("%s %d" % kv for kv in sorted(skipped.items())), file=sys.stderr)
    return 1 if bad else 0


# HOST-POINTER families.  A local view `u8 pad[N]; T later;` over a block whose first
# members are native pointers on the host (the task node header: 4 pointers, 0x24 GC / 0x38 host;
# the scptH* request block: pointers at +8/+0xC) reads `later` at the GC offset instead of the
# canonical record's host offset.  The canon modes above admit a view by its pairing with named
# canonical members; this mode needs no pairing: it maps EVERY view member's GC offset through the
# canonical record's flattened leaf layout (nested structs and pointer arrays included), and
# compares with where the host put the member.
#
# family = (name, canonical HEADER:STRUCT, shape(view)->bool, evidence regex over the TU text)
# A record is LISTED when it is shape-admitted AND its TU matches the evidence regex; shape-admitted
# records in other TUs are counted on stderr (--all lists them).
def _lead_pad(vr):
    m = vr["members"]
    if not m or m[0][1] != 0 or not m[0][2].startswith(("u8[", "unsigned char[", "char[")):
        return 0
    return sizes(vr)[m[0][0]]


def _shape_task(vr):
    # any record: the task family is admitted by EVIDENCE (_fed_task), not by shape: `u8 pad[0x24]; ...`
    # is the commonest shape in the tree, mostly in unrelated tables / records
    return True


def _shape_scpth(vr):
    # a request-block view: a leading pad hiding the pointer slots at +8/+0xC, size 0x1C..0x48
    sz = vr["size"] or 0
    p = _lead_pad(vr)
    return 0x1C <= sz <= 0x48 and 0x09 <= p <= 0x1C and len(vr["members"]) >= 2


def _shape_taskptr(vr):
    # a leading `u8 pad[0x24..0x3C]` followed by a native POINTER member right at the pad's end.
    # Not proof of a task node (a plain table row has it too) -- the 'taskptr' family is
    # the candidate list for task views that the allocator evidence (_fed_task) cannot reach.
    p = _lead_pad(vr)
    ms = [m for m in vr["members"] if m[1] == p]
    return 0x24 <= p <= 0x3C and len(vr["members"]) >= 2 and bool(ms) and "*" in ms[0][2]


def _shape_taskhdr(vr):
    # a small view that names a header BYTE field (flags / state, GC 0x18 / 0x19) behind a leading pad:
    # `u8 pad00[0x18]; u8 flags; u8 state;` (btlRootTaskMain): the host keeps flags at 0x28
    p = _lead_pad(vr)
    return 0x04 <= p <= 0x18 and (vr["size"] or 0) <= 0x40 and \
        any(o in (0x18, 0x19) and t in ("u8", "s8", "char", "unsigned char") for n, o, t in vr["members"])


ALLOCS = r"(?:taskNewChild\w*|tasSetTask\w*|tasFind\w*)"


_INC = {}


def expanded(text, depth=3):
    """the TU text plus the headers it includes (include/ only, `depth` levels): a record declared in a
    header is seen by every including TU"""
    out = [text]
    for m in re.finditer(r'^\s*#\s*include\s+"([^"]+)"', text, re.M):
        h = m.group(1)
        if h not in _INC:
            try:
                _INC[h] = (ROOT / "include" / h).read_text(errors="replace")
            except OSError:
                _INC[h] = ""
        if depth > 1 and _INC[h]:
            out.append(expanded(_INC[h], depth - 1))
        else:
            out.append(_INC[h])
    return "\n".join(out)


_ASSIGN = re.compile(r"([\w.>\[\]-]*?(\w+))\s*=\s*(?:\(\s*\w+\s*\*\s*\)\s*)?" + ALLOCS + r"\s*\(")
_CALL = re.compile(ALLOCS + r"\s*\(([^;]*?)\)\s*;", re.S)
_NOT_FN = {"void", "NULL", "sizeof", "u8", "u16", "u32", "s8", "s16", "s32", "f32"}


def task_globals(files):
    """project-wide evidence for _fed_task: (variable names assigned from a task allocator, function names
    passed to one as the node handler) over all the TUs given.  A view declared in a header can be
    allocated in another TU than the ones reading it."""
    gv, gf = set(), set()
    for f in files:
        try:
            txt = pathlib.Path(f).read_text(errors="replace")
        except OSError:
            continue
        for m in _ASSIGN.finditer(txt):
            gv.add(m.group(2))
        for m in _CALL.finditer(txt):
            gf.update(x for x in re.findall(r"\b[A-Za-z_]\w*\b", m.group(1)) if x not in _NOT_FN)
    # compiled ONCE: hundreds of names x every TU
    pv = re.compile(r"^(?:extern\s+)?(?:const\s+)?(\w+)\s*\*\s*(?:" + "|".join(map(re.escape, sorted(gv))) +
                    r")\b\s*[;=\[]", re.M) if gv else None
    pf = re.compile(r"\b(?:" + "|".join(map(re.escape, sorted(gf))) +
                    r")\s*\(\s*(?:const\s+)?(\w+)\s*\*\s*\w*\s*[,)]") if gf else None
    return pv, pf


def _fed_task(text, pv=None, pf=None):
    """type names the TU hands to / receives from the task system (EVIDENCE that the record is a task-node
    view): (a) a prototype / cast / assignment turning an allocator's result into T*, (b) the first
    parameter type of a function passed to an allocator as the node handler, (c) the declared type of a
    variable some TU assigns from an allocator (gv; file-scope declarations only across TUs), (d) the
    handler's parameter type for handlers passed in another TU (gf).  Text heuristics: a handler reached
    through a table or a macro is not seen (not proven absent)."""
    full = expanded(text)
    t = set()
    for m in re.finditer(r"\b(\w+)\s*\*\s*" + ALLOCS + r"\s*\(", full):  # T* taskNewChild(...)  prototype
        t.add(m.group(1))
    for m in re.finditer(r"\(\s*(\w+)\s*\*\s*\)\s*" + ALLOCS + r"\s*\(", full):  # (T*)taskNewChild(
        t.add(m.group(1))
    for m in _ASSIGN.finditer(text):
        v = m.group(2)  # V = taskNewChild(...): V's declared type = the LAST declaration of V before the
        if m.group(1) != v:  # assignment (a local `p` of another function must not leak in); `a->b = ...`: skip
            continue
        last = None
        for d in re.finditer(r"\b(\w+)\s*\*\s*" + re.escape(v) + r"\b\s*[;,)=\[]", text[:m.start()]):
            last = d.group(1)
        if last:
            t.add(last)
    for pat in (pv, pf):
        if pat:
            for d in pat.finditer(full):
                t.add(d.group(1))
    # handlers passed to an allocator IN THIS TU (the global pattern covers other TUs' handlers too)
    fns = set()
    for m in _CALL.finditer(full):
        fns.update(x for x in re.findall(r"\b[A-Za-z_]\w*\b", m.group(1)) if x not in _NOT_FN)
    if fns:
        for d in re.finditer(r"\b(?:" + "|".join(map(re.escape, sorted(fns))) + r")\s*\(\s*(?:const\s+)?(\w+)\s*\*\s*\w*\s*[,)]", full):
            t.add(d.group(1))
    return t - {"void", "Node", "TaskHdr", "TaskNode", "char", "u8", "s32", "u32", "f32", "s16", "u16", "s8", "u32"}


HOSTPTR_OPTIN = {"taskhdr"}  # noisy candidate list, only with --family taskhdr

# records that the scpth shape and TU evidence admit, but that are no hook request block at all.  Keyed by
# record name; --view NAME still checks one.  Remove an entry if its record changes meaning.
SCPTH_NOT_HOOK = {
    "HitInfo": "extern HitInfo hitContact, a collision global",
    "MfAPlace": "a FldObjRec view with NJPTR slots, covered by the FldObjRec sweep",
    "GameState": "gGameState{pad00[0x18]; state}, a global",
    "ScptWork": "the quad-burst opcode's own 0x88-byte work block, its pointers ARE native",
    "GeffObj": "an NJS_OBJECT node as effNodeResolveAt returns it (sb_scene_geff_verbs.c)",
}


HOSTPTR_FAMILIES = [
    ("task", "include/game/sys/sys_task.h:TaskNode", _shape_task,
     re.compile(r"\b(?:" + ALLOCS + r")\b"), _fed_task),
    ("taskptr", "include/game/sys/sys_task.h:TaskNode", _shape_taskptr, re.compile(r"(?!x)x"), None),
    ("taskhdr", "include/game/sys/sys_task.h:TaskNode", _shape_taskhdr,
     re.compile(r"\b(?:tasSetTask\w*|taskNewChild\w*|tasKill|waitFrame|TaskHdr|Task)\b"), None),
    ("scpth", "include/game/script/scpt_vm.h:ScptHouseMsg", _shape_scpth,
     re.compile(r"\b(?:scptH\w+|ScptHouseMsg|ScptHook|scptHook\w*|fld\w*Hook\w*|scptMsgPost\w*)\b"), None),
]


def leaves(rec):
    """flattened leaf members of a dumped record: [(name, off, type, extent)] (extent = distance to the
    next leaf, so it includes tail padding; an array leaf's extent covers all its elements)"""
    ls = rec.get("lines", [])
    out = []
    for i, (off, ind, body) in enumerate(ls):
        nxt = ls[i + 1][1] if i + 1 < len(ls) else 0
        if nxt > ind:
            continue  # a struct/union member: its own leaves follow
        toks = body.split()
        out.append([toks[-1], off, " ".join(toks[:-1]), 0])
    for i, l in enumerate(out):
        end = out[i + 1][1] if i + 1 < len(out) else rec["size"]
        l[3] = max(end - l[1], 0)
    return out


def _arrn(t):
    m = re.search(r"\[(\d+)\]$", t)
    return int(m.group(1)) if m else 0


def leafmap(cg, ch):
    """(gc, host) leaf lists of one canonical record, zipped; None when the two builds disagree"""
    lg, lh = leaves(cg), leaves(ch)
    if len(lg) != len(lh) or [l[0] for l in lg] != [l[0] for l in lh]:
        return None
    return list(zip(lg, lh))


def host_of(lm, gsize, hsize, o):
    """the host offset the canonical record gives the byte at GC offset `o`; (host_off, is_ptr_slot_start, GC leaf)"""
    if o >= gsize:
        # past the canonical record: only its FIRST byte (the sized node's payload start) has a known
        # host offset; deeper payload members sit where the PAYLOAD record puts them (None = unchecked)
        return (hsize, False) if o == gsize else (None, False)
    for g, h in lm:
        if g[1] <= o < g[1] + max(g[3], 1):
            n = _arrn(g[2]) or 1
            ge, he = g[3] // n, h[3] // n
            i, r = divmod(o - g[1], ge or 1)
            isptr = "*" in g[2].replace("(*)", "*") and r == 0
            return h[1] + i * he + r, isptr
    return o, False


def kind6_cmds(files):
    """record names that are the COMMAND parameter of a geff verb handler (kind-6 hook blocks, never the
    kind-7 ScptHouseMsg).  Handlers = the names in any `sbGeffVerbTable` initialiser of the files given; their parameter
    record is read from every definition / prototype `<ret> NAME(<T0>* m, <T>* c)` in the files given."""
    texts = []
    for f in files:
        try:
            texts.append(pathlib.Path(f).read_text(errors="replace"))
        except OSError:
            pass
    names = set()
    for t in texts:
        m = re.search(r"\bsbGeffVerbTable\s*\[[^\]]*\]\s*=\s*\{(.*?)\n\};", t, re.S)
        if m:
            names |= set(re.findall(r"\(\s*SbGeffVerbFn\s*\)\s*(\w+)", m.group(1)))
    if not names:
        return set()
    rx = re.compile(r"\b(?:s32|int)\s+(" + "|".join(map(re.escape, sorted(names))) +
                    r")\s*\(\s*[^,()]*,\s*(?:const\s+)?(?:struct\s+)?(\w+)\s*\*\s*\w*\s*\)")
    out = set()
    for t in texts:
        out |= {m.group(2) for m in rx.finditer(t)}
    return out - {"void", "u8", "s32", "u32", "char"}


def hostptr(a):
    fams = [f for f in HOSTPTR_FAMILIES if (f[0] in a.family) or (not a.family and f[0] not in HOSTPTR_OPTIN)]
    k6 = kind6_cmds(a.files) if any(f[0] == "scpth" for f in fams) else set()
    tg = task_globals(a.files)
    prefetch(a.files)
    rc = 0
    for fname, canon, shape, ev, fed in fams:
        hdr, cname = canon.split(":")
        tmp = pathlib.Path("/tmp") / ("viewcheck_%d.c" % __import__("os").getpid())
        tmp.write_text('#include "%s"\nvoid* viewcheck_use(void) { static %s c; return &c; }\n'
                       % (hdr.replace("include/", "", 1), cname))
        cg, ch = dump(tmp, "gc").get(cname), dump(tmp, "host").get(cname)
        tmp.unlink()
        if cg is None:
            sys.exit("canonical %s not found via %s" % (cname, hdr))
        lm = leafmap(cg, ch)
        if lm is None:
            sys.exit("canonical %s: GC and host leaf lists differ" % cname)
        # the canonical header's host end (TaskNode.hdr -> .slot); 0 when the record has no header member
        hdr_end = 0
        if cname == "TaskNode":
            hdr_end = next(o for n, o, t in ch["members"] if n == "slot")
        print("== hostptr[%s] vs %s (GC 0x%X, host 0x%X)" % (fname, cname, cg["size"], ch["size"]))
        seen, quiet, bad, verbs, nothook = {}, 0, 0, set(), set()
        for f in a.files:
            g, h = dumps(f)
            try:
                text = pathlib.Path(f).read_text(errors="replace")
            except OSError:
                text = ""
            fedset = fed(text, *tg) if fed else None
            evid = fedset is not None or fname == "taskptr" or bool(ev.search(text))  # a fed family: the fed gate below IS the evidence
            for vname, vr in g.items():
                if vname not in h or vname == cname or vr["size"] is None:
                    continue
                if a.view and vname not in a.view:
                    continue
                if not (a.view or shape(vr)):
                    continue
                if fedset is not None and not a.view and vname not in fedset:
                    continue
                if fname == "scpth" and not a.view and vname in k6:
                    verbs.add(vname)  # a kind-6 geff verb command block, not ScptHouseMsg
                    continue
                if fname == "scpth" and not a.view and vname in SCPTH_NOT_HOOK:
                    nothook.add(vname)
                    continue
                vs = sizes(vr)
                hv = {n: (o, t) for n, o, t in h[vname]["members"]}
                drift = []
                for n, o, t in vr["members"]:
                    if t.startswith(("u8[", "unsigned char[", "char[")):
                        continue
                    want, isptr = host_of(lm, cg["size"], ch["size"], o)
                    ho, ht = hv[n]
                    if want is None:
                        continue
                    if ho != want:
                        # HEADER OVERLAP: the view parks a payload / work member inside the canonical
                        # record's header bytes (it is written over live header fields); HEADER FIELD: a
                        # header member (flags/state/next/...) read from the wrong bytes; untagged: the member
                        # merely sits at another offset of the node (a payload view: harmless while every user
                        # shares that view)
                        hot = " [HEADER OVERLAP]" if hdr_end and want >= hdr_end > ho else \
                            (" [HEADER FIELD]" if hdr_end and want < hdr_end else "")
                        drift.append("%s @GC 0x%X: host 0x%X, %s puts that byte at host 0x%X (%+d)%s%s"
                                     % (n, o, ho, cname, want, ho - want, "; pointer slot there" if isptr else "", hot))
                    elif isptr and not wide(ht) and vs[n] == 4:
                        drift.append("%s @GC 0x%X: WIDTH %s over a native pointer slot of %s" % (n, o, ht, cname))
                if not drift:
                    if a.verbose:
                        print("%s: %s ok" % (f, vname))
                    continue
                if not (evid or a.all or a.view):
                    quiet += 1
                    continue
                seen.setdefault((vname, tuple(drift)), []).append(f)
        for (vname, drift), fl in seen.items():
            bad += 1
            more = "" if len(fl) == 1 else " [+%d more file(s): %s]" % (len(fl) - 1, ", ".join(pathlib.Path(x).name for x in fl[1:4]) + (", ..." if len(fl) > 4 else ""))
            print("%s: %s DRIFTS from %s (%d)%s:" % (fl[0], vname, cname, len(drift), more))
            for d in drift[:6]:
                print("    " + d)
            if len(drift) > 6:
                print("    ... %d more" % (len(drift) - 6))
        print("== hostptr[%s]: %d drifting record(s)%s%s" % (fname, bad, "" if not quiet else
              "; %d more shape-admitted record(s) in TUs without %s evidence (--all)" % (quiet, fname),
              "" if not verbs else "; %d kind-6 geff verb command record(s) not checked against ScptHouseMsg (%s)"
              % (len(verbs), ", ".join(sorted(verbs))))
              + ("" if not nothook else "; %d read-and-cleared record(s) skipped (SCPTH_NOT_HOOK: %s)"
                 % (len(nothook), ", ".join(sorted(nothook)))), file=sys.stderr)
        rc |= 1 if bad else 0
    return rc


# regression fixtures for --hostptr.  Each BAD case must be reported, each OK case must stay silent;
# otherwise `viewcheck.py --selftest` exits 1.
_SELFTEST = {
    # a task view `{u8 pad00[0x24]; void* work;}`
    "bad_savept.c": ("Task", '''#include "types.h"
typedef struct Task { u8 pad00[0x24]; void* work; } Task;
Task* taskNewChild(s32, void (*)(void));
extern Task* saveScreenTask; extern s32 tasLayerUi;
void saveScreenTaskProc(void);
void saveScreenTaskNew(void) { saveScreenTask = taskNewChild(tasLayerUi, saveScreenTaskProc); saveScreenTask->work = 0; }
'''),
    # the view is in a header, the node is allocated in ANOTHER TU (cross-TU evidence)
    "bad_gfxroot_a.c": ("GfxRoot", '''#include "types.h"
typedef struct GfxRoot { u8 pad00[0x24]; void* state; } GfxRoot;
extern GfxRoot* sbCmdTask;
void use(void) { sbCmdTask->state = 0; }
'''),
    "bad_gfxroot_b.c": (None, '''#include "types.h"
typedef struct Other { void* a; } Other;
extern Other* sbCmdTask;
void* tasSetTask(s32, void*);
void mk(void) { sbCmdTask = tasSetTask(0, 0); }
'''),
    # `u8 pad[0x1C]; s32 unk1C` over the scptH* request block
    "bad_geffsrc.c": ("GeffSrc", '''#include "types.h"
typedef struct GeffSrc { u8 pad[0x1C]; s32 unk1C; s32 unk20; } GeffSrc;
s32 scptHopen(void);
s32 lvl(GeffSrc* s) { return s->unk1C + scptHopen(); }
'''),
    # controls: correct shapes and an unrelated table row must stay silent
    "ok_fixed.c": (None, '''#include "types.h"
#include "game/sys/sys_task.h"
typedef struct Task { TaskHdr hdr; void* work; } Task;
Task* taskNewChild(s32, void (*)(void));
void f(void) { Task* t = taskNewChild(0, 0); t->work = 0; }
typedef struct GeffSrc { u32 a; s32 b; void* c; void* d; u8 e[8]; s32 f; s32 unk1C; s32 unk20; } GeffSrc;
s32 g(GeffSrc* s) { return s->unk1C; }
'''),
    # a kind-6 geff verb's command view in a TU that names scptHook*: its block is a pointer-free ScptTaskMsg,
    # not ScptHouseMsg -> silent.  The same shape NOT named by the table is still listed.
    "ok_geffverb.c": (None, '''#include "types.h"
typedef s32 (*SbGeffVerbFn)(void*, void*);
typedef struct { SbGeffVerbFn fn; s32 instant; } SbGeffVerbEntry;
typedef struct GeffFadeCmd { u8 pad00[0x1C]; u32 frames; } GeffFadeCmd;
s32 sbGeffVerbFadeIn(void* m, GeffFadeCmd* c) { return c->frames != 0; }
const SbGeffVerbEntry sbGeffVerbTable[2] = {
    { 0, 0 },
    { (SbGeffVerbFn)sbGeffVerbFadeIn, 1 },
};
void* scptHookFindFrom(u32, u32, u32);
'''),
    "bad_geffnotverb.c": ("GeffOther", '''#include "types.h"
typedef struct GeffOther { u8 pad00[0x1C]; u32 frames; } GeffOther;
void* scptHookFindFrom(u32, u32, u32);
u32 rd(GeffOther* c) { return c->frames; }
'''),
    "ok_table.c": (None, '''#include "types.h"
typedef struct Row { u8 pad00[0x24]; s16* idx; } Row;   /* a data table, never a task node */
extern Row rows[4];
s16 h(void) { return rows[1].idx[0]; }
'''),
}


def _tsv_leaves():
    """global -> sorted GC offsets of its native-pointer slots: the UNION over every src-decl row of types.tsv (the rows are
    conflicting declarations of one object: one may call a slot u32, another a pointer; the port gives every view the
    union's layout).  The host offset is then derived the way the C struct lays itself
    out: plain bytes between the slots, each slot 8-aligned (btlState: the slot at GC 0x68 lands on host 0x78, not 0x74)."""
    sys.path.insert(0, str(soapaths.PORT / "tools"))
    import data2c  # noqa: E402

    def walk(t, g, out):
        if isinstance(t, str):
            if t == "ptr":
                out.add(g)
            return
        if t[0] == "arr":
            ge, _ = data2c.layout(t[2], 4)
            for i in range(min(t[1] or 0, 64)):
                walk(t[2], g + i * ge, out)
            return
        for go, (_, f) in zip(data2c.field_offsets(t, 4), t[1]):
            walk(f, g + go, out)

    rows = {}
    for ln in (soapaths.PORT / "data" / "types.tsv").read_text().splitlines():
        if ln.startswith("#") or ln.startswith("address"):
            continue
        c = ln.split("\t")
        if len(c) < 8 or not c[5] or c[6] != "src-decl":
            continue
        try:
            t = data2c.parse_desc(c[5])
        except ValueError:
            continue
        out = set()
        walk(t, 0, out)
        if out:
            m = re.match(r"extern in \d+ file\(s\): (\S+)", c[7])
            rows.setdefault(c[1], []).append((out, c[4], m.group(1) if m else None))
    return _Leaves(rows)


class _Leaves(dict):
    """global -> sorted GC offsets of its REAL (8-byte on the host) pointer slots.  types.tsv says `ptr` for a 4-byte
    NJPTR handle slot too, so the union of the rows over-reports.  A row
    whose record is laid out IDENTICALLY on the i386-GC and the x86_64 host (same size, every member at the same offset: only 4-byte
    handles can do that) contributes no slot.  A row whose record cannot be found in the declaring file (an anonymous struct, a
    function-local type) is kept.  Resolved per global on first use (a clang dump per declaring file).
    A global whose rows mix a native-pointer view and an NJPTR view keeps the union."""

    def __init__(self, rows):
        super().__init__()
        self._rows = rows
        self._done = {}

    def __contains__(self, g):
        return g in self._rows

    def __getitem__(self, g):
        if g not in self._done:
            slots = set()
            for out, rec, path in self._rows[g]:
                if not self._gc_shaped(rec, path) and not self._address_only(g, rec, path):
                    slots |= out
            self._done[g] = sorted(slots)
        return self._done[g]

    @staticmethod
    def _address_only(g, rec, path):
        """a bare `void * G` / `T * G` declaration whose declaring file only ever takes `&G` (resCtx: the
        C type there is a placeholder for an object another TU views as a texlist): no member or value of G is read there"""
        if not path or re.fullmatch(r"\w+", rec or ""):
            return False
        f = soapaths.locate(path)
        if not f.exists():
            return False
        txt = _strip(f.read_text(errors="replace"))
        uses = [m for m in re.finditer(r"\b%s\b" % re.escape(g), txt)]
        if not uses:
            return False
        for m in uses:
            ln0 = txt.rfind("\n", 0, m.start()) + 1
            ln1 = txt.find("\n", m.end())
            line = txt[ln0:ln1 if ln1 >= 0 else len(txt)]
            if line.lstrip().startswith("extern"):
                continue
            if not re.search(r"&\s*%s\b(?!\s*(\[|->|\.))" % re.escape(g), line):
                return False
        return True

    @staticmethod
    def _gc_shaped(rec, path):
        if not path or not re.fullmatch(r"\w+", rec or ""):
            return False
        f = soapaths.locate(path)
        if not f.exists():
            return False
        gd, hd = dumps(f)
        if rec not in gd or rec not in hd or gd[rec]["size"] != hd[rec]["size"]:
            return False
        return [(n, o) for n, o, _ in gd[rec]["members"]] == [(n, o) for n, o, _ in hd[rec]["members"]]


def _host_of_gc(slots, x):
    """host offset of the global's byte at GC offset x, or None when x falls inside a native pointer slot"""
    h = g = 0
    for s in slots:
        if s > x:
            break
        if s == x:  # x IS the slot (a native pointer member at the slot's GC offset): its host offset is 8-aligned
            return (h + (s - g) + 7) & ~7
        h += s - g
        h = (h + 7) & ~7
        if x < s + 4:
            return None
        h += 8
        g = s + 4
    return h + (x - g)


CAST = re.compile(r"\(\s*(?:struct\s+)?(\w+)\s*\*\s*\)\s*&\s*(\w+)\b(?!\s*(?:->|\.|\[))")  # `&G->m` / `&G.m` / `&G[i]` are members, not G
RAWOFF = re.compile(r"\(\s*(?:const\s+)?(?:u8|char|unsigned\s+char|uint8_t|s8)\s*\*\s*\)\s*&\s*(\w+)\s*\+\s*(0[xX][0-9a-fA-F]+|\d+)\b")
FUNCDEF = re.compile(r"^[A-Za-z_][\w \t\*]*?\b(\w+)\s*\(([^()]*)\)\s*\{", re.M)


def _strip(txt):
    return re.sub(r"/\*.*?\*/|//[^\n]*", " ", txt, flags=re.S)


def _param_records(plist):
    """record name of each parameter of a definition's parameter list, or None when it is not `[const] [struct] T *name`"""
    out = []
    for p in plist.split(","):
        m = re.match(r"\s*(?:const\s+)?(?:struct\s+)?(\w+)\s*\*\s*\w+\s*$", p)
        out.append(m.group(1) if m else None)
    return out


def _compiled(f):
    """the file the PORT compiles for f: port/override/<path> when src/<path> has an override (portsrc), else f itself"""
    try:
        rel = pathlib.Path(f).resolve().relative_to(ROOT / "src")
    except ValueError:
        return str(f)
    o = soapaths.PORT / "override" / rel
    return str(o) if o.exists() else str(f)


def _defs_index(files):
    """function name -> (file, [record name per parameter]) over the files the port COMPILES (an override wins over the src/ original);
    a name defined twice keeps the first"""
    idx = {}
    for f in sorted(set(_compiled(x) for x in files)):
        try:
            txt = _strip(pathlib.Path(f).read_text(errors="replace"))
        except OSError:
            continue
        for name, plist in FUNCDEF.findall(txt):
            if name not in idx and "*" in plist:
                idx[name] = (str(f), _param_records(plist))
    return idx


def _calls_with_global(txt, leaves):
    """yield (callee, argument index, global) for every `callee(.., &G, ..)` in txt (G a typed global with a native pointer slot)"""
    for m in re.finditer(r"\b(\w+)\s*\(", txt):
        depth, i, args, cur = 1, m.end(), [], []
        while i < len(txt) and depth:
            c = txt[i]
            if c == "(":
                depth += 1
            elif c == ")":
                depth -= 1
                if depth == 0:
                    break
            if c == "," and depth == 1:
                args.append("".join(cur))
                cur = []
            else:
                cur.append(c)
            i += 1
        args.append("".join(cur))
        for k, arg in enumerate(args):
            g = re.fullmatch(r"\s*&\s*(\w+)\s*", arg)
            if g and g.group(1) in leaves:
                yield m.group(1), k, g.group(1)


def _view_members(f, t, g, leaves, verbose, what):
    """list the members of record t (a record of file f) that drift against global g's host layout; returns the report lines"""
    gd, hd = dumps(f)
    if t not in gd or t not in hd:
        return []
    out = []
    hoff = {nm: o for nm, o, _ in hd[t]["members"]}
    for nm, o, ty in gd[t]["members"]:
        if nm.startswith("pad") or nm not in hoff:
            continue
        exp = _host_of_gc(leaves[g], o)
        if exp is None:
            if not wide(ty) and (verbose or _uses(f, nm)):
                out.append("%s: member %s (GC +0x%X) sits on a native pointer slot of %s" % (what, nm, o, g))
        elif hoff[nm] != exp and (verbose or _uses(f, nm)):
            out.append("%s: member %s GC +0x%X -> the global's host offset is 0x%X, the view's is 0x%X  [%s]" % (what, nm, o, exp, hoff[nm], ty))
    return out


def _tsv_plain_globals():
    """globals whose every src-decl row in types.tsv is POINTER-FREE (host layout = GC layout), as {name: []}
    (an empty slot list for _host_of_gc).  A cast of one to a view WITH native pointers shifts the view's later members on
    the host."""
    sys.path.insert(0, str(soapaths.PORT / "tools"))
    import data2c  # noqa: E402

    def hasptr(t):
        if isinstance(t, str):
            return t == "ptr"
        if t[0] == "arr":
            return hasptr(t[2])
        return any(hasptr(f) for _, f in t[1])

    seen, ptr = set(), set()
    for ln in (soapaths.PORT / "data" / "types.tsv").read_text().splitlines():
        if ln.startswith("#") or ln.startswith("address"):
            continue
        c = ln.split("\t")
        if len(c) < 8 or not c[5] or c[6] != "src-decl":
            continue
        try:
            t = data2c.parse_desc(c[5])
        except ValueError:
            continue
        seen.add(c[1])
        if hasptr(t):
            ptr.add(c[1])
    return {g: [] for g in seen - ptr}


def castcheck(a):
    """--casts (+ raw offsets and call sites): see the module docstring."""
    leaves = _tsv_leaves()
    plain = _tsv_plain_globals()
    prefetch(a.files)
    bad = 0
    defs_files = list(getattr(a, "defs", None) or [])
    if not defs_files:
        for sub in ("src/game", "src/ninja", "src/musyx", "port/override"):
            defs_files += [str(x) for x in soapaths.locate(sub).rglob("*.c")]
    defs = _defs_index(list(a.files) + defs_files)
    callee_files = set()
    for f in a.files:
        txt = _strip(pathlib.Path(f).read_text(errors="replace"))
        for callee, k, g in _calls_with_global(txt, leaves):
            d = defs.get(callee)
            if d and k < len(d[1]) and d[1][k]:
                callee_files.add(d[0])
    prefetch(sorted(callee_files))
    for f in a.files:
        txt = _strip(pathlib.Path(f).read_text(errors="replace"))
        casts = {}
        for t, g in CAST.findall(txt):
            if g in leaves or g in plain:
                casts[(t, g)] = casts.get((t, g), 0) + 1
        if casts:
            for (t, g), n in sorted(casts.items()):
                for line in _view_members(f, t, g, leaves if g in leaves else plain, a.verbose,
                                          "%s: cast (%s*)&%s (%dx)" % (f, t, g, n)):
                    print(line)
                    bad += 1
        raw = {}
        for g, n in RAWOFF.findall(txt):
            if g in leaves:
                raw[(g, int(n, 0))] = raw.get((g, int(n, 0)), 0) + 1
        for (g, n), cnt in sorted(raw.items()):
            exp = _host_of_gc(leaves[g], n)
            if exp is None:
                print("%s: raw offset (u8*)&%s + 0x%X (%dx): GC offset sits on a native pointer slot" % (f, g, n, cnt))
                bad += 1
            elif exp != n:
                print("%s: raw offset (u8*)&%s + 0x%X (%dx): the GC byte sits at host offset 0x%X, the access reads 0x%X" % (f, g, n, cnt, exp, n))
                bad += 1
        seen = set()
        for callee, k, g in _calls_with_global(txt, leaves):
            d = defs.get(callee)
            if not d or k >= len(d[1]) or not d[1][k] or (callee, k, g) in seen:
                continue
            seen.add((callee, k, g))
            for line in _view_members(d[0], d[1][k], g, leaves, a.verbose, "%s: %s(.. &%s ..) arg %d is a %s* of %s" % (f, callee, g, k, d[1][k], d[0])):
                print(line)
                bad += 1
    print("viewcheck --casts: %d drifting cast / raw-offset / call-site member(s)" % bad, file=sys.stderr)
    return 1 if bad else 0


def selftest():
    import tempfile
    d = pathlib.Path(tempfile.mkdtemp(prefix="viewcheck_st_"))
    files = []
    for n, (_, src) in _SELFTEST.items():
        (d / n).write_text(src)
        files.append(str(d / n))
    import io
    import contextlib
    ns = argparse.Namespace(files=files, view=None, family=["task", "scpth"], all=False, verbose=False)  # the EVIDENCE families; taskptr is shape-only (ok_table would be a candidate there)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        hostptr(ns)
    out = buf.getvalue()
    fail = 0
    for n, (rec, _) in _SELFTEST.items():
        hit = bool(re.search(r"%s: %s DRIFTS" % (re.escape(str(d / n)), rec), out)) if rec else \
            (str(d / n) + ":") in out
        want = n.startswith("bad_") and rec is not None
        if hit != want:
            fail += 1
            print("selftest FAIL: %s %s" % (n, "not reported" if want else "reported but must be silent"))
    for f in files:
        pathlib.Path(f).unlink()
    # --mld and --globals fixtures (the dead-typedef + member-use filters)
    fx = {
        "mld_bad.c": "typedef struct R { int a; struct S* sub; } R;\nR* mldLoadFromMem(void*);\n",
        "mld_ok.c": "typedef struct R { int a; unsigned int sub; } R;\nR* mldLoadFromMem(void*);\n",
        "g_a.c": "typedef struct T { int a; unsigned int p; int q; } T;\nextern T* gSym;\nint f(void) { return gSym->p + gSym->q; }\n",
        "g_b.c": "typedef struct T { int a; int* p; int q; } T;\nextern T* gSym;\nint g(void) { return (int)(long)gSym->p + gSym->q; }\n",
        "g_dead.c": "typedef struct T { int a; int* p; int q; } T;\nextern T* gSym;\n",
        # --chain: gCtx->work is one block; a native pointer at 0x8 shifts `q` on the host
        "c_a.c": "typedef struct W { int a; char* nm; int q; } W;\ntypedef struct C { void* hdr; W* work; } C;\nextern C* gCtx;\nint f(void) { return gCtx->work->q + (int)(long)gCtx->work->nm; }\n",
        "c_b.c": "typedef struct W { int a; unsigned int nm; int q2; } W;\ntypedef struct C { void* hdr; W* work; } C;\nextern C* gCtx;\nint g(void) { return gCtx->work->q2 + gCtx->work->nm; }\n",
    }
    for n, src in fx.items():
        (d / n).write_text(src)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        mldcheck(argparse.Namespace(files=[str(d / "mld_bad.c"), str(d / "mld_ok.c")]))
    out = buf.getvalue()
    if "mld_bad.c:R" not in out or "mld_ok.c" in out:
        fail += 1
        print("selftest FAIL: --mld (bad record must be listed, the NJPTR-shaped one silent)")
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        peers(argparse.Namespace(files=[str(d / "g_a.c"), str(d / "g_b.c"), str(d / "g_dead.c")], group=[], pair=[], globals=True,
                                 all_drifts=False, same_name=False, view=None, verbose=False))
    out = buf.getvalue()
    if "g_a.c" not in out or "g_b.c" not in out or "g_dead.c" in out:
        fail += 1
        print("selftest FAIL: --globals (a drifting pair read through both views listed, a never-named typedef not)")
    for chain in (False, True):
        buf = io.StringIO()
        with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
            peers(argparse.Namespace(files=[str(d / "c_a.c"), str(d / "c_b.c")], group=[], pair=[], globals=True, chain=chain,
                                     all_drifts=False, same_name=False, view=None, verbose=False))
        out = buf.getvalue()
        if chain != ("c_a.c" in out and "c_b.c" in out):
            fail += 1
            print("selftest FAIL: --chain (%s: the W views behind gCtx->work must %sbe paired)" % (chain, "" if chain else "not "))
    # --casts raw offsets + call sites (fldCamView keeps native pointers at +8/+0xC in port/data/types.tsv)
    cx = {
        "cs_def.c": "#include \"types.h\"\ntypedef struct SwBad { u8 pad0[0x3C]; f32 ampA; } SwBad;\ntypedef struct SwOk { u8 pad0[8]; void* p8; void* pC; u8 pad10[0x2C]; f32 ampA; } SwOk;\n"
                    "void swBad(SwBad* p) { p->ampA = 1.0f; }\nvoid swOk(SwOk* p) { p->ampA = 1.0f; }\n",
        "cs_call.c": "extern int fldCamView;\nvoid swBad(void*);\nvoid swOk(void*);\nvoid g(void) { swBad(&fldCamView); swOk(&fldCamView); }\n",
        "cs_njptr.c": "extern int gScpt;\nvoid k(void) { *(s32*)((u8*)&gScpt + 0x818) = 0; }\n",
        "cs_raw.c": "extern int fldCamView;\nvoid h(void) { *(f32*)((u8*)&fldCamView + 0x3C) = 0.0f; *(s32*)((u8*)&fldCamView + 0x4) = 0; }\n",
    }
    for n, src in cx.items():
        (d / n).write_text(src)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        castcheck(argparse.Namespace(files=[str(d / "cs_call.c"), str(d / "cs_raw.c"), str(d / "cs_njptr.c")], defs=[str(d / "cs_def.c")], verbose=False))
    out = buf.getvalue()
    if "swBad(.. &fldCamView" not in out or "swOk(" in out:
        fail += 1
        print("selftest FAIL: --casts call site (the pad view must be listed, the view with pointer slots silent)")
    if "cs_raw.c: raw offset (u8*)&fldCamView + 0x3C" not in out or "+ 0x4 " in out:
        fail += 1
        print("selftest FAIL: --casts raw offset (+0x3C must be listed, +0x4 in front of the slots silent)")
    if "cs_njptr.c" in out:
        fail += 1
        print("selftest FAIL: --casts raw offset into gScpt (every pointer an NJPTR 4-byte slot: GC layout on the host) must be silent")
    for n in cx:
        (d / n).unlink()
    # --stride: a 0x3C GC record with three native pointers, built as `memCalloc(n, 0x3C)`
    sx = {
        "sd_bad.c": "typedef struct PcBad { void* v; void* c; void* u; unsigned n; int t; int w; float pos[3]; float vel[3]; float rot[3]; } PcBad;\n"
                    "void* memCalloc(int, int);\nvoid mk(PcBad** o) { *o = memCalloc(4, 0x3C); }\n",
        "sd_ok.c": "typedef struct PcOk { unsigned v; unsigned c; unsigned u; unsigned n; int t; int w; float pos[3]; float vel[3]; float rot[3]; } PcOk;\n"
                   "void* memCalloc(int, int);\nvoid mk2(PcOk** o) { *o = memCalloc(4, 0x3C); }\n",
    }
    for n, src in sx.items():
        (d / n).write_text(src)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        stridecheck(argparse.Namespace(files=[str(d / "sd_bad.c"), str(d / "sd_ok.c")]))
    out = buf.getvalue()
    if "sd_bad.c:PcBad" not in out or "sd_ok.c:PcOk" in out:
        fail += 1
        print("selftest FAIL: --stride (the 0x3C record with native pointers must be listed, the NJPTR-shaped one silent)")
    for n in sx:
        (d / n).unlink()
    # --rawoff macro / written-out cast kinds
    rx = {
        "ro_bad.c": "#define F32(p, o) (*(f32*)((u8*)(p) + (o)))\n#define PTR(p, o) (*(u8**)((u8*)(p) + (o)))\n"
                    "#define MAX(a, b) ((a) > (b) ? (a) : (b))\n#define PL(o) (*(f32*)((u8*)fldPlayerEnt + (o)))\n#define B5A(c) (((u8*)(c))[0x5A])\n"
                    "void f(u8* a) { F32(a, 0x20) = F32(PTR(a, 0x1C8), 0x10); MAX(a, 0x20); *(s32*)((u8*)a->work + 0x40) = 0; F32(a, 0); PL(0x40); PL(0); B5A(a); }\n",
    }
    for n, src in rx.items():
        (d / n).write_text(src)
    buf = io.StringIO()
    with contextlib.redirect_stdout(buf), contextlib.redirect_stderr(io.StringIO()):
        rawoffcheck(argparse.Namespace(files=[str(d / "ro_bad.c")]))
    out = buf.getvalue()
    for want in ("(macro) F32(a, 0x20)", "(macro) PTR(a, 0x1C8)", "(macro) F32(PTR(a, 0x1C8), 0x10)", "(cast) (u8*)a->work + 0x40", "(macro) PL(0x40)", "(macro) B5A(a)"):
        if want not in out:
            fail += 1
            print("selftest FAIL: --rawoff (%s must be listed)" % want)
    if "MAX(" in out or "F32(a, 0)" in out or "PL(0)" in out or "#define" in out:
        fail += 1
        print("selftest FAIL: --rawoff (a non-deref macro, an offset below 4 and the #define lines must be silent)")
    for n in rx:
        (d / n).unlink()
    print("viewcheck --selftest: %s" % ("FAIL" if fail else "ok (4 known cases found, 3 controls silent; --mld, --globals, --chain, --stride, --rawoff macro/cast, --casts raw / call-site / NJPTR-global fixtures)"))
    for n in fx:
        (d / n).unlink()
    d.rmdir()
    return 1 if fail else 0


def stridecheck(a):
    """--stride: a record whose host size differs from its GC size AND whose GC size is used as a literal stride/allocation:
    `memCalloc(count, 0x3C)` walked as `Piece* p; p++` steps by the host size through a 0x3C array.
    The mode lists every record with sizeof(GC) != sizeof(host) whose GC size appears in a memAlloc/memCalloc size or as `* 0xNN` in
    the files given (allocations in any file, scaled indexes in the record's own file).  AUDIT list, not a gate: it does not know
    that the literal means that record, nor that the array is walked with the record's own stride.  Fix: make the record
    GC-shaped (NJPTR slots) or the stride sizeof(T)."""
    prefetch(a.files)
    texts = {}
    for f in a.files:
        t = pathlib.Path(f).read_text(errors="replace")
        texts[str(f)] = re.sub(r"/\*.*?\*/|//[^\n]*", " ", t, flags=re.S)
    total = 0
    seen = set()
    for f in a.files:
        g, h = dumps(f)
        for name, gr in sorted(g.items()):
            if name not in h or gr["size"] is None or h[name]["size"] == gr["size"] or gr["size"] < 0x10:
                continue
            if (name, gr["size"], h[name]["size"]) in seen:
                continue
            seen.add((name, gr["size"], h[name]["size"]))
            lit = r"0[xX]%X\b" % gr["size"]
            rx_alloc = re.compile(r"mem(?:Alloc|Calloc|AllocClear)\w*\s*\([^;]*%s" % lit)   # an allocation sized by the literal, any file
            rx_mul = re.compile(r"(?:\*\s*%s|%s\s*\*)" % (lit, lit))                      # an index scaled by it, only in the record's own file
            hits = []
            for f2, t in texts.items():
                for ln_no, ln in enumerate(t.splitlines(), 1):
                    if rx_alloc.search(ln) or (f2 == str(f) and rx_mul.search(ln)):
                        hits.append("%s:%d: %s" % (f2, ln_no, ln.strip()[:90]))
            if hits:
                total += 1
                print("%s:%s  GC sizeof 0x%X, host 0x%X, literal stride in:" % (f, name, gr["size"], h[name]["size"]))
                for x in hits[:4]:
                    print("    " + x)
    print("viewcheck --stride: %d record(s) whose GC size is used as a literal stride (audit list)" % total, file=sys.stderr)
    return 0


def _balanced_args(text, start):
    """text[start] == '(' -> (list of top-level comma-split args, index after the closing paren) or None."""
    depth = 0
    cur = []
    args = []
    for i in range(start, len(text)):
        c = text[i]
        if c == "(":
            depth += 1
            if depth == 1:
                continue
        elif c == ")":
            depth -= 1
            if depth == 0:
                args.append("".join(cur).strip())
                return args, i + 1
        elif c == "," and depth == 1:
            args.append("".join(cur).strip())
            cur = []
            continue
        cur.append(c)
    return None


RAW_MACRO_DEF = re.compile(r"^[ \t]*#[ \t]*define[ \t]+(\w+)\(\s*(\w+)\s*(?:,\s*(\w+)\s*)?\)[ \t]*(.*)$", re.M)
RAW_BYTECAST = re.compile(r"\(\s*(?:const\s+)?(?:u8|char|void|unsigned\s+char|s8)\s*\*\s*\)")
RAW_CAST = re.compile(r"\(\s*(?:const\s+)?(?:u8|char|void|unsigned\s+char|s8)\s*\*\s*\)\s*(\(?[A-Za-z_][\w>.\-\[\]]*\)?)\s*\+\s*(0[xX][0-9a-fA-F]+|\d+)\b")


def rawmacros(text):
    """macros whose body forms a byte offset on a `(u8*)` cast and dereferences it -> {name: (nparams, params, body)}.
    Shapes: M(p, o) = *(T*)((u8*)(p) + (o))  [offset is the 2nd arg];  M(p) = ...(u8*)(p) + 0xNN / ((u8*)(p))[0xNN]  [offset in the body];
    M(o) = ...(u8*)BASE + (o)  [BASE fixed, offset is the arg]."""
    out = {}
    for m in RAW_MACRO_DEF.finditer(text):
        name, p, o, body = m.groups()
        if not RAW_BYTECAST.search(body) or "*" not in body:
            continue
        if not (re.search(r"\+\s*\(?\s*(?:%s|0[xX][0-9a-fA-F]+|\d+)\b" % (re.escape(o or p)), body) or re.search(r"\]|\[", body)):
            continue
        out[name] = (2 if o else 1, (p, o), body.strip())
    return out


def rawoffcheck(a):
    """list `NAME + 0xNN` where NAME is a u8*/char*/void* declared in the same file (see the module docstring),
    `MACRO(expr, N)` for a byte-offset deref macro defined in the file, and `(u8*)expr + N` casts written out."""
    decl = re.compile(r"\b(?:const\s+)?(?:u8|char|void)\s*\*\s*(\w+)")
    use = re.compile(r"(?<![\w])((?:\w+(?:->|\.))*(\w+))\s*\+\s*(0x[0-9A-Fa-f]+)\b")
    total = 0
    for f in a.files:
        try:
            raw = pathlib.Path(f).read_text(errors="replace")
        except OSError:
            continue
        lines = raw.splitlines()
        names = set(decl.findall("\n".join(lines)))
        hits = []
        for i, ln in enumerate(lines, 1):
            code = ln.split("//")[0]
            for m in use.finditer(code):
                if m.group(2) in names and int(m.group(3), 16) >= 4:
                    hits.append("%s:%d: %s + %s" % (f, i, m.group(1), m.group(3)))
        # macro + written-out cast kinds: scan the comment-stripped text, never the #define lines themselves
        text = re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group(0)), raw, flags=re.S)
        macros = rawmacros(text)
        for i, ln in enumerate(text.splitlines(), 1):
            if re.match(r"\s*#\s*define\b", ln):
                continue
            for m in RAW_CAST.finditer(ln):
                expr = m.group(1).strip("()")
                if expr.startswith("&") or int(m.group(2), 0) < 4:
                    continue
                hits.append("%s:%d: (cast) (u8*)%s + %s" % (f, i, expr, m.group(2)))
        if macros:
            starts = [0]
            for i, ln in enumerate(text.splitlines(), 1):
                starts.append(starts[-1] + len(ln) + 1)
            rx = re.compile(r"\b(%s)\s*\(" % "|".join(map(re.escape, macros)))
            tl = text.splitlines()
            for m in rx.finditer(text):
                lineno = text.count("\n", 0, m.start()) + 1
                if re.match(r"\s*#\s*define\b", tl[lineno - 1]):
                    continue
                r = _balanced_args(text, m.end() - 1)
                if r is None:
                    continue
                nparams, (pp, po), body = macros[m.group(1)]
                if len(r[0]) != nparams:
                    continue
                num = r"0[xX][0-9a-fA-F]+|\d+"
                if nparams == 2:
                    expr, off = r[0]
                    if re.fullmatch(num, off) and int(off, 0) >= 4:
                        hits.append("%s:%d: (macro) %s(%s, %s)" % (f, lineno, m.group(1), re.sub(r"\s+", " ", expr), off))
                else:
                    arg = r[0][0]
                    # M(o) with a fixed base: the arg is the offset; M(p) with the offset in the body: the arg is the base
                    if re.search(r"\+\s*\(?\s*%s\b" % re.escape(pp), body):
                        if re.fullmatch(num, arg) and int(arg, 0) >= 4:
                            hits.append("%s:%d: (macro) %s(%s)  [fixed base: %s]" % (f, lineno, m.group(1), arg, re.sub(r"\s+", " ", body)[:60]))
                    else:
                        hits.append("%s:%d: (macro) %s(%s)  [fixed offset: %s]" % (f, lineno, m.group(1), re.sub(r"\s+", " ", arg), re.sub(r"\s+", " ", body)[:60]))
        for h in hits:
            print(h)
        total += len(hits)
    print("rawoff: %d site(s) in %d file(s) -- an audit list, not a gate (see the docstring)" % (total, len(a.files)))
    return 0


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--canon", help="HEADER:STRUCT")
    ap.add_argument("--peers", action="store_true", help="compare same-name views across the files")
    ap.add_argument("--group", action="append", default=[], help="NAME,NAME: treat as one block")
    ap.add_argument("--pair", action="append", default=[], help="FILE:NAME,FILE:NAME: two views of one block (peers)")
    ap.add_argument("--chain", action="store_true", help="--globals: also pair the pointee records of a same-named pointer member (same GC offset) of two views of one global (`gWshop->work`)")
    ap.add_argument("--globals", action="store_true", help="peers: views of one extern global (pointer to a record) in two files are one block")
    ap.add_argument("--all-drifts", action="store_true", help="--globals: also list pairs whose drifting members are not read through both views")
    ap.add_argument("--mld", action="store_true", help="records returned by mldLoad*/resLoadFile must keep the GC layout on the host (disc image)")
    ap.add_argument("--njp", action="store_true", help="with --mld, also every record named as the T of NJP(T, rec->args|argsB|link|unk20) (a placement record's data list = disc bytes) must keep the GC layout")
    ap.add_argument("--no-evidence", action="store_true", help="--sweep: also list records in TUs that never name the canonical record")
    ap.add_argument("--same-name", action="store_true", help="peers: pair same-name records across files without evidence")
    ap.add_argument("--view", action="append")
    ap.add_argument("--min-size", default=None,
                    help="smallest GC size of a view to check (default: 0xE8, or the canonical record's own GC size when that is smaller)")
    ap.add_argument("--min-pairs", type=int, default=None,
                    help="smallest number of paired members of an unpadded record (default 4; giving it implies --all)")
    ap.add_argument("--at", action="append", default=[],
                    help="GC offset (e.g. 0x1D8): also check EVERY record with a pointer member there, "
                         "whatever its pairing count (one-member FldEnt views)")
    ap.add_argument("--slotmap", action="store_true",
                    help="also check EVERY view member (not just the ones paired with a "
                         "canonical member) against canonical host offset of the pad it falls in + the distance into it")
    ap.add_argument("--all", action="store_true",
                    help="also report the unpadded pairings (a record that pairs >= --min-pairs members "
                         "with the canonical struct but is not mostly pad bytes).  Without it they are only counted "
                         "(most hits are unrelated structs with the same 4-byte slots)")
    ap.add_argument("--sweep", action="store_true",
                    help="run the standard canonical list (SWEEP_CANON) over the files; --canon adds to it")
    ap.add_argument("--hostptr", action="store_true",
                    help="check pad-views of the task node / scptH* request block against their host layout "
                         "(HOSTPTR_FAMILIES); --family task|scpth restricts; --view NAME skips the shape + TU filters")
    ap.add_argument("--family", action="append", default=[], help="with --hostptr: only this family")
    ap.add_argument("--casts", action="store_true", help="`(T*)&global` casts to a view that ignores the global's native pointer slots")
    ap.add_argument("--rawoff", action="store_true", help="`NAME + 0xNN` on a u8*/char*/void* declared in the file (raw GC offsets into a runtime record)")
    ap.add_argument("--stride", action="store_true", help="records with host size != GC size whose GC size is a literal stride / allocation")
    ap.add_argument("--selftest", action="store_true", help="run the built-in fixtures of the modes")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    # the PORT compiles port/override/<path> instead of src/<path> (portsrc); check what is compiled.  A file
    # that only the GC build sees (the src/ original of an override) would report views the PC never runs.
    ovr = soapaths.PORT / "override"
    def _port_file(f):
        try:
            rel = pathlib.Path(f).resolve().relative_to(ROOT / "src")
        except ValueError:
            return f
        o = ovr / rel
        return str(soapaths.rel(o)) if o.exists() else f
    a.files = [_port_file(f) for f in a.files]
    if a.selftest:
        sys.exit(selftest())
    if not a.files:
        ap.error("FILE.c... required")
    if a.mld or a.njp:
        sys.exit(mldcheck(a))
    if a.casts:
        sys.exit(castcheck(a))
    if a.stride:
        sys.exit(stridecheck(a))
    if a.rawoff:
        sys.exit(rawoffcheck(a))
    if a.peers or a.globals:
        sys.exit(peers(a))
    if a.hostptr:
        sys.exit(hostptr(a))
    if a.min_pairs is not None:
        a.all = True
    else:
        a.min_pairs = 4
    canons = (SWEEP_CANON if a.sweep else []) + ([a.canon] if a.canon else [])
    if not canons:
        sys.exit("--canon, --sweep or --peers is required")
    prefetch(a.files)
    rc = 0
    for c in canons:
        rc |= canon_check(a, c)
    if a.sweep:
        rc |= hostptr(a)  # the task-node / scptH* families ride on the standard sweep
    sys.exit(rc)


def canon_check(a, canon):
    hdr, cname = canon.split(":")
    tmp = pathlib.Path("/tmp") / ("viewcheck_%d.c" % __import__("os").getpid())
    tmp.write_text('#include "%s"\nvoid* viewcheck_use(void) { static %s c; return &c; }\n'
                   % (hdr.replace("include/", "", 1), cname))
    cg, ch = dump(tmp, "gc").get(cname), dump(tmp, "host").get(cname)
    tmp.unlink()
    if cg is None:
        sys.exit("canonical %s not found via %s" % (cname, hdr))
    cgo = {o: n for n, o, _ in cg["members"]}
    cgs = sizes(cg)
    # the canonical record's NJPTR(T) slots (32-bit disc pointers, `unsigned int` on
    # both targets).  A small view (`u8 pad[0x10]; void* data;` over FldObjRec.args) pairs one
    # member and is under --min-size: a native pointer at an NJPTR slot is forced into the check (WIDTH drift).
    njslots = set()
    try:
        body = re.search(r"struct\s+%s\s*\{(.*?)\n\}" % re.escape(cname),
                         (ROOT / "include" / hdr.replace("include/", "", 1)).read_text(), re.S)
        names = set(re.findall(r"NJPTR\([^)]*\)\s+(\w+)", body.group(1))) if body else set()
        njslots = {o for o, n in cgo.items() if n in names}
    except OSError:
        pass
    ptroffs = [o for n, o, t in cg["members"] if "*" in t]
    cho = {n: o for n, o, _ in ch["members"]}
    chtyp = {n: t for n, o, t in ch["members"]}
    # the default 0xE8 is for FldEnt; for a smaller canonical record (MenuWork, 0xC0 GC bytes)
    # a view as small as the record is admitted.
    minsz = int(a.min_size, 0) if a.min_size else min(0xE8, cg["size"] or 0xE8)
    bad = 0
    njseen = set()
    seen = {}  # (record, drift lines) -> [files]: a header record shows up once per including TU
    quiet = 0  # unpadded pairings counted, not listed
    noev = 0   # drifting records in TUs that never name the canonical record
    print("== %s (%s)" % (cname, hdr))
    for f in a.files:
        g, h = dumps(f)
        for vname, vr in g.items():
            if vname not in h:
                continue
            if a.view and vname not in a.view:
                continue
            vs = sizes(vr)
            pairs = [(n, o) for n, o, _ in vr["members"] if o in cgo and vs[n] == cgs[cgo[o]]]
            ats = {int(x, 0) for x in a.at}
            # an integer slot at OFF is forced too; the WIDTH check then reports it
            forced = any(o in ats and ("*" in t or INTLIKE.match(t)) for n, o, t in vr["members"])
            # a PAD-VIEW (everything before the slot is `u8 padXX[]`) with a native
            # pointer at an NJPTR slot.  Only the WIDTH lines are reported for these (the later
            # members are fine when the view is a FldObjRec view; unrelated records that merely
            # hold a pointer at 0x10 are listed too: classify before fixing).
            njhits = []
            for n, o, t in vr["members"]:
                if o in njslots and wide(t) and all(t2.startswith(("u8[", "unsigned char[", "char["))
                                                     for n2, o2, t2 in vr["members"] if o2 < o):
                    njhits.append("%s @GC 0x%X: WIDTH %s vs %s.%s %s (NJPTR slot, pad-view)"
                                  % (n, o, t, cname, cgo[o], chtyp[cgo[o]]))
            # a header record shows up once per including TU: report each (record, hits) once
            if njhits and (vname, tuple(njhits)) in njseen:
                continue
            if njhits:
                njseen.add((vname, tuple(njhits)))
            if njhits and not forced and (vr["size"] is None or vr["size"] < minsz or len(pairs) < a.min_pairs):
                if a.sweep and not a.no_evidence and not _has_evidence(f, cname):
                    noev += 1
                    continue
                bad += 1
                print("%s: %s NJPTR-slot candidate (%d):" % (f, vname, len(njhits)))
                for d in njhits:
                    print("    " + d)
                continue
            # a PAD-VIEW (`u8 pad[0x16C]; s16 h16C;`) is admitted by SHAPE, whatever its size and pair count, and its
            # members are checked with the slot map (the canonical offset of the pad they fall in + the distance
            # into it) as well as by pairing.  Shape: at least half of its GC bytes are `u8[]`/`char[]` members, it
            # names at least one real member, and its last real member sits PAST the canonical struct's first
            # native-pointer member (before that nothing can drift).  Evidence that it stands for the
            # canonical record: at least half of its real members sit at a canonical member's GC offset with its GC
            # size.  An unrelated record of that shape that lands at a drifted offset is listed too.
            real = [(n, o, t) for n, o, t in vr["members"] if not t.startswith(("u8[", "unsigned char[", "char["))]
            # leading pad: the view hides the canonical record's front behind one `u8 pad[N]`
            isfl = lambda t: t in ("float", "double", "f32", "f64")
            ctyp = {o: chtyp[c] for o, c in cgo.items()}
            vtyp0 = {n: t for n, o, t in vr["members"]}
            pairset = {(n, o) for n, o in pairs if isfl(vtyp0[n]) == isfl(ctyp[o])}
            lead = bool(vr["members"]) and vr["members"][0][1] == 0 and \
                vr["members"][0][2].startswith(("u8[", "unsigned char[", "char["))
            padbytes = sum(vs[n] for n, o, t in vr["members"] if t.startswith(("u8[", "unsigned char[", "char[")))
            padview = lead and bool(real) and ptroffs and (vr["size"] or 0) > 0 and padbytes * 2 >= vr["size"] \
                and max(o for n, o, t in real) > min(ptroffs) \
                and (cg["size"] >= 0x100 or sum(1 for n, o, t in real if (n, o) in pairset) * 2 >= len(real))
            slot = a.slotmap
            lowconf = False
            # a SMALL canonical record (< 0x100 GC bytes: SprList, MenuWork) is paired by chance with any
            # pad-and-floats struct, so its pad-view must also be as big as the record (the SprList shape
            # `u8 pad[0x14]; f32 x; f32 y` is 0x1C); a large canonical record (FldEnt) needs no such proof
            exact = cg["size"] >= 0x100 or vr["size"] == cg["size"]
            # a record that is NOT a pad-view but pairs a majority of its real members with the
            # canonical record's (same GC offset, size and float-ness; at least min-pairs of them) is an
            # entity-shaped view with its own members and is checked
            # with the slot map too; the stragglers (a few chance pairs among many members) stay counted only.
            shaped = len(pairset) >= a.min_pairs and len(pairset) * 2 >= len(real) and cg["size"] >= 0x100
            if not a.view and not forced:
                if padview:
                    slot = True
                    lowconf = not (exact or a.all)
                elif vr["size"] is not None and vr["size"] >= minsz and len(pairs) >= a.min_pairs:
                    slot = a.slotmap or shaped
                    lowconf = not (shaped or a.all)  # the old pairing rule: counted, listed only with --all
                else:
                    continue
            hoff = {n: o for n, o, _ in h[vname]["members"]}
            vtyp = {n: t for n, o, t in h[vname]["members"]}
            drift = []
            if slot:
                # a view padding `u8 pad[0x1C4]` over pointer slots and then naming a member
                # pairs with no canonical member: map every GC offset through the canonical
                # pointer slots instead.  Members INSIDE a canonical pad that holds no pointer
                # are covered by the same formula.  (A canonical member at the offset wins.)
                cmem = sorted((o, n) for n, o, _ in cg["members"])
                for n, o, _ in vr["members"]:
                    if o in cgo:
                        continue
                    base = max((c for c in cmem if c[0] <= o), default=None)
                    if base is None or "*" in chtyp[base[1]]:
                        continue
                    want = cho[base[1]] + (o - base[0])
                    if hoff[n] != want:
                        drift.append("%s @GC 0x%X: host 0x%X, slot map says 0x%X" % (n, o, hoff[n], want))
            for n, o, _ in vr["members"]:
                if o not in cgo:
                    if a.verbose:
                        print("  %s: %s.%s @GC 0x%X unpaired" % (f, vname, n, o))
                    continue
                c = cgo[o]
                if hoff[n] != cho[c]:
                    drift.append("%s @GC 0x%X: host 0x%X, %s.%s host 0x%X"
                                 % (n, o, hoff[n], cname, c, cho[c]))
                elif vs[n] == cgs[c] and wide(vtyp[n]) != wide(chtyp[c]) \
                        and not vtyp[n].startswith(("union ", "struct ")):
                    # (a union/struct-typed member is a pointer holder the tool cannot see into: not a WIDTH drift)
                    # same offset, different WIDTH -- a native pointer over a 32-bit
                    # NJPTR slot (or the reverse) reads 4 bytes of the next member on the PC
                    drift.append("%s @GC 0x%X: WIDTH %s vs %s.%s %s"
                                 % (n, o, vtyp[n], cname, c, chtyp[c]))
            # SIZE.  A local record that stands for the canonical one at its GC size (a stack `MenuStatQuery q`
            # handed to a builder that fills a MenuListQuery) must also be as big on the host: the member pairs
            # above can all match while the host record is smaller, and the builder then smashes the stack.
            if vr["size"] is not None and cg["size"] is not None and vr["size"] >= cg["size"] \
                    and h[vname]["size"] is not None and ch["size"] is not None and h[vname]["size"] < ch["size"]:
                drift.append("SIZE: GC sizeof 0x%X >= %s 0x%X but host sizeof 0x%X < host %s 0x%X"
                             % (vr["size"], cname, cg["size"], h[vname]["size"], cname, ch["size"]))
            if drift and lowconf:
                quiet += 1
            elif drift:
                if a.sweep and not a.no_evidence and not _has_evidence(f, cname):
                    noev += 1
                    continue
                seen.setdefault((vname, tuple(drift)), []).append(f)
            elif a.verbose:
                print("%s: %s ok (%d paired)" % (f, vname, len(pairs)))
    for (vname, drift), fl in seen.items():
        bad += 1
        more = "" if len(fl) == 1 else " [+%d more file(s): %s]" % (len(fl) - 1, ", ".join(pathlib.Path(x).name for x in fl[1:4]) + (", ..." if len(fl) > 4 else ""))
        print("%s: %s DRIFTS from %s (%d)%s:" % (fl[0], vname, cname, len(drift), more))
        for d in drift:
            print("    " + d)
    print("== %s: %d drifting record(s)%s" % (cname, bad, "" if not quiet else
          "; %d more unpadded pairing(s) not listed (--all)" % quiet) +
          ("" if not noev else "; %d in TUs that never name %s (--no-evidence)" % (noev, cname)), file=sys.stderr)
    return 1 if bad else 0


if __name__ == "__main__":
    main()
