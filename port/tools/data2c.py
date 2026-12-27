#!/usr/bin/env python3
"""data2c.py -- the DOL's still-extracted initialised data as C, for the PC port.

    # build time (CMake): write C into a build directory from your own main.dol
    python3 port/tools/data2c.py emit --dol orig/GEAE8P/sys/main.dol --out <dir> --target pc
    # the oracle: emit for the GameCube layout, compile with clang (powerpc, 32-bit BE),
    # compare every label's bytes with the DOL -> .reports/data2c_check.tsv
    python3 port/tools/data2c.py check [--dol ...] [--out <dir>] [--write]
    # after a declaration changed: re-extract the src-decl types (clang AST) -> port/data/types.tsv
    python3 port/tools/data2c.py types [--write]
    # the 64-bit hazard list -> .reports/data2c_hazards.tsv
    python3 port/tools/data2c.py hazards [--write]
    # Ninja-shaped DOL data (NJS_OBJECT / CNK_MODEL / TEXLIST) whose NJPTR slots lack a
    # d2c_njptr hand type (exit 1 if any)
    python3 port/tools/data2c.py njscan
    # byte-typed declarations (u8 pad / s8 / char) over multi-byte DOL data -- left big-endian on
    # the PC -> .reports/data2c_padscan.tsv
    python3 port/tools/data2c.py padscan [--write] --out <scratch dir>

Game data is never committed: `emit` reads the bytes from your main.dol and writes C only into --out (a build
directory).  Committed are this tool and port/data/types.tsv (types, never values).

INPUTS.  main.dol (values), config/GEAE8P/symbols.txt (names, addresses, sizes, data: hints), splits.txt (which unit
owns which range), configure.py (which units match), and dtk's split output build/GEAE8P/asm/**.s + config.json (each
label's element directives: `.4byte sym` = a relocation, `.4byte 0x..`, `.2byte`, `.byte`, `.float`, `.double`,
`.string`, `.skip`, `.rel` = jump table).  Run `ninja` in the decomp first.

WHICH LABELS ARE EMITTED:
  * the data of an `Object(Matching)` unit is C already -> nothing emitted.
  * other split units and dtk `auto_*` units -> emitted.
  * .ctors/.dtors (C runtime), jump tables (`.rel`, `jumptable_*`, or every relocation
    pointing INSIDE a function = an undetected jump table) -> skipped: compiler-generated.
  * compiler literal pools (a `lbl_`/`@` label in .sdata2, or float/double-only in
    .rodata) -> emitted ONLY when referenced by name from the C the PC build compiles
    or by another emitted label.
  * region C (SDK; Aurora replaces it): skipped unless referenced by name from game/
    engine C or by an emitted label (`--regions` changes the set).  Auto units get the
    region of their split neighbours in the same section.

TYPES (first that fits wins): `hand` and `src-decl` rows of port/data/types.tsv (a
src-decl row = the declaration of that label in src/ or include/, read with clang's
AST); then a symbols.txt `data:` hint or the bytes looking like text; then the asm
directives (`asm-directive`).  An integer src-decl type over bytes that look like text is
emitted as char[] (source `text`); integers that merely spell text need a `hand`
row.  A typed candidate is REJECTED (falls through, noted in
labels.tsv) when its size does not match symbols.txt or a relocation lands on a
non-pointer slot.  Untyped labels: an array of the directive width; a label mixing
pointers and non-pointers becomes a generated struct (a repeating period becomes an
array of structs, zero words in pointer columns become NULL).  All pointers are
emitted as `void *`, initialised with `&symbol (+ offset)`; targets are declared
`extern char x[]` (data) / `extern void f(void)` (code) -- cross-TU type
compatibility is by layout only.  Names that are not C identifiers (`@62`) or that
symbols.txt holds more than once get `d2c_<name>_<ADDR>`; everything is global.

HAND TYPES.  A `hand` row whose ctype names a typedef of port/data/d2c_hand.h (plain C, types only) takes its layout from the
header (clang AST) and the output uses the name; the header is copied next to d2c_types.h.

NJPTR SLOTS.  A hand type field of type `d2c_njptr` (d2c_hand.h) is the `nptr` kind: 4 bytes on both targets.  GC:
`(unsigned int)&target`.  PC: 0 in the initialiser plus a per-file `__attribute__((constructor))` that stores the target's
32-bit handle (non-PIE image + MEM1 below 4 GB, SOA_MEM1_BASE 0); such a label loses `const`.  For Ninja structures in DOL
data that the engine reads through NJPTR (`njscan` lists them).

SPANS.  A C declaration LARGER than its label that covers the following labels is a grouped view.  It is emitted as ONE
object `d2c_span_<ADDR>` of the declared type (+ a byte tail), and every covered label becomes an assembler alias
(`.globl/.set/.size`) at its member's offset: the GC offset on GC, the same member's LP64 offset on PC.
port/notes/data2c_spans.tsv lists spans, member mapping and blocked candidates.  bss labels C declares only in part are
sized to cover every declaration on PC.
  PC ALIGNMENT: x86-64 clang assumes every global ARRAY of 16+ bytes is 16-byte aligned, extern declarations included, and
an alias is only as aligned as its offset.  pc_span() therefore gives every covered label of 16+ bytes a 16-aligned PC
offset: tail labels get a PC-only gap (`pcpad`, no GC bytes) before their chunk; inside the view a gap is inserted only into
a `pad*` byte array whose followers are all pads.  A label under a real view member stays where it is and is reported
MISALIGNED (spans tsv + a comment in the output): harmless unless some C declares it as an array.  Every alias gets a
`_Static_assert(offsetof(span, member) == off)`, so the compiler checks data2c's layout model.

VIEW MERGE.  A pointer-free label read through C declarations of different scalar widths gets a merged type (source
`src-merge`), so each multi-byte field a view reads is emitted as that scalar.  Widths come from the C DECLARATIONS; when any
of them has a multi-byte leaf, dtk's own `.4byte`/`.2byte` width guess is dropped.  Bytes that no declaration reads as a
multi-byte scalar and that are not text come out as u8: a read through a raw byte offset or a view data2c never saw can still
mis-read them.  A table of N whole records + a short tail is merged per record, the tail kept as u8.

BYTE VIEWS.  A label typed only by dtk's width guess whose every C declaration reads BYTES is emitted as u8[] / char[]
(`byte_view`, type source `byte-view`); a label reached by a byte-element LBL_OFF site (port/data/lbloff_bytes.tsv, generated
by `labeloff.py --gen-table`) counts as a byte view too.  An integer ARRAY declaration over a pool of NUL-separated strings
is emitted as char[] (`text_pool`).  Both leave a multi-byte C declaration of the same label in charge, and neither proves
that no code reads the label wider through a raw byte offset.

OUTPUT (--out): one `d2c_<unit>.c` per original unit, `d2c_types.h` (generated
struct typedefs, no values), `manifest.tsv` (file, unit, region, labels, bytes),
`labels.tsv` (every data label: action, C name, type, type source, reason), and a copy of
port/data/d2c_hand.h (so a CMake rule should DEPEND on that header too).
Compile flags the output assumes: `-std=gnu11 -fno-common -fno-builtin`; it includes
no project header (plain C types: int is 32-bit on both targets, pointers `void *`).
`check --write` also writes .reports/data2c_typefix.tsv (declarations in src/ that
do not fit their DOL label) and data2c_spans.tsv; `check` and `hazards` with --write also write
.reports/data2c_srcfix.tsv (the `fix` hazards as work items, owner port|src).

LIMITS.  `check` proves that each emitted label's BYTES and relocation targets equal the DOL under the GameCube layout.  It
does NOT prove that the PC layout is what the game's C expects: an untyped `u32[]` whose real element is bytes or halves is
byte-swapped on a little-endian host, and a label that C reads through a different declared type, by hand-computed byte
offsets, or by walking past its end into the NEXT label (adjacency is not preserved) breaks on PC.  data2c_hazards.tsv lists
those.  Untyped bss is over-allocated 2x on PC (a pointer-bearing struct can at most double).
"""
import argparse
import collections
import concurrent.futures
import hashlib
import json
import math
import os
import pathlib
import re
import struct
import subprocess
import sys
import tempfile

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
VERSION = soapaths.VERSION
TYPES_TSV = soapaths.PORT / "data" / ("types.tsv" if VERSION == "GEAE8P" else f"types.{VERSION}.tsv")   # keyed by address
CHECK_TSV = soapaths.REPORTS / "data2c_check.tsv"
HAZ_TSV = soapaths.REPORTS / "data2c_hazards.tsv"
TYPEFIX_TSV = soapaths.REPORTS / "data2c_typefix.tsv"
SPANS_TSV = soapaths.PORT / "notes" / "data2c_spans.tsv"
SRCFIX_TSV = soapaths.REPORTS / "data2c_srcfix.tsv"
# the hand verdicts on `fix` hazards (label, classes as hazards printed them, verdict, note).  verdict `ok`
# with the SAME class list = read and harmless -> severity `triaged` (out of the srcfix work list); any other class
# list (the C or the data changed) brings the row back as `fix`.
HAZ_TRIAGE_TSV = soapaths.PORT / "notes" / "data2c_hazards_triage.tsv"


def load_haz_triage():
    out = {}
    if HAZ_TRIAGE_TSV.exists():
        for line in HAZ_TRIAGE_TSV.read_text().splitlines():
            if not line.strip() or line.startswith("#") or line.startswith("label\t"):
                continue
            p = line.split("\t")
            if len(p) >= 3:
                out[p[0]] = (p[1], p[2])
    return out
HAND_H = soapaths.PORT / "data" / "d2c_hand.h"
DEFAULT_OUT = soapaths.WORK / "data2c-out"

INIT_SECS = (".rodata", ".data", ".sdata", ".sdata2")
BSS_SECS = (".bss", ".sbss", ".sbss2")
RUNTIME_SECS = (".ctors", ".dtors")
CONST_SECS = (".rodata", ".sdata2")


def _regions():
    """A = start code, B = game, C = SDK and C library, D = MusyX, Ninja and everything behind: where this version's splits.txt has them."""
    first = {}
    unit = ""
    for l in open(ROOT / "config" / VERSION / "splits.txt"):
        m = re.match(r"^(\w+)/\S*:", l)
        if m:
            unit = m.group(1)
        m = re.match(r"\s+\.text\s+start:0x([0-9A-Fa-f]+)", l)
        if m:
            first[unit] = min(first.get(unit, 1 << 32), int(m.group(1), 16))
    return [(0x80003100, first["game"], "A"), (first["game"], first["dolphin"], "B"),
            (first["dolphin"], first["musyx"], "C"), (first["musyx"], 0x90000000, "D")]


REGIONS = _regions()
IDENT = re.compile(r"^[A-Za-z_][A-Za-z0-9_]*$")


def region_of(a):
    for lo, hi, n in REGIONS:
        if lo <= a < hi:
            return n
    return "?"


# --------------------------------------------------------------------------- inputs

class Sym:
    __slots__ = ("name", "sec", "addr", "size", "kind", "scope", "hint")

    def __init__(self, name, sec, addr, size, kind, scope, hint):
        self.name, self.sec, self.addr, self.size = name, sec, addr, size
        self.kind, self.scope, self.hint = kind, scope, hint


def load_symbols(root):
    syms = []
    rx = re.compile(r'^"?([^"\s]+)"? = (\.\w+):0x([0-9A-Fa-f]+); // (.*)$')
    for l in open(root / "config" / VERSION / "symbols.txt"):
        m = rx.match(l.strip())
        if not m:
            continue
        attrs = m.group(4)
        g = lambda k: (re.search(k + r":(\S+)", attrs) or [None, None])[1]
        size = g("size")
        syms.append(Sym(m.group(1), m.group(2), int(m.group(3), 16),
                        int(size, 16) if size else 0, g("type") or "", g("scope") or "",
                        g("data")))
    return syms


class Dol:
    def __init__(self, path):
        self.buf = open(path, "rb").read()
        h = self.buf
        self.segs = []
        for i in range(18):
            off, addr, size = (struct.unpack_from(">I", h, o + 4 * i)[0] for o in (0, 0x48, 0x90))
            if size:
                self.segs.append((addr, addr + size, off))

    def read(self, addr, n):
        for lo, hi, off in self.segs:
            if lo <= addr and addr + n <= hi:
                return self.buf[off + addr - lo: off + addr - lo + n]
        return None


# An asm item: (offset, kind, size, target, addend)
#   kind: w=.4byte value, h=.2byte, b=.byte, f=.float, d=.double, s=.string/.ascii bytes,
#         z=.skip, p=.4byte relocation, r=.rel jump-table entry
OBJ_HDR = re.compile(r"^# (\.\w+):0x[0-9A-Fa-f]+ \| 0x([0-9A-Fa-f]+) \| size: 0x([0-9A-Fa-f]+)")
SEC_HDR = re.compile(r"^# 0x([0-9A-F]+)\.\.0x([0-9A-F]+) \| size: 0x([0-9A-F]+)")


def _str_len(arg):
    s = arg.strip()
    assert s[0] == '"' and s[-1] == '"', arg
    s = s[1:-1]
    n, i = 0, 0
    while i < len(s):
        if s[i] == "\\":
            if s[i + 1] == "x":
                j = i + 2
                while j < len(s) and s[j] in "0123456789abcdefABCDEF":
                    j += 1
                i = j
            elif s[i + 1] in "01234567":
                j = i + 1
                while j < len(s) and j < i + 4 and s[j] in "01234567":
                    j += 1
                i = j
            else:
                i += 2
        else:
            i += 1
        n += 1
    return n


def _reloc(arg):
    m = re.match(r'^"?([^"+\-\s]+)"?\s*(?:([+-])\s*(0x[0-9A-Fa-f]+|\d+))?$', arg.strip())
    if not m:
        raise ValueError(arg)
    add = int(m.group(3), 0) if m.group(3) else 0
    return m.group(1), -add if m.group(2) == "-" else add


def parse_asm(path):
    """[(section, lo, hi, [obj])], obj = dict(name, scope, addr, size, items)."""
    secs, cur, obj, rng = [], None, None, None
    pend = None
    for line in open(path, encoding="utf-8", errors="replace"):
        st = line.strip()
        if st in (".text", ".data", ".rodata", ".init") or st.startswith(".section "):
            sec = st if not st.startswith(".section ") else st.split()[1].rstrip(",").strip('"')
            cur = [sec, rng[0] if rng else 0, rng[1] if rng else 0, []]
            secs.append(cur)
            rng, obj = None, None
            continue
        m = SEC_HDR.match(line)
        if m:
            rng = (int(m.group(1), 16), int(m.group(2), 16))
            continue
        if cur is None or cur[0] in (".text", ".init"):
            continue
        m = OBJ_HDR.match(line)
        if m:
            pend = (int(m.group(2), 16), int(m.group(3), 16))
            continue
        if st.startswith(".obj ") and pend:
            rest = st[5:]
            name, _, scope = rest.rpartition(",")
            obj = dict(name=name.strip().strip('"'), scope=scope.strip(), addr=pend[0],
                       size=pend[1], items=[], off=0)
            cur[3].append(obj)
            pend = None
            continue
        if st.startswith(".endobj"):
            obj = None
            continue
        if obj is None or not st.startswith(".") or st.startswith((".balign", ".sym")):
            continue
        d, _, arg = st.partition(" ")
        if d not in (".string", ".ascii"):
            arg = arg.split("#", 1)[0].strip()

        def add(kind, size, tgt=None, addend=0):
            obj["items"].append((obj["off"], kind, size, tgt, addend))
            obj["off"] += size
        if d == ".rel":
            add("r", 4)
        elif d in (".4byte", ".2byte", ".byte"):
            w = {".4byte": 4, ".2byte": 2, ".byte": 1}[d]
            k = {4: "w", 2: "h", 1: "b"}[w]
            for a in arg.split(","):
                a = a.strip()
                try:
                    int(a, 0)
                    add(k, w)
                except ValueError:
                    t, ad = _reloc(a)
                    add("p", 4, t, ad)
        elif d == ".float":
            add("f", 4)
        elif d == ".double":
            add("d", 8)
        elif d == ".string":
            add("s", _str_len(arg) + 1)
        elif d == ".ascii":
            add("s", _str_len(arg))
        elif d == ".skip":
            add("z", int(arg, 0))
    return [tuple(s) for s in secs]


def load_units(root, build):
    """Live units in config.json order: [(name, asm path)]."""
    cj = json.load(open(build / "config.json"))
    out = []
    for u in cj["units"]:
        n = u["name"]
        base = re.sub(r"\.(c|cpp|s)$", "", n)
        p = build / "asm" / (base + ".s")
        if p.exists():
            out.append((n, p))
    return out


def load_status(root):
    txt = open(root / "configure.py").read()
    st = {m.group(2): m.group(1) for m in re.finditer(
        r'Object\((Matching|NonMatching|Equivalent),\s*"([^"]+)"', txt)}
    # (promoted units, their kept data): both empty since every game object matches; Model still takes them
    return st, set(), {}


def load_splits(root):
    """unit -> {section: (lo, hi)} from splits.txt."""
    units, cur = {}, None
    for l in open(root / "config" / VERSION / "splits.txt"):
        m = re.match(r"(\S+):\s*$", l)
        if m and not l[0].isspace():
            cur = m.group(1)
            if cur == "Sections":
                cur = None
            continue
        m = re.match(r"\s+(\.\w+)\s+start:0x([0-9A-Fa-f]+)\s+end:0x([0-9A-Fa-f]+)", l)
        if m and cur:
            units.setdefault(cur, {})[m.group(1)] = (int(m.group(2), 16), int(m.group(3), 16))
    return units


def pc_sources(root, st, promote):
    """The C the PC build compiles (game + engine; the SDK is Aurora's)."""
    out = []
    for n, s in st.items():
        if not n.startswith(("game/", "ninja/", "musyx/")):
            continue
        if s == "Matching" or n in promote:
            out.append(n)
    return sorted(out)


def src_identifiers(root, files):
    ids = set()
    rx = re.compile(r"[A-Za-z_@][A-Za-z0-9_]*")
    paths = [root / "src" / f for f in files] + list((root / "include").rglob("*.h"))
    for p in paths:
        try:
            txt = p.read_text(encoding="utf-8", errors="replace")
        except OSError:
            continue
        txt = re.sub(r"//[^\n]*|/\*.*?\*/", " ", txt, flags=re.S)
        ids.update(rx.findall(txt))
    return ids


# --------------------------------------------------------------------------- type descriptors
#   scalar  : s8 u8 char s16 u16 s32 u32 s64 u64 f32 f64 ptr
#   array   : [N]T      struct : {name:T,name:T}      union : U{name:T,...}

SCALARS = {"s8": (1, 1), "u8": (1, 1), "char": (1, 1), "s16": (2, 2), "u16": (2, 2),
           "s32": (4, 4), "u32": (4, 4), "s64": (8, 8), "u64": (8, 8),
           "f32": (4, 4), "f64": (8, 8), "nptr": (4, 4)}
CNAME = {"s8": "signed char", "u8": "unsigned char", "char": "char", "s16": "short",
         "u16": "unsigned short", "s32": "int", "u32": "unsigned int",
         "s64": "long long", "u64": "unsigned long long", "f32": "float", "f64": "double",
         "ptr": "void *", "pcpad": "unsigned char", "nptr": "unsigned int"}


def parse_desc(s):
    pos = [0]

    def peek():
        return s[pos[0]] if pos[0] < len(s) else ""

    def ty():
        if peek() == "[":
            j = s.index("]", pos[0])
            n = s[pos[0] + 1:j]
            pos[0] = j + 1
            return ("arr", int(n) if n else None, ty())
        if s.startswith("U{", pos[0]) or peek() == "{":
            un = peek() == "U"
            pos[0] += 2 if un else 1
            fields = []
            while peek() != "}":
                m = re.match(r"([A-Za-z_][A-Za-z0-9_]*):", s[pos[0]:])
                name = None
                if m:
                    name = m.group(1)
                    pos[0] += m.end()
                fields.append((name, ty()))
                if peek() == ",":
                    pos[0] += 1
            pos[0] += 1
            return ("union" if un else "struct", tuple(fields))
        m = re.match(r"[a-z0-9]+", s[pos[0]:])
        if not m:
            raise ValueError(f"bad type desc {s!r} at {pos[0]}")
        pos[0] += m.end()
        if m.group(0) not in SCALARS and m.group(0) != "ptr":
            raise ValueError(f"bad scalar {m.group(0)!r} in {s!r}")
        return m.group(0)
    t = ty()
    if pos[0] != len(s):
        raise ValueError(f"trailing text in type desc {s!r}")
    return t


def fmt_desc(t):
    if isinstance(t, str):
        return t
    if t[0] == "arr":
        return f"[{'' if t[1] is None else t[1]}]{fmt_desc(t[2])}"
    inner = ",".join((f"{n}:" if n else "") + fmt_desc(f) for n, f in t[1])
    return ("U{" if t[0] == "union" else "{") + inner + "}"


def layout(t, ptr):
    """(size, align) with pointer size `ptr` (4 GC, 8 PC)."""
    if isinstance(t, str):
        if t == "pcpad":        # PC-only alignment filler (span alias alignment): no GC bytes
            return (0, 1) if ptr == 4 else (1, 1)
        return (ptr, ptr) if t == "ptr" else SCALARS[t]
    if t[0] == "arr":
        s, a = layout(t[2], ptr)
        return s * (t[1] or 0), a
    off, al = 0, 1
    for _, f in t[1]:
        s, a = layout(f, ptr)
        al = max(al, a)
        if t[0] == "union":
            off = max(off, s)
        else:
            off = (off + a - 1) // a * a + s
    return (off + al - 1) // al * al, al


def field_offsets(t, ptr):
    offs, off = [], 0
    for _, f in t[1]:
        s, a = layout(f, ptr)
        if t[0] == "union":
            offs.append(0)
        else:
            off = (off + a - 1) // a * a
            offs.append(off)
            off += s
    return offs


def has_ptr(t):
    if isinstance(t, str):
        return t == "ptr"
    if t[0] == "arr":
        return has_ptr(t[2])
    return any(has_ptr(f) for _, f in t[1])


def fit_size(t, size):
    """Resolve an incomplete / wrong-length outer array against the symbol size."""
    if isinstance(t, tuple) and t[0] == "arr":
        es, _ = layout(t[2], 4)
        if es and size % es == 0 and (t[1] is None or t[1] * es != size):
            return ("arr", size // es, t[2]), (None if t[1] is None else f"resized [{t[1]}]->[{size // es}]")
    return t, None


# --------------------------------------------------------------------------- untyped (asm-directive) types

def looks_text(raw):
    t = raw.rstrip(b"\0")
    return (len(t) >= 3 and len(raw) > len(t) and
            all(32 <= c < 127 or c in (9, 10, 13) or c >= 0x80 for c in t) and
            sum(c < 0x80 for c in t) * 2 >= len(t))


def flat_ints(t):
    """A plain array of one integer scalar (`s32[19]`): no struct fields whose widths the C reads."""
    return isinstance(t, tuple) and t[0] == "arr" and isinstance(t[2], str)


def text_pool(raw):
    """Several NUL-separated strings in one label (looks_text takes ONE string + padding): >= 80% of the
    non-zero bytes lie in printable runs of 8+ characters.  Not proof of text: an integer table whose
    values spell characters would pass, which is why only a C view of integers/chars gets this (never `hand`)."""
    nz = sum(1 for c in raw if c)
    cov = sum(len(r) for r in re.findall(rb"[ -~\n]{8,}", raw))
    return nz > 0 and cov * 5 >= nz * 4


def wide_int(t):
    """Integers and chars only (arrays / structs / merged views of them), at least one of
    2+ bytes: the types whose bytes a little-endian host reverses."""
    def walk(t):
        if isinstance(t, str):
            if t in ("s16", "u16", "s32", "u32", "s64", "u64"):
                return 1
            return 0 if t in ("s8", "u8", "char") else None
        subs = [t[2]] if t[0] == "arr" else [f for _, f in t[1]]
        r = 0
        for f in subs:
            v = walk(f)
            if v is None:
                return None
            r |= v
        return r
    return walk(t) == 1


def desc_from_items(obj, raw, hint):
    """(type, source) derived from the asm directives (+ symbols.txt hint / text heuristic)."""
    size = obj["size"]
    items = obj["items"]
    rel = [it for it in items if it[1] == "p"]
    if not rel:
        if hint == "string" or hint == "string_table" or (
                all(it[1] in "wbhzs" for it in items) and looks_text(raw)):
            return ("arr", size, "char"), "sym-hint" if hint else "asm-directive"
        hw = {"4byte": "u32", "2byte": "u16", "byte": "u8", "float": "f32", "double": "f64"}.get(hint)
        if hw:
            es = SCALARS[hw][0]
            if size % es == 0:
                return (("arr", size // es, hw) if size != es else hw), "sym-hint"
    # cells: one per directive, `.skip`/`.string`/`.byte` expand to bytes
    cells = []
    for off, k, sz, tgt, add in items:
        if k == "p":
            cells.append((off, "ptr"))
        elif k == "w":
            cells.append((off, "u32" if any(raw[off:off + 4]) else "z32"))
        elif k == "h":
            cells.append((off, "u16"))
        elif k == "f":
            v = struct.unpack_from(">f", raw, off)[0]
            cells.append((off, "f32" if math.isfinite(v) else "u32"))
        elif k == "d":
            v = struct.unpack_from(">d", raw, off)[0]
            if math.isfinite(v):
                cells.append((off, "f64"))
            else:
                cells += [(off, "u32"), (off + 4, "u32")]
        elif k == "s":
            cells += [(off + i, "char") for i in range(sz)]
        else:  # b, z
            cells += [(off + i, "u8") for i in range(sz)]
    # A leading string in a word-typed label (dtk's .4byte all through): looks_text only takes a label that is ALL
    # text.  The NUL-terminated printable head (8+ characters),
    # padded to the next word, becomes char; the rest keeps its cells.
    lead = re.match(rb"[ -~]{8,}\0", raw)
    if not rel and lead and len(raw) > lead.end():
        end = (lead.end() + 3) & ~3
        if not any(raw[lead.end():end]) and all(k in ("u32", "z32") for o, k in cells if o < end):
            cells = [(i, "char") for i in range(end)] + [(o, k) for o, k in cells if o >= end]
    kinds = {k for _, k in cells}
    if not rel:
        ks = {"u32" if k == "z32" else k for k in kinds}
        if ks <= {"char", "u8"} and "char" in ks:
            ks = {"char"}
        if len(ks) == 1:
            k = ks.pop()
            es = SCALARS[k][0]
            return (("arr", size // es, k) if size != es else k), "asm-directive"
    elif kinds <= {"ptr", "z32"}:
        return (("arr", size // 4, "ptr") if size != 4 else "ptr"), "asm-directive"
    per = _period(cells, size) if rel else None
    if per:
        return ("arr", per[0], per[1]), "asm-directive"
    return _struct_of(cells), "asm-directive"


def _struct_of(cells):
    """A struct type from cells [(off, kind)]: runs of one kind become array fields."""
    fields, i = [], 0
    ks = ["u32" if k == "z32" else k for _, k in cells]
    while i < len(ks):
        j = i
        while j < len(ks) and ks[j] == ks[i]:
            j += 1
        n = j - i
        fields.append((f"f{len(fields)}", ks[i] if n == 1 else ("arr", n, ks[i])))
        i = j
    return ("struct", tuple(fields))


def needs_pack(t):
    """True when a struct's natural (GC) layout is not its fields packed back to back."""
    if isinstance(t, str) or t[0] != "struct":
        return False
    off = 0
    for (_, f), fo in zip(t[1], field_offsets(t, 4)):
        if fo != off:
            return True
        off += layout(f, 4)[0]
    return layout(t, 4)[0] != off


def _period(cells, size):
    """(n, row struct) when the cells repeat every p bytes (n = size/p >= 2); zero words
    take the kind of their column (a pointer column's zeros are NULL)."""
    offs = [o for o, _ in cells]
    for p in range(4, size // 2 + 1, 4):
        if size % p:
            continue
        n = size // p
        cols, ok = {}, True
        for o, k in cells:
            c = o % p
            kk = cols.get(c)
            if kk is None or kk == "z32":
                if kk == "z32" and k not in ("ptr", "u32", "z32"):
                    ok = False
                    break
                cols[c] = k
            elif kk != k and not (k == "z32" and kk in ("ptr", "u32")):
                ok = False
                break
        if not ok or len(offs) != n * len(cols):
            continue
        if sorted(cols) != sorted(set(o % p for o in offs)):
            continue
        row = _struct_of(sorted(cols.items()))
        if layout(row, 4)[0] != p or needs_pack(row):
            continue
        if not any(k == "ptr" for k in cols.values()):
            continue
        return n, row
    return None


# --------------------------------------------------------------------------- C emission

def cname_of(sym_name, addr, dup):
    if IDENT.match(sym_name) and sym_name not in dup:
        return sym_name
    base = re.sub(r"[^A-Za-z0-9_]", "_", sym_name).strip("_") or "anon"
    return f"d2c_{base}_{addr:08X}"


class TypeReg:
    """struct/union descriptors -> typedef names (shared d2c_types.h)."""

    def __init__(self, named=None):
        self.names = {}
        self.order = []
        self.named = dict(named or {})   # desc -> typedef name from port/data/d2c_hand.h

    def name(self, t):
        key = fmt_desc(t)
        if key in self.named:
            return self.named[key]
        if key not in self.names:
            for _, f in t[1]:
                self._walk(f)
            h = hashlib.sha1(key.encode()).hexdigest()[:10]
            self.names[key] = f"d2c_t{h}"
            self.order.append((self.names[key], t))
        return self.names[key]

    def _walk(self, t):
        if isinstance(t, str):
            return
        if t[0] == "arr":
            self._walk(t[2])
        else:
            self.name(t)

    def decl(self, t, name):
        if isinstance(t, str):
            c = CNAME[t]
            return f"{c}{'' if c.endswith('*') else ' '}{name}"
        if t[0] == "arr":
            return self.decl(t[2], f"{name}[{t[1]}]")
        return f"{self.name(t)} {name}"

    def header(self, packed):
        out = ["/* GENERATED by port/tools/data2c.py -- struct layouts only, no data. */",
               "#ifndef D2C_TYPES_H", "#define D2C_TYPES_H", ""]
        if self.named:
            out += ['#include "d2c_hand.h"', ""]
        for n, t in self.order:
            kw = "union" if t[0] == "union" else "struct"
            out.append(f"typedef {kw} {n} {{")
            for i, (fn, f) in enumerate(t[1]):
                out.append(f"    {self.decl(f, fn or f'f{i}')};")
            attr = " __attribute__((packed))" if n in packed else ""
            out.append(f"}}{attr} {n};")
            out.append("")
        out.append("#endif")
        return "\n".join(out) + "\n"


def c_string(bs):
    out, line = [], ""
    for i, c in enumerate(bs):
        if c == 0x22:
            e = '\\"'
        elif c == 0x5C:
            e = "\\\\"
        elif c == 0x3F:
            e = "\\?"
        elif c == 0x0A:
            e = "\\n"
        elif 32 <= c < 127:
            e = chr(c)
        else:
            e = f"\\{c:03o}"
        line += e
        if len(line) >= 72 or c == 0x0A:
            out.append(line)
            line = ""
    if line or not out:
        out.append(line)
    return "\n        ".join(f'"{l}"' for l in out)


class Init:
    """Builds C initialisers for one label from its DOL bytes + relocation map."""

    # code LABELS (symbols.txt type:label in .text/.init, not functions) that a relocation in a u32 / s32 slot is
    # read as a plain number for.  dtk marks every data word equal to such an address as a relocation, also a flag
    # value that happens to be one (the {key, val} pairs of btlEffModelDrawIdMap); as a "pointer" it would break the
    # table's stride on the PC.  A FUNCTION target is still refused: a function pointer in a u32 slot must stay a hazard.
    literal_targets = frozenset()

    def __init__(self, raw, relocs, target_expr, notes, target="gc"):
        self.raw, self.relocs, self.target_expr, self.notes = raw, relocs, target_expr, notes
        self.target = target
        self.fixes = []   # PC: (pc offset, target expression) of each NJPTR slot

    def fail(self, why):
        raise TypeError(why)

    def scalar(self, t, off, pc=None):
        if t == "pcpad":
            return "0"
        if t == "nptr":
            # a 32-bit disc-layout pointer slot (NJPTR, port/include/hooks/nj_ptr.h): GC = the address
            # as an int; PC = a MEM1-base-0 handle, which C cannot spell as a static
            # initialiser -> 0 here, stored by the file's constructor (emit)
            if off not in self.relocs:
                return f"0x{struct.unpack_from('>I', self.raw, off)[0]:08X}u"
            ex = self.target_expr(*self.relocs[off])
            if self.target == "pc":
                self.fixes.append((off if pc is None else pc, ex))
                return "0u"
            return f"(unsigned int){ex}"
        if off in self.relocs and t != "ptr":
            if t in ("u32", "s32") and self.relocs[off][0] in Init.literal_targets:
                self.notes.add("reloc-literal")
            else:
                self.fail(f"relocation at +0x{off:X} on a {t} slot")
        if t == "ptr":
            if off in self.relocs:
                return self.target_expr(*self.relocs[off])
            v = struct.unpack_from(">I", self.raw, off)[0]
            if v == 0:
                return "0"
            self.notes.add("raw-ptr")
            return f"(void *)0x{v:08X}u"
        if t in ("u8", "char"):
            return f"0x{self.raw[off]:02X}"
        if t == "s8":
            return str(struct.unpack_from(">b", self.raw, off)[0])
        if t == "u16":
            return f"0x{struct.unpack_from('>H', self.raw, off)[0]:04X}"
        if t == "s16":
            return str(struct.unpack_from(">h", self.raw, off)[0])
        if t == "u32":
            return f"0x{struct.unpack_from('>I', self.raw, off)[0]:08X}u"
        if t == "s32":
            v = struct.unpack_from(">i", self.raw, off)[0]
            return "(-2147483647-1)" if v == -2**31 else str(v)
        if t == "u64":
            return f"0x{struct.unpack_from('>Q', self.raw, off)[0]:016X}ull"
        if t == "s64":
            v = struct.unpack_from(">q", self.raw, off)[0]
            return "(-9223372036854775807ll-1)" if v == -2**63 else f"{v}ll"
        if t == "f32":
            v = struct.unpack_from(">f", self.raw, off)[0]
            if not math.isfinite(v):
                self.fail(f"non-finite f32 at +0x{off:X}")
            return float_lit(v, "f")
        if t == "f64":
            v = struct.unpack_from(">d", self.raw, off)[0]
            if not math.isfinite(v):
                self.fail(f"non-finite f64 at +0x{off:X}")
            return float_lit(v, "")
        raise ValueError(t)

    def zero(self, t, off, ptr=4):
        s, _ = layout(t, 4)
        if any(self.raw[off:off + s]):
            return False
        return not any(off <= r < off + s for r in self.relocs)

    def build(self, t, off, depth=0, pc=None):
        if pc is None:
            pc = off
        if isinstance(t, str):
            return self.scalar(t, off, pc)
        if t[0] == "arr":
            et = t[2]
            es, _ = layout(et, 4)
            ps, _ = layout(et, 8)
            n = t[1]
            if et == "char":
                bs = bytes(self.raw[off:off + n])
                for r in self.relocs:
                    if off <= r < off + n:
                        self.fail(f"relocation at +0x{r:X} in a char array")
                return c_string(bs.rstrip(b"\0"))
            last = n
            while last > 0 and self.zero(et, off + (last - 1) * es):
                last -= 1
            parts = [self.build(et, off + i * es, depth + 1, pc + i * ps) for i in range(last)]
            if not parts:
                return "{0}"
            per = 12 if isinstance(et, str) else 1
            lines = [", ".join(parts[i:i + per]) for i in range(0, len(parts), per)]
            ind = "    " * (depth + 1)
            return "{\n" + ind + (",\n" + ind).join(lines) + "\n" + "    " * depth + "}"
        offs = field_offsets(t, 4)
        poffs = field_offsets(t, 8)
        if t[0] == "union":
            errs = []
            for i, (fn, f) in enumerate(t[1]):
                try:
                    s, _ = layout(f, 4)
                    tsize = layout(t, 4)[0]
                    rest = bytes(self.raw[off + s: off + tsize])
                    if any(rest) or any(off + s <= r < off + tsize for r in self.relocs):
                        self.fail("union member does not cover the bytes")
                    v = self.build(f, off, depth + 1, pc)
                    return "{ " + (f".{fn} = " if i and fn else "") + v + " }" if (i == 0 or fn) else self.fail("anon union member")
                except TypeError as e:
                    errs.append(str(e))
            self.fail("no union member fits: " + "; ".join(errs))
        # struct: padding must be zero, trailing zero fields dropped
        end = off
        for (fn, f), fo in zip(t[1], offs):
            if any(self.raw[end:off + fo]) or any(end <= r < off + fo for r in self.relocs):
                self.fail(f"non-zero struct padding at +0x{end:X}")
            end = off + fo + layout(f, 4)[0]
        tsz = layout(t, 4)[0]
        if any(self.raw[end:off + tsz]) or any(end <= r < off + tsz for r in self.relocs):
            self.fail(f"non-zero struct tail padding at +0x{end:X}")
        last = len(t[1])
        while last > 0 and self.zero(t[1][last - 1][1], off + offs[last - 1]):
            last -= 1
        parts = [self.build(f, off + fo, depth + 1, pc + po)
                 for (fn, f), fo, po in list(zip(t[1], offs, poffs))[:last]]
        if not parts:
            return "{0}"
        return "{ " + ", ".join(parts) + " }"


def float_lit(v, suf):
    if v == 0:
        return ("-0.0" if math.copysign(1, v) < 0 else "0.0") + suf
    r = repr(v)
    if float(r) == v and ("e" in r or "." in r) and len(r) < 20:
        return r + suf
    return v.hex() + suf


# --------------------------------------------------------------------------- the model

class Label:
    __slots__ = ("name", "cname", "sec", "addr", "size", "unit", "region", "obj", "raw",
                 "relocs", "action", "reason", "type", "tsrc", "note", "file", "pool",
                 "packed", "notes", "interior", "_refs", "bss_decls", "span")


class Model:
    def __init__(self, root, build, dol, regions="ABD?", aurora_include=None):
        self.aurora_include = aurora_include
        self.root, self.build = root, build
        self.dol = Dol(dol) if dol else None
        self.syms = load_symbols(root)
        cnt = collections.Counter(s.name for s in self.syms)
        self.dup = {n for n, c in cnt.items() if c > 1}
        self.by_name = {}
        for s in self.syms:
            self.by_name.setdefault(s.name, s)
        self.text_names = {s.name for s in self.syms if s.sec in (".text", ".init")}
        Init.literal_targets = frozenset(s.name for s in self.syms if s.sec in (".text", ".init") and s.kind == "label")
        self.sym_at = {}
        for s in self.syms:
            if s.sec not in (".text", ".init"):
                self.sym_at.setdefault(s.addr, s)
        self.fn_ranges = sorted((s.addr, s.addr + s.size, s.name) for s in self.syms
                                if s.sec in (".text", ".init") and s.kind == "function")
        self.st, self.promote, self.cdata = load_status(root)
        self.splits = load_splits(root)
        self.pc_src = pc_sources(root, self.st, self.promote)
        self.src_ids = src_identifiers(root, self.pc_src)
        self.regions = set(regions)
        self.hand = load_hand(root)
        self.lo_bytes = load_lo_bytes(root)
        self.types = load_types(root, self.hand)
        self.gx_ctypes = load_gx_ctypes(root)
        self._scan()

    # ---- ownership / region
    def owned_by_c(self, unit, sec, addr):
        if unit.startswith("auto_"):
            return False
        s = self.st.get(unit)
        if s == "Matching":
            return True
        if unit in self.promote:
            for csec, lo, hi in self.cdata.get(unit, []):
                if csec == sec and (lo is None or lo <= addr < hi):
                    return True
        return False

    def scan_text_refs(self):
        """label -> Counter(region of every instruction that references it) from dtk's text asm."""
        rx = re.compile(r'^/\* ([0-9A-F]{8}) .*?(?:([A-Za-z_][A-Za-z0-9_]*)|"([^"]+)")@(?:ha|l|h|sda21|sda2)\b')
        refs = collections.defaultdict(collections.Counter)
        for unit, path in load_units(self.root, self.build):
            with open(path, encoding="utf-8", errors="replace") as f:
                for line in f:
                    if not line.startswith("/*") or "@" not in line:
                        continue
                    m = rx.match(line)
                    if m:
                        refs[m.group(2) or m.group(3)][region_of(int(m.group(1), 16))] += 1
        return refs

    def label_region(self, name, unit, sec, addr):
        """Split unit: its code's region.  Auto unit: the region(s) of the code that
        references the label (game/engine wins over SDK), else the split neighbours."""
        sp = self.splits.get(unit)
        if sp and any(k in sp for k in (".text", ".init")):
            return self.unit_region(unit, sec, addr)
        c = self.text_refs.get(name) if name not in self.dup else None
        if c:
            abd = {k: v for k, v in c.items() if k in "ABD"}
            if abd:
                return max(abd, key=abd.get)
            return "C"
        return self.unit_region(unit, sec, addr)

    def unit_region(self, unit, sec, addr):
        sp = self.splits.get(unit)
        if sp:
            for k in (".text", ".init"):
                if k in sp:
                    return region_of(sp[k][0])
        # auto unit: the split neighbours of THIS address in the same section
        if not hasattr(self, "_secidx"):
            import bisect
            self._secidx = {}
            for u, secs in self.splits.items():
                r = None
                for k in (".text", ".init"):
                    if k in secs:
                        r = region_of(secs[k][0])
                if r is None:
                    continue
                for sn, (lo, hi) in secs.items():
                    self._secidx.setdefault(sn, []).append((lo, r))
            for v in self._secidx.values():
                v.sort()
        import bisect
        lst = self._secidx.get(sec, [])
        i = bisect.bisect_right(lst, (addr, "~"))
        prev = lst[i - 1][1] if i > 0 else None
        nxt = lst[i][1] if i < len(lst) else None
        rs = {x for x in (prev, nxt) if x}
        return rs.pop() if len(rs) == 1 else "?"

    def fn_containing(self, addr):
        import bisect
        i = bisect.bisect_right(self.fn_ranges, (addr, 1 << 40, "")) - 1
        if i >= 0 and self.fn_ranges[i][0] <= addr < self.fn_ranges[i][1]:
            return self.fn_ranges[i]
        return None

    def _scan(self):
        self.text_refs = self.scan_text_refs()
        self.labels = []
        self.units = []
        for unit, path in load_units(self.root, self.build):
            ulabels = []
            for sec, lo, hi, objs in parse_asm(path):
                if sec not in INIT_SECS + BSS_SECS + RUNTIME_SECS:
                    continue
                for o in objs:
                    reg = self.label_region(o["name"], unit, sec, o["addr"])
                    L = Label()
                    L.name, L.sec, L.addr, L.size = o["name"], sec, o["addr"], o["size"]
                    L.unit, L.region, L.obj = unit, reg, o
                    L.cname = cname_of(L.name, L.addr, self.dup)
                    L.relocs = {off: (t, a) for off, k, sz, t, a in o["items"] if k == "p"}
                    L.raw = None
                    L.type = L.tsrc = L.note = L.file = None
                    L.pool, L.packed, L.notes, L.interior = False, False, set(), False
                    L.span, L.bss_decls = None, []
                    L.action, L.reason = self._classify(L, unit, sec, o)
                    ulabels.append(L)
            self.units.append((unit, ulabels))
            self.labels += ulabels
        self.by_label = {}
        for L in self.labels:
            self.by_label.setdefault(L.name, []).append(L)
        self._closure()

    def _classify(self, L, unit, sec, o):
        if sec in RUNTIME_SECS:
            return "skip", "runtime-section"
        if self.owned_by_c(unit, sec, L.addr):
            return "c", "defined-by-C"
        ks = {it[1] for it in o["items"]}
        if "r" in ks or L.name.startswith("jumptable_"):
            return "skip", "jumptable"
        rel = [it for it in o["items"] if it[1] == "p"]
        if rel and all(t in self.text_names and a != 0 and self.fn_containing(
                self.by_name[t].addr + a) for _, _, _, t, a in rel):
            return "skip", "jumptable(code-address table)"
        is_lbl = bool(re.match(r"^(lbl_[0-9A-Fa-f]{8}|@\d+)$", L.name))
        if is_lbl and ((sec == ".sdata2" and not rel) or
                       (sec == ".rodata" and ks and ks <= {"f", "d"})):
            L.pool = True
        return "emit", ""

    def _closure(self):
        need = set()
        for L in self.labels:
            if L.action != "emit":
                continue
            if L.pool:
                L.action, L.reason = "pending", "pool"
            elif L.region not in self.regions:
                L.action, L.reason = "pending", f"region-{L.region}"
        # roots: referenced by name from PC-compiled C; then relocations of emitted labels
        work = [L for L in self.labels if L.action == "emit"]
        for L in self.labels:
            # region-C labels: no game/engine instruction references them (label_region
            # proves that), so a same-named token in game C is not a use -- data refs only
            if L.action == "pending" and L.pool and (L.name in self.src_ids or L.cname in self.src_ids):
                L.action, L.reason = "emit", L.reason + ",src-ref"
                work.append(L)
        while work:
            L = work.pop()
            for t, a in L.relocs.values():
                T = self.lookup(t, L.unit)
                if T is not None and T.action == "pending":
                    T.action, T.reason = "emit", T.reason + ",data-ref"
                    work.append(T)
        for L in self.labels:
            if L.action == "pending":
                L.action = "skip"
                L.reason = ("pool-unreferenced" if L.pool else
                            f"{L.reason}-unreferenced")

    # ---- values + types
    def resolve_types(self):
        for L in self.labels:
            if L.action != "emit":
                continue
            L.raw = bytes(L.size) if L.sec in BSS_SECS else self.dol.read(L.addr, L.size)
            if L.raw is None:
                raise SystemExit(f"{L.name}: 0x{L.addr:08X}+{L.size:#x} not in main.dol")
            self._type_label(L)
        self.plan_spans()

    # ---- spans: one C view over several consecutive labels
    def plan_spans(self):
        """A C declaration LARGER than its label that covers the following labels (a
        driver struct over several buffers, a record table over its neighbours)
        is a grouped view: on PC every label is its own object, so writes through the
        view land in unrelated memory.  Such a label becomes a SPAN: one object of the
        declared type (+ a byte tail when the last covered label ends past it) named
        d2c_span_<ADDR>, and every covered label an assembler alias (.set) at its offset
        in that object -- the GC offset on GC, the offset of the same member of the
        declared type on PC.  Blocked (-> self.span_blocked, reason) when a covered label
        is defined by C, a covered label starts inside a scalar/padding of the type, or
        the bytes/relocations do not fit the type."""
        self.spans, self.span_blocked = [], []
        bysec = collections.defaultdict(list)
        for L in self.labels:
            bysec[L.sec].append(L)
        for v in bysec.values():
            v.sort(key=lambda x: x.addr)
        taken = set()
        for H in sorted((L for L in self.labels if L.action == "emit"), key=lambda x: x.addr):
            if id(H) in taken:
                continue
            best = None
            for src, d in self.types.get(H.addr, []):
                if src not in ("hand", "src-decl"):
                    continue
                try:
                    t = parse_desc(d)
                except ValueError:
                    continue
                if not isinstance(t, str) and t[0] == "arr" and t[1] is None:
                    continue
                S = layout(t, 4)[0]
                if S > H.size and (best is None or S > best[0]):
                    best = (S, t, d)
            if not best:
                continue
            S, T, d = best
            cov = [X for X in bysec[H.sec] if H.addr <= X.addr < H.addr + S]
            if len(cov) < 2:
                continue
            E = max(max(X.addr + X.size for X in cov), H.addr + S)
            why = None
            if any(X.action == "c" for X in cov):
                why = "covers a label defined by C: " + ",".join(X.name for X in cov if X.action == "c")
            elif any(id(X) in taken for X in cov):
                why = "overlaps an earlier span"
            offs = {}
            if not why:
                for X in cov:
                    if X.action != "emit":
                        continue
                    g = X.addr - H.addr
                    if g >= S:
                        continue
                    if map_off(T, g, 8) is None:
                        why = f"{X.name} starts at +0x{g:X}, inside a scalar or padding of {d[:60]}"
                        break
            sp = {"head": H, "type": T, "desc": d, "S": S, "E": E - H.addr, "labels": cov,
                  "bss": H.sec in BSS_SECS}
            if not why and not sp["bss"]:
                raw = self.dol.read(H.addr, sp["E"])
                rel = {}
                for X in cov:
                    for off, v in X.relocs.items():
                        rel[X.addr - H.addr + off] = v
                sp["raw"], sp["relocs"] = raw, rel
                try:
                    Init(raw, rel, lambda *a: "0", set()).build(span_type(sp, "gc"), 0)
                except TypeError as e:
                    why = f"DOL bytes do not fit the type: {e}"
            if why:
                self.span_blocked.append((H, d, why))
                continue
            for X in cov:
                taken.add(id(X))
                if X.action == "emit":
                    X.span = sp
            self.spans.append(sp)
            sp["cname"] = f"d2c_span_{H.addr:08X}"

    def _type_label(self, L):
        notes = []
        L.bss_decls = []
        gx = self.gx_ctypes.get(L.addr)
        if gx:
            hs = host_sdk_sizes(self.aurora_include)[gx[0]] * gx[1]
            if L.sec in BSS_SECS:
                # the PC allocation must hold Aurora's object (emit sees a larger decl)
                L.bss_decls.append(("arr", hs, "u8"))
            elif hs != L.size:
                print(f"data2c: {L.name}: initialised {gx[0]} is 0x{L.size:X} on GC but "
                      f"0x{hs:X} on the PC -- needs a host conversion", file=sys.stderr)
        row = self.types.get(L.addr) if self.types else None
        cands = []
        if row:
            for src, d in row:
                cands.append((src, d))
        for src, d in cands:
            try:
                t = parse_desc(d)
            except ValueError as e:
                notes.append(f"{src}: {e}")
                continue
            t, rn = fit_size(t, L.size)
            if rn:
                notes.append(f"{src}: {rn}")
            sz = layout(t, 4)[0]
            if L.sec in BSS_SECS and src == "src-decl":
                L.bss_decls.append(t)
            if sz != L.size:
                notes.append(f"{src} rejected: size 0x{sz:X} != 0x{L.size:X}")
                continue
            if L.sec in BSS_SECS:
                # keep scanning: every src-decl must land in bss_decls, so the PC
                # allocation covers the largest PC layout (not just the first match)
                if L.type is None:
                    L.type, L.tsrc = t, src
                continue
            try:
                Init(L.raw, L.relocs, lambda *a: "0", set()).build(t, 0)
            except TypeError as e:
                notes.append(f"{src} rejected: {e}")
                continue
            L.type, L.tsrc = t, src
            break
        if L.type is None:
            if L.sec in BSS_SECS:
                L.type, L.tsrc = ("arr", L.size, "u8"), "asm-directive"
            else:
                sym = self.by_name.get(L.name)
                for hint in ([sym.hint] if sym and sym.hint else []) + [None]:
                    t, src = desc_from_items(L.obj, L.raw, hint)
                    try:
                        Init(L.raw, L.relocs, lambda *a: "0", set()).build(t, 0)
                    except TypeError as e:
                        notes.append(f"{src} {fmt_desc(t)[:40]} rejected: {e}")
                        continue
                    L.type, L.tsrc = t, src
                    break
                else:
                    raise SystemExit(f"{L.name}: no type fits: {notes}")
        if L.tsrc == "hand":
            # the hand type won: still record how the C's own declarations fit (typefix)
            for src, d in cands:
                if src != "src-decl":
                    continue
                try:
                    t = fit_size(parse_desc(d), L.size)[0]
                except ValueError:
                    continue
                sz = layout(t, 4)[0]
                if sz != L.size:
                    notes.append(f"{src} rejected: size 0x{sz:X} != 0x{L.size:X}")
                    continue
                if L.sec not in BSS_SECS:
                    try:
                        Init(L.raw, L.relocs, lambda *a: "0", set()).build(t, 0)
                    except TypeError as e:
                        notes.append(f"{src} rejected: {e}")
        if L.sec not in BSS_SECS and not L.relocs and not has_ptr(L.type):
            mt = merge_views(L, row or [])
            if mt is not None:
                notes.append(f"merged {L.tsrc} + other src-decl views")
                L.type, L.tsrc = mt, "src-merge"
            else:
                bt = byte_view(L, row or [], self.lo_bytes)
                if bt is not None:
                    notes.append(f"{L.tsrc} {fmt_desc(L.type)[:30]} width guess: every C view reads bytes")
                    L.type, L.tsrc = bt, "byte-view"
        # TEXT IN AN INTEGER: a C declaration that types a string as u32/s32 (`*(u32*)buf = lbl;` copying 4
        # characters) is byte-correct on GC, but emitted as host integers it reverses every 4 bytes on a
        # little-endian PC. The C only moves the bytes, so emit
        # them as text. A label that IS integers that happen to spell text (njChunkMagics,
        # compared as host u32 magics) needs a `hand` row, which wins before this.
        if (L.tsrc in ("src-decl", "src-merge") and L.sec not in BSS_SECS and not L.relocs
                and wide_int(L.type) and (looks_text(L.raw) or (text_pool(L.raw) and flat_ints(L.type)))):
            notes.append(f"{L.tsrc} {fmt_desc(L.type)} holds text: emitted as char[]")
            L.type, L.tsrc = ("arr", L.size, "char"), "text"
        L.note = "; ".join(notes)
        # untyped structs whose natural layout differs from the DOL get packed
        if L.tsrc in ("asm-directive", "sym-hint") and needs_pack(L.type):
            L.packed = True

    # ---- per-unit C files
    def target_expr_for(self, L, emitted):
        def ex(t, a):
            T = self._target(t, L.unit)
            nm = T[0]
            L._refs.add(T[:3])
            if T[4]:
                L.notes.add(T[4])
            if T[2] == "text":
                base = f"(void *)&{nm}"
                return base if a == 0 else f"(void *)((char *)&{nm} + 0x{a:X})"
            if T[3] is not None and has_ptr(T[3]) and a:
                L.notes.add("interior-ptr")
            return f"(void *)&{nm}" if a == 0 else f"(void *)((char *)&{nm} + 0x{a:X})"
        return ex

    def _emit_span(self, sp, target, reg, local, externs):
        H = sp["head"]
        T = span_type(sp, target)
        reg._walk(T) if not isinstance(T, str) else None
        if not isinstance(T, str) and T[0] in ("struct", "union"):
            reg.name(T)
        const = "const " if H.sec in CONST_SECS else ""
        d = reg.decl(T, sp["cname"])
        names = ", ".join(X.name for X in sp["labels"] if X.span is sp)
        out = [f"/* SPAN {H.sec} 0x{H.addr:08X}..0x{H.addr + sp['E']:08X}: {sp['desc'][:100]} */",
               f"/*   one object for {names} */"]
        if sp["bss"]:
            out.append(f"{d}{' __attribute__((aligned(16)))' if target == 'pc' else ' __attribute__((aligned(8)))'};")
        else:
            H.notes = set()
            ex = self.target_expr_for(H, local)
            body = Init(sp["raw"], sp["relocs"], ex, H.notes).build(T, 0)
            for R in H._refs:
                if not R[1] or R[0] not in local:
                    externs[R[0]] = R[2]
            al = 16 if target == "pc" else 8
            out.append(f"{const}{d} __attribute__((aligned({al}))) = {body};")
        asm, asserts = [], []
        for X in sp["labels"]:
            if X.span is not sp:
                continue
            off = span_off(sp, X, target)
            asm.append(f'    ".globl {X.cname}\\n.type {X.cname}, @object\\n'
                       f'.set {X.cname}, {sp["cname"]} + 0x{off:X}\\n.size {X.cname}, 0x{X.size:X}\\n"')
            # the alias offset is data2c's layout model; the compiler must agree
            g = X.addr - H.addr
            chunked = not isinstance(T, str) and T[0] == "struct" and T[1][0][0] == "view"
            view_t = T[1][0][1] if chunked else T
            if chunked and g >= sp["S"]:
                path = f"tail.c{g:X}" if target == "pc" else f"tail[{g - sp['S']}]"
            else:
                path = map_path(view_t, g).lstrip(".")
                if chunked:
                    path = "view" + ("." + path if path and not path.startswith("[") else path)
            tn = reg.name(T) if not isinstance(T, str) and T[0] in ("struct", "union") else None
            if tn and path and "?" not in path:
                asserts.append(f"_Static_assert(__builtin_offsetof({tn}, {path}) == 0x{off:X}, "
                               f"\"{X.cname} offset\");")
            if target == "pc" and X.size >= 16 and off % 16:
                asserts.append(f"/* MISALIGNED: {X.cname} at +0x{off:X} (a real view member sits "
                               f"there; x86-64 clang assumes 16-aligned arrays) */")
        out.append("__asm__(\n" + "\n".join(asm) + ");\n")
        out.extend(asserts)
        return "\n".join(out) + "\n"

    def lookup(self, name, unit):
        Ls = self.by_label.get(name, [])
        if len(Ls) > 1:
            same = [x for x in Ls if x.unit == unit]
            if same:
                return same[0]
        return Ls[0] if Ls else None

    def _target(self, name, unit):
        """(cname, defined-in-a-d2c-file?, 'text'|'data', type or None, problem or None)."""
        if name in self.text_names:
            s = self.by_name[name]
            prob = None if IDENT.match(name) and name not in self.dup else "text-target-not-linkable"
            return (name, False, "text", None, prob)
        T = self.lookup(name, unit)
        if T is not None and T.action == "emit":
            return (T.cname, True, "data", T.type, None)
        if T is not None and T.action == "c":
            prob = None if IDENT.match(name) and name not in self.dup else "target-is-C-local"
            return (name, False, "data", None, prob)
        if T is not None:
            return (T.cname, False, "data", None, f"target-skipped:{T.reason}")
        return (name, False, "data", None, "target-unknown")

    def emit(self, out, target):
        out = pathlib.Path(out)
        out.mkdir(parents=True, exist_ok=True)
        for old in out.glob("d2c_*.c"):
            old.unlink()
        reg = TypeReg(self.hand[1] if self.hand else None)
        manifest = []
        packed = set()
        ptr = 4 if target == "gc" else 8
        files = []
        for unit, labels in self.units:
            E = [L for L in labels if L.action == "emit"]
            if not E:
                continue
            fname = "d2c_" + re.sub(r"[^A-Za-z0-9_]", "_", re.sub(r"\.(c|cpp|s)$", "", unit)) + ".c"
            defs, externs, njfix = [], {}, []
            local = {L.cname: L for L in E}
            for L in sorted(E, key=lambda x: x.addr):
                L.file = fname
                L._refs = set()
                if L.span is not None:
                    if L.span["head"] is L:
                        defs.append(self._emit_span(L.span, target, reg, local, externs))
                    continue
                t = L.type
                if L.sec in BSS_SECS and target == "pc" and (
                        L.tsrc == "asm-directive"
                        or any(layout(d, 8)[0] > layout(t, 8)[0] for d in L.bss_decls)):
                    # untyped, or another C declaration is larger on PC than the
                    # chosen one (padRecPtrs: a {ptr,u8[20]} view vs a [6]ptr view)
                    t = ("arr", bss_pc_size(L), "u8")
                decl_name = L.cname
                if not isinstance(t, str) and t[0] in ("struct", "union"):
                    tn = reg.name(t)
                    if L.packed:
                        packed.add(tn)
                elif not isinstance(t, str):
                    reg._walk(t)
                    inner = t
                    while not isinstance(inner, str) and inner[0] == "arr":
                        inner = inner[2]
                    if L.packed and not isinstance(inner, str):
                        packed.add(reg.name(inner))
                const = "const " if L.sec in CONST_SECS else ""
                d = reg.decl(t, decl_name)
                align = ""
                if L.packed:
                    align = " __attribute__((aligned(4)))"
                if L.sec in BSS_SECS:
                    defs.append(f"/* {L.sec} 0x{L.addr:08X} size 0x{L.size:X} [{L.tsrc}] */\n"
                                f"{d}{' __attribute__((aligned(16)))' if target == 'pc' else ''};\n")
                    continue
                L.notes = set()
                ini = Init(L.raw, L.relocs, self.target_expr_for(L, local), L.notes, target)
                try:
                    body = ini.build(t, 0)
                except TypeError as e:
                    raise SystemExit(f"{L.name}: {e} (type {fmt_desc(t)})")
                for T in L._refs:
                    if not T[1] or T[0] not in local:
                        externs[T[0]] = T[2]
                if ini.fixes:
                    const = ""      # the constructor writes the NJPTR handles
                    L.notes.add("njptr-fixup")
                    for po, ex in ini.fixes:
                        njfix.append(f"    *(unsigned int*)((char*)&{L.cname} + 0x{po:X}) = "
                                     f"(unsigned int)(unsigned long)({ex});")
                defs.append(f"/* {L.sec} 0x{L.addr:08X} size 0x{L.size:X} [{L.tsrc}] */\n"
                            f"{const}{d}{align} = {body};\n")
            # forward declarations for labels of this file used before definition
            fwd = []
            for L in sorted(E, key=lambda x: x.addr):
                if L.sec in BSS_SECS and L.span is None:
                    continue
                const = "const " if L.sec in CONST_SECS and "njptr-fixup" not in L.notes else ""
                t = L.type
                fwd.append(f"extern {const}{reg.decl(t, L.cname)};")
            hdr = [f"/* GENERATED by port/tools/data2c.py from main.dol -- DO NOT COMMIT (game data).",
                   f" * unit {unit}, region {E[0].region}, target {target} */",
                   '#include "d2c_types.h"', ""]
            for n in sorted(externs):
                if n in local:
                    continue
                hdr.append(f"extern void {n}(void);" if externs[n] == "text" else f"extern char {n}[];")
            hdr += fwd + [""]
            if njfix:
                # NJPTR slots of DOL data (d2c_njptr fields): 32-bit handles of DOL/bss
                # addresses, stored before main (the non-PIE image is below 4 GB)
                cname = "d2c_njfix_" + re.sub(r"[^A-Za-z0-9_]", "_", fname[:-2])
                defs.append(f"__attribute__((constructor)) static void {cname}(void) {{\n"
                            + "\n".join(njfix) + "\n}\n")
            (out / fname).write_text("\n".join(hdr) + "\n" + "\n".join(defs))
            files.append(fname)
            manifest.append((fname, unit, E[0].region, len(E), sum(L.size for L in E)))
        (out / "d2c_types.h").write_text(reg.header(packed))
        if self.hand:
            (out / "d2c_hand.h").write_text(HAND_H.read_text())
        with open(out / "manifest.tsv", "w") as f:
            f.write("file\tunit\tregion\tlabels\tbytes\n")
            for r in manifest:
                f.write("\t".join(map(str, r)) + "\n")
        with open(out / "labels.tsv", "w") as f:
            f.write("address\tlabel\tcname\tsection\tsize\tunit\tregion\taction\treason\t"
                    "type\ttype_source\tnote\tfile\n")
            for L in sorted(self.labels, key=lambda x: x.addr):
                f.write(f"0x{L.addr:08X}\t{L.name}\t{L.cname}\t{L.sec}\t0x{L.size:X}\t{L.unit}\t"
                        f"{L.region}\t{L.action}\t{L.reason}\t"
                        f"{fmt_desc(L.type) if L.type else ''}\t{L.tsrc or ''}\t"
                        f"{'; '.join(filter(None, [L.note or '', ','.join(sorted(L.notes))]))}\t"
                        f"{L.file or ''}\n")
        return files


def _view_type(d, size):
    try:
        t = parse_desc(d)
    except ValueError:
        return None
    if not isinstance(t, str) and t[0] == "arr" and t[1] is None:
        t = fit_size(t, size)[0]
        if t[1] is None:
            # an unsized record array whose label is N records + a short tail (gActionTable):
            # the view covers the N whole records
            es = layout(t[2], 4)[0]
            if not es or size < es:
                return None
            t = ("arr", size // es, t[2])
    return t


def merge_views(L, row):
    """A pointer-free label that C reads through several declarations of different scalar
    widths (a record table typed `{u8 unk00[0x14]; s16 atk;...}` in one TU and bytes in
    another): on a little-endian host each multi-byte field a C view reads must be emitted
    AS that scalar, or the view reads swapped bytes.  -> a merged type whose multi-byte
    leaves are the union of every view's (first view wins an overlap; the overlap stays
    a c-view-width hazard), strings stay char, everything else bytes; or None when no
    view needs it.  Views are merged per element when they are arrays of one record
    size.  Pointer-free only: there GC and PC offsets are equal, so a flat struct is exact."""
    views = []
    decl = [x for x in row if x[0] in ("hand", "src-decl")]
    # a C declaration outranks dtk's directive guess; the chosen C type outranks the rest
    order = ([("chosen", fmt_desc(L.type))] + decl if L.tsrc in ("hand", "src-decl")
             else decl + [("chosen", fmt_desc(L.type))])
    guess = L.tsrc in ("asm-directive", "sym-hint")
    for src, d in order:
        t = _view_type(d, L.size)
        if t is None or has_ptr(t) or layout(t, 4)[0] > L.size:
            continue
        views.append((src, t))
    # dtk's width guess is no evidence of how C reads the bytes: when a C declaration of the
    # label has multi-byte leaves, the guess is dropped
    if guess and any(src != "chosen" and any(sz > 1 for _, sz, _, _ in leaves(t, 4))
                     for src, t in views):
        views = [(src, t) for src, t in views if src != "chosen"]
    views = [t for _, t in views]
    if len(views) < 2 and not any(v != L.type for v in views):
        return None
    # record size: the element size of the typed (multi-byte-bearing) array views
    def elem(t):
        if not isinstance(t, str) and t[0] == "arr" and not isinstance(t[2], str):
            return layout(t[2], 4)[0], t[2]
        return None
    typed = [v for v in views if any(sz > 1 for _, sz, _, _ in leaves(v, 4))]
    if not typed:
        return None
    es = {elem(v)[0] if elem(v) else None for v in typed}
    period = es.pop() if len(es) == 1 else None
    tail = 0                      # bytes after the last whole record (kept as u8)
    if period and L.size % period:
        # N whole records + a short tail: still periodic when every typed view is an array of
        # that record (gActionTable)
        if all(isinstance(v, tuple) and v[0] == "arr" for v in typed):
            tail = L.size % period
        else:
            period = None
    span = period or L.size
    kinds = [None] * span          # per byte: None | (kind, start)
    conflict = False
    def claim(off, sz, k):
        nonlocal conflict
        if off + sz > span:
            return
        cur = kinds[off:off + sz]
        if all(c is None for c in cur):
            for i in range(sz):
                kinds[off + i] = (k, off)
        elif not all(c is not None and c[1] == off and c[0][1] == k[1] for c in cur):
            conflict = True
    srcs = []
    for v in views:
        if period:
            e = elem(v)
            if e and e[0] == period:
                srcs.append(e[1])
            elif any(sz > 1 for _, sz, _, _ in leaves(v, 4)):
                return None          # a typed flat view of a periodic table: keep as is
        else:
            srcs.append(v)
    for v in srcs:
        for off, sz, cls, pad in leaves(v, 4):
            if sz > 1 and not pad:
                claim(off, sz, (("f32" if sz == 4 else "f64") if cls == "f" else
                                {2: "u16", 4: "u32", 8: "u64"}[sz], sz))
    for v in srcs:
        def chars(t, base):
            if isinstance(t, str):
                return
            if t[0] == "arr" and t[2] == "char":
                for i in range(t[1] or 0):
                    if base + i < span and kinds[base + i] is None:
                        kinds[base + i] = (("char", 1), base + i)
                return
            if t[0] == "arr":
                es_ = layout(t[2], 4)[0]
                for i in range(t[1] or 0):
                    chars(t[2], base + i * es_)
                return
            for (fn, f), fo in zip(t[1], field_offsets(t, 4)):
                chars(f, base + fo)
        chars(v, 0)
    cells, i = [], 0
    raw = L.raw
    while i < span:
        k = kinds[i]
        if k is None:
            cells.append((i, "u8"))
            i += 1
            continue
        (kk, sz), st = k
        if kk in ("f32", "f64"):
            ok = True
            for base in range(0, L.size - tail, span):
                v = struct.unpack_from(">f" if kk == "f32" else ">d", raw, base + i)[0]
                ok &= math.isfinite(v)
            if not ok:
                kk = "u32" if kk == "f32" else "u64"
        cells.append((i, kk))
        i += sz
    new = _struct_of(cells)
    if needs_pack(new) or layout(new, 4)[0] != span:
        return None
    if period:
        new = ("arr", L.size // period, new)
        if tail:
            new = ("struct", (("f0", new), ("f1", ("arr", tail, "u8"))))
    if conflict:
        L.notes.add("view-conflict")
    # nothing gained: every multi-byte leaf the views read is already a leaf of the type
    have = {(o, sz) for o, sz, _, _ in leaves(L.type, 4)}
    want = {(o, sz) for o, sz, _, _ in leaves(new, 4) if sz > 1}
    if want <= have:
        return None
    try:
        Init(L.raw, L.relocs, lambda *a: "0", set()).build(new, 0)
    except TypeError:
        return None
    return new


def load_lo_bytes(root):
    """Labels a byte-element LBL_OFF site can read (port/data/lbloff_bytes.tsv, port/tools/labeloff.py)."""
    p = soapaths.PORT / "data" / "lbloff_bytes.tsv"
    if not p.exists():
        return set()
    return {ln.split("\t")[1] for ln in p.read_text().splitlines() if ln and not ln.startswith("#")}


def byte_view(L, row, lo_bytes=frozenset()):
    """A label dtk typed by a `.4byte`/`.2byte` width GUESS (asm-directive / sym-hint) that every
    C declaration of it reads as BYTES (char / u8 / s8 arrays and structs, whatever their size):
    on a little-endian host the guess reverses each 4-byte group of what the C reads.  A declaration that was
    rejected for its size never reaches merge_views (gCrewPostNameTable: whole rows + a tail), so it is judged here.
    A label in `lo_bytes` (a byte-element LBL_OFF site lands in it) counts as a byte view too: those
    labels may have NO C declaration of their own.
    -> u8[size] (char[size] when the bytes are text), or None.  Declarations are judged by their
    leaf widths only (a size-rejected view still says how the C reads the bytes).  It does NOT
    see a read through a raw byte offset or a view data2c never saw (those stay hazards)."""
    if L.tsrc not in ("asm-directive", "sym-hint") or has_ptr(L.type):
        return None
    if not any(sz > 1 for _, sz, _, _ in leaves(L.type, 4)):
        return None
    nbyte = 1 if L.name in lo_bytes else 0
    for src, d in row:
        if src not in ("hand", "src-decl"):
            continue
        try:
            t = parse_desc(d)
        except ValueError:
            continue
        t = fit_size(t, L.size)[0]
        if has_ptr(t):
            return None
        lv = leaves(t, 4)
        if any(sz > 1 for _, sz, _, _ in lv):
            return None
        nbyte += bool(lv)
    if not nbyte:
        return None
    return ("arr", L.size, "char" if looks_text(L.raw) else "u8")


def map_off(t, g, ptr):
    """Offset in the `ptr` layout of the byte at GC offset g of type t, when g is the
    START of a leaf or of an aggregate member (else None: inside a scalar/padding)."""
    if g == 0:
        return 0
    if isinstance(t, str):
        return None
    if t[0] == "arr":
        eg, ep = layout(t[2], 4)[0], layout(t[2], ptr)[0]
        if not eg:
            return None
        k, r = divmod(g, eg)
        if k >= (t[1] or 0):
            return None
        m = map_off(t[2], r, ptr)
        return None if m is None else k * ep + m
    if t[0] == "union":
        return map_off(t[1][0][1], g, ptr)
    for (_, f), fg, fp in zip(t[1], field_offsets(t, 4), field_offsets(t, ptr)):
        sz = layout(f, 4)[0]
        if fg <= g < fg + sz:
            m = map_off(f, g - fg, ptr)
            return None if m is None else fp + m
    return None


def map_path(t, g):
    """Member path (`voice[2].buf`) of GC offset g in t, or '' at the start / '?' inside."""
    if g == 0:
        return ""
    if isinstance(t, str):
        return "?"
    if t[0] == "arr":
        eg = layout(t[2], 4)[0]
        k, r = divmod(g, eg)
        return f"[{k}]" + map_path(t[2], r)
    if t[0] == "union":
        return map_path(t[1][0][1], g)
    for i, ((fn, f), fg) in enumerate(zip(t[1], field_offsets(t, 4))):
        if fg <= g < fg + layout(f, 4)[0]:
            return f".{fn or f'f{i}'}" + map_path(f, g - fg)
    return "?"


def span_type(sp, target):
    """The span object's type: the declared view, plus a byte tail when the covered labels
    end past it (bss tail doubled on PC, like untyped bss).  On PC: pc_span()'s aligned
    version of that."""
    if target == "pc":
        return pc_span(sp)["type"]
    tail = sp["E"] - sp["S"]
    T = sp["type"]
    if tail <= 0:
        return T
    n = tail * 2 if (target == "pc" and sp["bss"]) else tail
    return ("struct", (("view", T), ("tail", ("arr", n, "u8"))))


def span_off(sp, X, target):
    """Offset of covered label X in the span object for `target`."""
    if target == "pc":
        return pc_span(sp)["off"][id(X)]
    ptr = 4 if target == "gc" else 8
    g = X.addr - sp["head"].addr
    T = span_type(sp, target)
    if g < sp["S"]:
        return map_off(sp["type"], g, ptr)
    k = 2 if (target == "pc" and sp["bss"]) else 1
    return field_offsets(T, ptr)[1] + (g - sp["S"]) * k


PAD_BYTES = ("u8", "s8", "char")


def _is_pad(fn, f):
    return (not isinstance(f, str) and f[0] == "arr" and f[2] in PAD_BYTES
            and (fn or "").startswith("pad"))


def _gap_before(t, g, n, ok_after=True):
    """t with an n-byte PC-only gap (pcpad) inserted right before the byte at GC offset g,
    or None when that would move a member the C view reads: the gap may only go inside,
    or right before, a byte PAD (`pad*` byte array / a tail chunk) and every member after
    it (here and in the enclosing structs, `ok_after`) must be pad too.  Pads are bytes
    nobody reads through the view, so shifting them is invisible to the C."""
    if isinstance(t, str) or t[0] != "struct":
        return None
    fields = list(t[1])
    offs = field_offsets(t, 4)
    for i, ((fn, f), fg) in enumerate(zip(fields, offs)):
        sz = layout(f, 4)[0]
        if not (fg <= g < fg + sz):
            continue
        after = ok_after and all(_is_pad(a, b) or layout(b, 4)[0] == 0 for a, b in fields[i + 1:])
        gap = (f"_gap{g:X}", ("arr", n, "pcpad"))
        if _is_pad(fn, f):
            if not after:
                return None
            if g == fg:
                new = fields[:i] + [gap, (fn, f)] + fields[i + 1:]
            else:
                k = g - fg
                split = ("struct", (("padlo", ("arr", k, f[2])), gap, ("padhi", ("arr", f[1] - k, f[2]))))
                new = fields[:i] + [(fn, split)] + fields[i + 1:]
            return ("struct", tuple(new))
        if not isinstance(f, str) and f[0] == "struct":
            sub_t = _gap_before(f, g - fg, n, after)
            if sub_t is None:
                return None
            return ("struct", tuple(fields[:i] + [(fn, sub_t)] + fields[i + 1:]))
        return None
    return None


def pc_span(sp):
    """The span's PC object type + every covered label's PC offset, with each covered
    label of 16+ bytes 16-aligned where possible.  x86-64 clang assumes every global ARRAY
    of 16+ bytes is 16-aligned (SysV large-array rule, applied to extern declarations
    too), and a span alias is only as aligned as its offset.
    The tail (labels past the declared view) is laid out label by label (bss chunks
    doubled, like untyped bss) with a gap before each chunk that needs it; inside the
    view a gap goes only into byte pads (_gap_before).  Labels left misaligned are
    listed in sp["pc"]["misaligned"] (reported in data2c_spans.tsv)."""
    if "pc" in sp:
        return sp["pc"]
    H = sp["head"]
    k = 2 if sp["bss"] else 1
    V = sp["type"]
    labs = sorted(sp["labels"], key=lambda x: x.addr)
    tail = [X for X in labs if X.addr - H.addr >= sp["S"]]
    # tail chunks: [S, first label) then each label to the next / E
    cuts = [sp["S"]] + [X.addr - H.addr for X in tail] + [sp["E"]]
    cuts = sorted(set(c for c in cuts if sp["S"] <= c <= sp["E"]))
    chunks = [(f"c{c:X}", ("arr", (d - c) * k, "u8")) for c, d in zip(cuts, cuts[1:]) if d > c]
    need = {X.addr - H.addr for X in labs if X.size >= 16}

    def full(V, chunks):
        if not chunks:
            return V
        return ("struct", (("view", V), ("tail", ("struct", tuple(chunks)))))

    def off_of(T, g):
        if not chunks:
            return map_off(T, g, 8)
        if g < sp["S"]:
            m = map_off(V, g, 8)
            return None if m is None else m
        toff = field_offsets(T, 8)[1]
        tt = T[1][1][1]
        for (fn, f), fp in zip(tt[1], field_offsets(tt, 8)):
            if fn == f"c{g:X}":
                return toff + fp
        return None

    mis = []
    for X in labs:
        g = X.addr - H.addr
        T = full(V, chunks)
        o = off_of(T, g)
        if g not in need or o is None or o % 16 == 0:
            continue
        n = (-o) % 16
        if g >= sp["S"]:
            i = next(j for j, (fn, _) in enumerate(chunks) if fn == f"c{g:X}")
            chunks = chunks[:i] + [(f"_gap{g:X}", ("arr", n, "pcpad"))] + chunks[i:]
            continue
        V2 = _gap_before(V, g, n)
        if V2 is None:
            mis.append(X)
            continue
        V = V2
    T = full(V, chunks)
    offs = {id(X): off_of(T, X.addr - H.addr) for X in labs}
    sp["pc"] = {"type": T, "off": offs, "misaligned": [X for X in mis if offs[id(X)] % 16]}
    return sp["pc"]


def bss_pc_size(L):
    """PC allocation of an untyped bss label: 2x its GC size (a pointer-bearing layout at
    most doubles), and at least the PC size of every C declaration of it (a declaration
    larger than the label = the C reads past it; covered here, flagged by hazards)."""
    n = L.size * 2
    for t in (L.bss_decls or []):
        n = max(n, layout(t, 8)[0])
    return (n + 15) // 16 * 16


def load_hand(root):
    """port/data/d2c_hand.h (hand-written struct typedefs, TYPES ONLY) through clang's AST
    -> (TU, {desc: typedef name}) or None when the header is absent.  A `hand` row of
    types.tsv whose ctype names one of these typedefs (optionally with [N] suffixes) gets
    its desc from the header, and the emitted C uses the typedef name."""
    h = soapaths.PORT / "data" / "d2c_hand.h"
    if not h.exists():
        return None
    r = subprocess.run(["clang", "-x", "c", "--target=powerpc-unknown-eabi", "-fsyntax-only",
                        "-std=gnu11", "-Xclang", "-ast-dump=json", str(h)],
                       capture_output=True, text=True)
    if r.returncode:
        raise SystemExit(f"{h}: clang failed:\n{r.stderr[:2000]}")
    tu = TU(json.loads(r.stdout))
    named = {}
    for n in tu.tdefs:
        try:
            t = tu.ct(n)
        except ValueError:
            continue
        if isinstance(t, tuple) and t[0] in ("struct", "union"):
            named.setdefault(fmt_desc(t), n)
    return tu, named


def hand_desc(hand, ctype):
    """desc string of a hand row's ctype (a d2c_hand.h typedef, optionally [N]...)."""
    m = re.match(r"^\s*(\w+)\s*((?:\[\d*\])*)\s*$", ctype or "")
    if not hand or not m or m.group(1) not in hand[0].tdefs:
        return None
    return fmt_desc(hand[0].ct(m.group(1) + m.group(2)))


def load_types(root, hand=None):
    """addr -> [(source, desc)] from port/data/types.tsv (hand rows first)."""
    out = {}
    if not TYPES_TSV.exists():
        return out
    rows = []
    for l in open(TYPES_TSV):
        if l.startswith(("#", "address\t")) or not l.strip():
            continue
        p = l.rstrip("\n").split("\t")
        if len(p) < 7:
            continue
        d = p[5]
        if p[6] == "hand":
            hd = hand_desc(hand, p[4])
            if hd is not None:
                if d and d != hd:
                    print(f"types.tsv: hand row {p[1]}: desc column differs from d2c_hand.h "
                          f"{p[4]}; using the header", file=sys.stderr)
                d = hd
        rows.append((int(p[0], 16), p[6], d))
    for a, src, d in rows:
        if src in ("hand", "src-decl") and d:
            out.setdefault(a, []).append((src, d))
    for a in out:
        out[a].sort(key=lambda x: x[0] != "hand")
    return out


# --------------------------------------------------------------------------- host SDK object sizes
# GX opaque objects.  The decomp's headers give them their GameCube size
# (GXTexObj = u32 dummy[8]); Aurora's host versions are larger (GXTexObj u32 dummy[16],
# GXTlutObj [10] vs [3]), so Aurora's GXInitTexObj would overrun a .bss label typed from the
# decomp header.  Every bss label a C declaration types as one of
# these gets a PC allocation of at least Aurora's sizeof (x N for an array).  The sizes
# come from Aurora's headers through clang (--aurora-include, which CMake passes, or
# $SOA_AURORA_INCLUDE); the table below is only the fallback, pinned at
# SOA_AURORA_COMMIT.  Not covered: an initialised (.data) GX object (data2c
# warns, its bytes would need a host conversion) and non-GX SDK structs.
AURORA_GX_TYPES = ("GXTexObj", "GXTlutObj", "GXLightObj", "GXFifoObj", "GXTexRegion",
                   "GXTlutRegion")
AURORA_GX_FALLBACK = {"GXTexObj": 64, "GXTlutObj": 40, "GXLightObj": 64, "GXFifoObj": 128,
                      "GXTexRegion": 16, "GXTlutRegion": 16}
_HOST_SIZES = {}


def host_sdk_sizes(aurora_include=None):
    """{GX type name: sizeof on the PC build} from Aurora's dolphin/gx.h (clang, x86_64,
    TARGET_PC); the pinned fallback table when the headers are not found."""
    if _HOST_SIZES:
        return _HOST_SIZES
    cands = [aurora_include, os.environ.get("SOA_AURORA_INCLUDE")]
    inc = next((c for c in cands if c and (pathlib.Path(c) / "dolphin" / "gx.h").exists()), None)
    if inc:
        src = "#include <dolphin/gx.h>\n" + "".join(
            f"char d2c_sz_{t}[sizeof({t})];\n" for t in AURORA_GX_TYPES)
        r = subprocess.run(["clang", "-x", "c", "--target=x86_64-linux-gnu", "-DTARGET_PC",
                            "-fsyntax-only", "-I", inc, "-", "-Xclang", "-ast-dump"],
                           input=src, capture_output=True, text=True)
        got = dict(re.findall(r"d2c_sz_(\w+) 'char\[(\d+)\]'", r.stdout))
        if r.returncode == 0 and len(got) == len(AURORA_GX_TYPES):
            _HOST_SIZES.update({k: int(v) for k, v in got.items()})
            return _HOST_SIZES
        print(f"data2c: probing GX sizes in {inc} failed; using the pinned table",
              file=sys.stderr)
    _HOST_SIZES.update(AURORA_GX_FALLBACK)
    return _HOST_SIZES


def load_gx_ctypes(root):
    """addr -> PC bytes a GX-object C declaration needs ({GXTexObj, GXTexObj[8], ...}), from
    the ctype column of port/data/types.tsv (src-decl and hand rows)."""
    out = {}
    if not TYPES_TSV.exists():
        return out
    for l in open(TYPES_TSV):
        if l.startswith(("#", "address\t")) or not l.strip():
            continue
        p = l.rstrip("\n").split("\t")
        if len(p) < 7 or p[6] not in ("hand", "src-decl"):
            continue
        m = re.match(r"^\s*(GX\w+)\s*((?:\[\d+\])*)\s*$", p[4])
        if not m or m.group(1) not in AURORA_GX_TYPES:
            continue
        n = 1
        for d in re.findall(r"\d+", m.group(2)):
            n *= int(d)
        out[int(p[0], 16)] = (m.group(1), n)
    return out


# --------------------------------------------------------------------------- src-decl types (clang AST)

BUILTIN = {
    "char": "char", "signed char": "s8", "unsigned char": "u8",
    "short": "s16", "short int": "s16", "signed short": "s16", "signed short int": "s16",
    "unsigned short": "u16", "unsigned short int": "u16",
    "int": "s32", "signed": "s32", "signed int": "s32", "long": "s32", "long int": "s32",
    "signed long": "s32", "signed long int": "s32", "unsigned": "u32", "unsigned int": "u32",
    "unsigned long": "u32", "unsigned long int": "u32",
    "long long": "s64", "signed long long": "s64", "long long int": "s64",
    "unsigned long long": "u64", "unsigned long long int": "u64",
    "float": "f32", "double": "f64", "long double": "f64", "_Bool": "u8",
}
CLANG_FLAGS = ["--target=powerpc-unknown-eabi", "-fsyntax-only", "-std=gnu89", "-w",
               "-ferror-limit=0", "-fms-extensions", "-fdeclspec", "-Iinclude",
               f"-Ibuild/{VERSION}/include", "-Isrc", f"-DVERSION_{VERSION}", "-DBUILD_VERSION=0",
               "-include", str(soapaths.PORT / "tools" / "d2c_scan_njptr.h"),   # NJPTR(T) -> d2c_njptr = `nptr`
               "-Xclang", "-ast-dump=json"]


class TU:
    """Records / typedefs / VarDecls of one clang JSON AST."""

    def __init__(self, ast):
        self.tags, self.anon, self.tdefs, self.ids, self.vars = {}, {}, {}, {}, []
        self.file, self.line = None, None
        for top in ast.get("inner", []):
            self._walk(top, 0)

    def _loc(self, d):
        if not isinstance(d, dict):
            return
        for k in ("spellingLoc", "expansionLoc"):
            if k in d:
                self._loc(d[k])
        if "file" in d:
            self.file = d["file"]
        if "line" in d:
            self.line = d["line"]

    def _walk(self, n, depth):
        kind = n.get("kind")
        loc = n.get("loc", {})
        self._loc(loc)
        here = (self.file, self.line, (loc.get("spellingLoc") or loc).get("col"))
        rng = n.get("range", {})
        self._loc(rng.get("begin", {}))
        self._loc(rng.get("end", {}))
        if kind == "RecordDecl":
            self.ids[n["id"]] = n
            if n.get("completeDefinition"):
                if n.get("name"):
                    self.tags[f"{n['tagUsed']} {n['name']}"] = n
                self.anon[here] = n
        elif kind == "TypedefDecl" and depth == 0:
            self.tdefs[n["name"]] = n
        elif kind == "VarDecl" and not n.get("isImplicit"):
            if depth == 0 or n.get("storageClass") == "extern":
                self.vars.append((n, self.file))
        for c in n.get("inner", []) or []:
            if isinstance(c, dict) and "kind" in c:
                self._walk(c, depth + 1)
            elif isinstance(c, dict):
                self._scan_types(c)

    def _scan_types(self, d):
        pass

    # ---- type strings -> desc
    def ct(self, s, depth=0):
        if depth > 40:
            raise ValueError("type recursion")
        s = re.sub(r"\b(const|volatile|restrict|__restrict|__attribute__\(\(\w+\)\))\b", " ", s)
        s = re.sub(r"\s+", " ", s).strip()
        if s == "d2c_njptr":                 # NJPTR(T) in the scan (port/tools/d2c_scan_njptr.h): a 4-byte disc slot
            return "nptr"
        if "(*" in s:
            i = s.index("(*")
            lvl, j = 0, i
            while j < len(s):
                if s[j] == "(":
                    lvl += 1
                elif s[j] == ")":
                    lvl -= 1
                    if lvl == 0:
                        break
                j += 1
            inner = s[i + 2:j]
            if "(" in inner:
                raise ValueError(f"nested declarator {s!r}")
            t = "ptr"
            for d in reversed(re.findall(r"\[(\d*)\]", inner)):
                t = ("arr", int(d) if d else None, t)
            return t
        m = re.match(r"^(.*?)\s*((?:\[\d*\])+)$", s)
        if m:
            t = self.ct(m.group(1), depth + 1)
            for d in reversed(re.findall(r"\[(\d*)\]", m.group(2))):
                t = ("arr", int(d) if d else None, t)
            return t
        if s.endswith("*"):
            return "ptr"
        if s in BUILTIN:
            return BUILTIN[s]
        m = re.match(r"^(struct|union) (?:[\w:]+::)?\((?:unnamed|anonymous)(?: struct| union)? at (.+):(\d+):(\d+)\)$", s)
        if m:
            n = self.anon.get((m.group(2), int(m.group(3)), int(m.group(4))))
            if n is None:
                raise ValueError(f"anonymous record not found {s!r}")
            return self.record(n, depth)
        m = re.match(r"^(struct|union) (\w+)$", s)
        if m:
            n = self.tags.get(s)
            if n is None:
                td = self.tdefs.get(m.group(2))
                if td is not None:
                    return self.ct(td["type"].get("desugaredQualType") or td["type"]["qualType"], depth + 1)
                raise ValueError(f"incomplete {s!r}")
            return self.record(n, depth)
        if s.startswith("enum "):
            return "s32"
        if s == "void":
            raise ValueError("void object")
        td = self.tdefs.get(s)
        if td is not None:
            ty = td["type"]
            q = ty.get("desugaredQualType") or ty["qualType"]
            # a typedef of an anonymous record prints as `struct Name`: use its decl id
            rid = _find_record_id(td)
            if rid and rid in self.ids and self.ids[rid].get("completeDefinition"):
                if not re.search(r"[\[*(]", q):
                    return self.record(self.ids[rid], depth)
            return self.ct(q, depth + 1)
        raise ValueError(f"unknown type {s!r}")

    def record(self, n, depth):
        fields = []
        for c in n.get("inner", []) or []:
            if c.get("kind") != "FieldDecl":
                continue
            if c.get("isBitfield"):
                raise ValueError("bitfield")
            q = c["type"].get("desugaredQualType") or c["type"]["qualType"]
            if re.sub(r"\bconst\b", "", c["type"]["qualType"]).strip() == "d2c_njptr":
                fields.append((c.get("name") or None, "nptr"))   # NJPTR slot (d2c_hand.h)
                continue
            m = re.fullmatch(r"(?:const )?d2c_njptr\[(\d+)\]", c["type"]["qualType"].strip())
            if m:       # an array of NJPTR slots (btlMldNamePtrs)
                fields.append((c.get("name") or None, ("arr", int(m.group(1)), "nptr")))
                continue
            fields.append((c.get("name") or None, self.ct(q, depth + 1)))
        if not fields:
            raise ValueError("empty record")
        return ("union" if n.get("tagUsed") == "union" else "struct", tuple(fields))


def _find_record_id(node):
    stack = [node]
    while stack:
        d = stack.pop()
        if isinstance(d, dict):
            dc = d.get("decl")
            if isinstance(dc, dict) and dc.get("kind") == "RecordDecl":
                return dc.get("id")
            if d.get("ownedTagDecl", {}).get("kind") == "RecordDecl":
                return d["ownedTagDecl"]["id"]
            stack += list(d.values())
        elif isinstance(d, list):
            stack += d
    return None


def _types_one(args):
    root, f, names = args
    try:
        r = subprocess.run(["clang"] + CLANG_FLAGS + [f"src/{f}"], cwd=root,
                           capture_output=True, text=True, timeout=300)
    except subprocess.TimeoutExpired:
        return f, [], "timeout"
    if not r.stdout.strip():
        return f, [], "no-ast"
    try:
        ast = json.loads(r.stdout)
    except json.JSONDecodeError:
        return f, [], "bad-json"
    tu = TU(ast)
    out = []
    for n, file in tu.vars:
        name = n.get("name")
        if name not in names:
            continue
        q = n["type"].get("qualType")
        dq = n["type"].get("desugaredQualType") or q
        try:
            t = tu.ct(dq)
            d = fmt_desc(t)
        except (ValueError, KeyError) as e:
            d = "!" + str(e)
        isdef = n.get("storageClass") != "extern" or "init" in n
        out.append((name, q, d, file or f, isdef))
    return f, out, "err" if r.returncode else "ok"


def extract_types(root, model, jobs=None):
    """label -> [(desc, ctype, file, isdef)] from every game/engine C file."""
    names = {}
    for s in model.syms:
        if s.sec not in (".text", ".init") and s.name not in model.dup:
            names[s.name] = s
    files = [n for n in model.st if n.startswith(("game/", "ninja/", "musyx/")) and n.endswith(".c")
             and (root / "src" / n).exists()]
    res = collections.defaultdict(list)
    stat = collections.Counter()
    with concurrent.futures.ThreadPoolExecutor(jobs or int(os.environ.get("SOA_JOBS", "4"))) as ex:
        for f, rows, st in ex.map(_types_one, [(root, f, names) for f in sorted(files)]):
            stat[st] += 1
            for name, q, d, file, isdef in rows:
                res[name].append((d, q, file, isdef))
    return res, stat, names


def rank_decls(cands):
    """Distinct descs, best first: definition, struct-bearing, pointer-bearing, sized."""
    by = collections.OrderedDict()
    for d, q, file, isdef in cands:
        e = by.setdefault(d, [d, q, set(), False, 0])
        e[2].add(file)
        e[3] |= isdef
        e[4] += 1

    def key(e):
        d = e[0]
        return (d.startswith("!"), not e[3], "{" not in d, "ptr" not in d,
                d.startswith("[]"), -e[4])
    return sorted(by.values(), key=key)


def write_types(root, model, res, names, path=TYPES_TSV):
    hand = []
    if path.exists():
        for l in open(path):
            p = l.rstrip("\n").split("\t")
            if len(p) >= 7 and p[6] == "hand":
                hd = hand_desc(model.hand, p[4])
                if hd is not None:
                    p[5] = hd        # informational copy of the d2c_hand.h layout
                hand.append(p)
    rows = []
    seen_hand = {int(p[0], 16) for p in hand}
    emit_labels = {L.name: L for L in model.labels if L.action == "emit"}
    cdef = {L.name for L in model.labels if L.action == "c"}
    for name, cands in res.items():
        s = names[name]
        if name in cdef:
            continue
        for d, q, files, isdef, n in rank_decls(cands):
            ok = not d.startswith("!")
            note = ("" if ok else d[1:]) + ("; " if not ok else "") + \
                   f"{'def' if isdef else 'extern'} in {len(files)} file(s): {sorted(files)[0]}"
            rows.append([f"0x{s.addr:08X}", name, s.sec, f"0x{s.size:X}", q,
                         d if ok else "", "src-decl", note.strip("; ")])
    # every emitted label without a src-decl row: the asm-directive layout (types, no values)
    have = {r[1] for r in rows}
    for L in model.labels:
        if L.action == "emit" and L.name not in have and L.type is not None and L.tsrc != "hand":
            rows.append([f"0x{L.addr:08X}", L.name, L.sec, f"0x{L.size:X}", "",
                         fmt_desc(L.type), L.tsrc, ""])
    rows += hand
    rows.sort(key=lambda r: (int(r[0], 16), r[6] != "hand", r[6] != "src-decl"))
    with open(path, "w") as f:
        f.write("# port/data/types.tsv -- C types of DOL data labels for port/tools/data2c.py. TYPES ONLY, never values.\n"
                "# source: hand (a human; kept on --write, wins) | src-decl (a declaration in src/ or include/, clang AST;\n"
                "#   several rows = conflicting declarations, best first) | asm-directive / sym-hint (informational:\n"
                "#   re-derived at emit time from dtk's asm).  desc grammar: s8 u8 char s16 u16 s32 u32 s64 u64 f32 f64\n"
                "#   ptr | [N]T array | {name:T,...} struct | U{name:T,...} union.  An empty desc = the declaration\n"
                "#   could not be converted (note says why).  To type a table by hand: add a row with source `hand`.\n")
        f.write("address\tlabel\tsection\tsize\tctype\tdesc\tsource\tnote\n")
        for r in rows:
            f.write("\t".join(r) + "\n")
    return rows


# --------------------------------------------------------------------------- ELF (for the oracle)

class Elf:
    def __init__(self, path):
        b = open(path, "rb").read()
        self.b = b
        c64 = b[4] == 2
        e = ">" if b[5] == 2 else "<"
        self.e = e
        if c64:
            shoff, = struct.unpack_from(e + "Q", b, 0x28)
            shentsize, shnum, shstrndx = struct.unpack_from(e + "HHH", b, 0x3A)
        else:
            shoff, = struct.unpack_from(e + "I", b, 0x20)
            shentsize, shnum, shstrndx = struct.unpack_from(e + "HHH", b, 0x2E)
        self.secs = []
        for i in range(shnum):
            o = shoff + i * shentsize
            if c64:
                name, typ, flags, addr, off, size, link, info, align, ent = struct.unpack_from(e + "IIQQQQIIQQ", b, o)
            else:
                name, typ, flags, addr, off, size, link, info, align, ent = struct.unpack_from(e + "IIIIIIIIII", b, o)
            self.secs.append(dict(name=name, type=typ, off=off, size=size, link=link, info=info, ent=ent))
        strt = self.secs[shstrndx]
        for s in self.secs:
            s["name"] = self._str(strt, s["name"])
        self.syms = []
        for s in self.secs:
            if s["type"] == 2:  # SYMTAB
                st = self.secs[s["link"]]
                for i in range(s["size"] // s["ent"]):
                    o = s["off"] + i * s["ent"]
                    if c64:
                        nm, info, other, shndx, val, size = struct.unpack_from(e + "IBBHQQ", b, o)
                    else:
                        nm, val, size, info, other, shndx = struct.unpack_from(e + "IIIBBH", b, o)
                    self.syms.append(dict(name=self._str(st, nm), value=val, size=size,
                                          type=info & 0xF, bind=info >> 4, shndx=shndx))
        self.relas = collections.defaultdict(list)   # target section index -> [(off, type, sym, addend)]
        for s in self.secs:
            if s["type"] == 4:  # RELA
                for i in range(s["size"] // s["ent"]):
                    o = s["off"] + i * s["ent"]
                    if c64:
                        off, info, add = struct.unpack_from(e + "QQq", b, o)
                        sym, typ = info >> 32, info & 0xFFFFFFFF
                    else:
                        off, info, add = struct.unpack_from(e + "IIi", b, o)
                        sym, typ = info >> 8, info & 0xFF
                    self.relas[s["info"]].append((off, typ, sym, add))

    def _str(self, sec, i):
        o = sec["off"] + i
        return self.b[o:self.b.index(b"\0", o)].decode()

    def data(self, shndx, off, n):
        s = self.secs[shndx]
        if s["type"] == 8:  # NOBITS
            return bytes(n)
        return self.b[s["off"] + off: s["off"] + off + n]


# --------------------------------------------------------------------------- the oracle

def _cc(args):
    cmd, cwd = args
    r = subprocess.run(cmd, cwd=cwd, capture_output=True, text=True)
    return cmd[-1], r.returncode, r.stderr


def compile_all(out, files, target, jobs=None):
    obj = out / "obj"
    obj.mkdir(exist_ok=True)
    if target == "gc":
        flags = ["clang", "--target=powerpc-unknown-eabi", "-m32", "-std=gnu11", "-O0",
                 "-fno-common", "-fno-builtin", "-c", "-w"]
    else:
        flags = ["clang", "--target=x86_64-linux-gnu", "-std=gnu11", "-O0", "-fno-common",
                 "-fno-builtin", "-c", "-Wall", "-Wno-unused", "-Werror=int-conversion",
                 "-Werror=incompatible-pointer-types"]
    jobsl = [(flags + ["-o", str(obj / (f[:-2] + ".o")), f], str(out)) for f in files]
    errs = {}
    with concurrent.futures.ThreadPoolExecutor(jobs or int(os.environ.get("SOA_JOBS", "4"))) as ex:
        for f, rc, err in ex.map(_cc, jobsl):
            if rc or err.strip():
                errs[f] = (rc, err)
    return errs


def oracle(model, out):
    """Compare each emitted label's GC object bytes with the DOL -> rows."""
    rows = []
    cn = {}
    for L in model.labels:
        if L.action == "emit":
            cn[L.cname] = L
    by_file = collections.defaultdict(list)
    for L in model.labels:
        if L.action == "emit":
            by_file[L.file].append(L)
    for fname, Ls in sorted(by_file.items()):
        op = out / "obj" / (fname[:-2] + ".o")
        if not op.exists():
            for L in Ls:
                rows.append((L, "differ", "object did not compile"))
            continue
        elf = Elf(op)
        sy = {s["name"]: s for s in elf.syms if s["bind"] == 1 and s["shndx"] not in (0, 0xFFF1, 0xFFF2)}
        for L in Ls:
            s = sy.get(L.cname)
            if s is None:
                rows.append((L, "differ", "symbol missing from object"))
                continue
            if s["size"] != L.size:
                rows.append((L, "differ", f"size 0x{s['size']:X} != 0x{L.size:X}"))
                continue
            got = bytearray(elf.data(s["shndx"], s["value"], L.size))
            want = bytearray(L.raw)
            why = []
            for off, typ, si, add in elf.relas.get(s["shndx"], []):
                if not (s["value"] <= off < s["value"] + L.size):
                    continue
                r = off - s["value"]
                ts = elf.syms[si]
                if ts["type"] == 3:  # SECTION symbol: find the defined symbol there
                    cand = [x for x in elf.syms if x["shndx"] == ts["shndx"] and x["type"] == 1
                            and x["value"] <= add < x["value"] + max(x["size"], 1)]
                    if not cand:
                        why.append(f"+0x{r:X}: unresolved section reloc")
                        continue
                    ts = cand[0]
                    add -= ts["value"]
                tname = ts["name"]
                T = cn.get(tname)
                taddr = T.addr if T is not None else (model.by_name[tname].addr if tname in model.by_name else None)
                if taddr is None:
                    why.append(f"+0x{r:X}: target {tname} not in symbols.txt")
                    continue
                if typ != 1:
                    why.append(f"+0x{r:X}: reloc type {typ}")
                dol = struct.unpack_from(">I", want, r)[0]
                if (taddr + add) & 0xFFFFFFFF != dol:
                    why.append(f"+0x{r:X}: -> {tname}+0x{add:X} = 0x{taddr + add:08X}, DOL 0x{dol:08X}")
                got[r:r + 4] = want[r:r + 4] = b"\0\0\0\0"
                L.relocs.pop(r, None) if False else None
            got_rel = {off - s["value"] for off, *_ in elf.relas.get(s["shndx"], [])
                       if s["value"] <= off < s["value"] + L.size}
            for r in L.relocs:
                # a dtk relocation to a code LABEL emitted as its literal word on purpose
                # (`reloc-literal`, Init.literal_targets) is not lost: the bytes compare below still proves the word.
                if r not in got_rel and L.relocs[r][0] not in Init.literal_targets:
                    why.append(f"+0x{r:X}: DOL relocation lost")
            if bytes(got) != bytes(want):
                i = next(i for i in range(L.size) if got[i] != want[i])
                why.append(f"bytes differ from +0x{i:X} (got {bytes(got[i:i+4]).hex()} want {bytes(want[i:i+4]).hex()})")
            rows.append((L, "differ" if why else "identical", "; ".join(why[:4])))
    return rows


def run_check(model, out, write, jobs=None):
    gc = out / "gc"
    files = model.emit(gc, "gc")
    errs = compile_all(gc, files, "gc", jobs)
    rows = oracle(model, gc)
    res = collections.Counter(r[1] for r in rows)
    skipped = collections.Counter(L.reason.split(",")[0] for L in model.labels if L.action == "skip")
    cdef = sum(1 for L in model.labels if L.action == "c")
    src = collections.Counter(L.tsrc for L in model.labels if L.action == "emit")
    byts = collections.Counter()
    for L, r, _ in rows:
        byts[r] += L.size
    print(f"gc compile: {len(files)} files, {len(errs)} with diagnostics")
    for f, (rc, e) in list(errs.items())[:5]:
        print(f"  {f}: rc={rc}\n{e[:600]}")
    print(f"labels: emitted {sum(res.values())} (identical {res['identical']} / {byts['identical']} B, "
          f"differ {res['differ']} / {byts['differ']} B); C-defined {cdef}; skipped {sum(skipped.values())}")
    print("  type sources: " + ", ".join(f"{k} {v}" for k, v in src.most_common()))
    print("  skipped: " + ", ".join(f"{k} {v}" for k, v in skipped.most_common()))
    pc = out / "pc"
    pfiles = model.emit(pc, "pc")
    perrs = compile_all(pc, pfiles, "pc", jobs)
    nerr = sum(1 for rc, e in perrs.values() if rc)
    nwarn = sum(e.count("warning:") for rc, e in perrs.values())
    print(f"pc compile (x86_64): {len(pfiles)} files, {nerr} failed, {nwarn} warnings")
    for f, (rc, e) in list(perrs.items())[:5]:
        print(f"  {f}: rc={rc}\n{e[:600]}")
    if write:
        with open(CHECK_TSV, "w") as f:
            f.write("# port/tools/data2c.py check: every DOL data label, GC-layout oracle (clang powerpc-eabi) vs main.dol.\n"
                    "# result: identical | differ | skipped | C (defined by the C the PC build compiles).  No values.\n")
            f.write("address\tlabel\tsection\tsize\tunit\tresult\ttype_source\tdetail\n")
            done = {id(L): (r, d) for L, r, d in rows}
            for L in sorted(model.labels, key=lambda x: x.addr):
                if id(L) in done:
                    r, d = done[id(L)]
                elif L.action == "c":
                    r, d = "C", ""
                else:
                    r, d = "skipped", L.reason
                f.write(f"0x{L.addr:08X}\t{L.name}\t{L.sec}\t0x{L.size:X}\t{L.unit}\t{r}\t{L.tsrc or ''}\t{d}\n")
    return rows, errs, perrs


# --------------------------------------------------------------------------- 64-bit hazards

FIX = {"mixed-struct-untyped", "untyped-bss", "raw-pointer-value", "interior-pointer",
       "code-byte-offset", "packed", "c-view-pointer", "c-view-width", "c-view-overrun",
       "bss-decl-overrun", "span-room"}


def severity(cls):
    return "fix" if FIX & set(cls) else "review"


def typefix(model, write):
    """src-decl declarations that do not fit the DOL label."""
    rows = []
    for L in sorted(model.labels, key=lambda x: x.addr):
        if L.action != "emit" or not L.note or "src-decl" not in L.note:
            continue
        if "rejected" not in L.note and "resized" not in L.note:
            continue
        cands = model.types.get(L.addr, [])
        why = L.note
        k = ("pointer-in-non-pointer-slot" if "relocation at" in why else
             "non-finite-float" if "non-finite" in why else
             "resized-array" if "resized" in why and "rejected" not in why else "size-mismatch")
        rows.append((L, k, " | ".join(d for _, d in cands)[:200], why[:300]))
    if write:
        with open(TYPEFIX_TSV, "w") as f:
            f.write("# port/tools/data2c.py: C declarations (src/, include/) that do NOT fit the DOL label they name.\n"
                    "# kind: pointer-in-non-pointer-slot (C declares an int/byte type where the DOL holds a relocation:\n"
                    "# wrong on 64-bit) | size-mismatch (declared object smaller/larger than symbols.txt: C reads past it\n"
                    "# or symbols.txt size is wrong) | resized-array | non-finite-float.  data2c fell back to the asm type.\n")
            f.write("address\tlabel\tsection\tsize\tkind\tdeclared_desc\tdetail\tchosen_type\n")
            for L, k, d, why in rows:
                f.write(f"0x{L.addr:08X}\t{L.name}\t{L.sec}\t0x{L.size:X}\t{k}\t{d}\t{why}\t{fmt_desc(L.type)[:120]}\n")
    c = collections.Counter(r[1] for r in rows)
    print(f"typefix: {len(rows)} labels; " + ", ".join(f"{k} {v}" for k, v in c.most_common()))
    return rows


def leaves(t, ptr, base=0, name="", out=None):
    """[(offset, size, cls, pad)] scalar leaves of t in the layout with pointer size `ptr`;
    cls p(ointer)/f(loat)/i(nt); pad = a byte leaf under a field named pad*/unk* (the C
    never reads it as a value)."""
    if out is None:
        out = []
    if isinstance(t, str):
        sz = layout(t, ptr)[0]
        cls = "p" if t == "ptr" else "f" if t in ("f32", "f64") else "i"
        out.append((base, sz, cls, sz == 1 and re.match(r"(pad|unk|_)", name or "") is not None))
        return out
    if t[0] == "arr":
        es = layout(t[2], ptr)[0]
        n = t[1] or 0
        if n > 4096:
            n = 4096
        for k in range(n):
            leaves(t[2], ptr, base + k * es, name, out)
        return out
    for (fn, f), fo in zip(t[1], field_offsets(t, ptr)):
        leaves(f, ptr, base + fo, fn or name, out)
    return out


def c_view(decl, chosen, gc_size):
    """How a C declaration `decl` of a label reads the data2c-emitted type `chosen` on PC.
    -> None (compatible) | 'pointer' (a C non-pointer over an emitted pointer or the
    reverse: 4 of 8 bytes / a truncated address; or a pad/unk byte run of the C struct
    covers an emitted pointer and a real field follows it -- the struct was laid out with
    4-byte pointers, so every later field sits at its GC offset) | 'width' (a C scalar of
    another width or offset: little-endian reads other bytes than the GC did) | 'overrun'
    (the C object is larger than the label: it reads the NEXT label, and labels are not
    adjacent on PC).  A byte view inside a non-pointer scalar is a copy view: accepted."""
    if layout(decl, 4)[0] > gc_size:
        return "overrun"
    em = {}
    at = {}                                      # PC byte -> (leaf start, size, cls)
    for o, sz, c, _ in leaves(chosen, 8):
        em[o] = (sz, c)
        for b in range(o, o + sz):
            at[b] = (o, sz, c)
    worst = None
    pad_over_ptr = False
    for o, sz, c, pad in leaves(decl, 8):
        e = em.get(o)
        inside = at.get(o)
        if pad:
            if inside and inside[2] == "p":
                pad_over_ptr = True
            continue
        if pad_over_ptr:
            return "pointer"
        if e is None:
            if inside is None:
                continue                         # past the emitted PC object: harmless here
            if inside[2] == "p":
                return "pointer"
            if sz == 1:
                continue                         # a byte view inside a scalar: a copy view
            worst = worst or "width"
            continue
        es, ec = e
        if (c == "p") != (ec == "p"):
            return "pointer"
        if es != sz and not (sz == 1 and ec != "p"):
            worst = worst or "width"
    return worst


def pc_c_files(model):
    """(display name, Path) of every game/ + engine/ C unit the port compiles: all configure.py units under
    game/ and ninja/, not musyx/ (AxioDL musyx replaces it), with
    port/override/<path> in place of src/<path>."""
    out = []
    for f in sorted(model.st):
        if not f.startswith(("game/", "ninja/")) or not f.endswith(".c"):
            continue
        if not (model.root / "src" / f).exists():
            continue
        ov = soapaths.PORT / "override" / f
        out.append(("port/override/" + f, ov) if ov.exists() else ("src/" + f, model.root / "src" / f))
    return out


def strip_comments(txt):
    """Blank out /* */ and // comments, keeping line numbers."""
    return re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group(0)), txt, flags=re.S)


def decl_site(model, name, files):
    """First `file:line` of a declaration of `name` in the PC C or include/."""
    rx = re.compile(r"^\s*(?:extern\s|static\s|const\s|[A-Za-z_]).*\b" + re.escape(name) + r"\b\s*(?:\[[^]]*\]\s*)*(?:=|;|,)")
    cands = [(d, p) for d, p in files] + [("include/" + str(h.relative_to(model.root / "include")), h)
                                          for h in sorted((model.root / "include").rglob("*.h"))]
    for d, p in cands:
        try:
            txt = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        except OSError:
            continue
        if name not in txt:
            continue
        for i, line in enumerate(txt.split("\n"), 1):
            if name in line and rx.search(line) and "(" not in line.split(name)[0].split("=")[0][-2:]:
                return f"{d}:{i}"
    return ""


def hazards(model, write):
    emitted = {L.name: L for L in model.labels if L.action == "emit"}
    names = set(emitted)
    tok = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
    files = pc_c_files(model)
    lines_by_label = collections.defaultdict(list)
    for disp, p in files:
        try:
            txt = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        except OSError:
            continue
        for i, line in enumerate(txt.split("\n"), 1):
            for t in set(tok.findall(line)) & names:
                lines_by_label[t].append((disp, i, line.strip()))
    # byte offsets: (u8*)&x + .. | x[i*4] | (int)x / (int)&x (not a member access);
    # `x + N)` only when C declares x as bytes (typed pointer arithmetic scales on PC)
    def offs_rx(n, bytes_decl):
        alts = [r"\(\s*(?:const\s+)?(?:u8|s8|char|unsigned char)\s*\*\s*\)\s*&?\s*" + n + r"\b\s*\+",
                r"\(\s*(?:u32|s32|int|long|unsigned)\s*\)\s*&?\s*" + n + r"\b(?!\s*(?:\.|->|\[))",
                r"\b" + n + r"\s*\[\s*[^]]*\*\s*(?:4|8|0x[0-9A-Fa-f]+)\s*\]"]
        if bytes_decl:
            alts.append(r"\b" + n + r"\s*\+\s*(?:0x[0-9A-Fa-f]+|\d+)\s*\)")
        return re.compile("|".join(alts))
    # who reaches a label at all: code (dtk text asm) or another label's relocation
    reached = set(model.text_refs)
    for X in model.labels:
        for tn, _ in X.relocs.values():
            if tn != X.name:
                reached.add(tn)
    rows = []
    srcfix = []
    triage = load_haz_triage()
    for L in sorted(emitted.values(), key=lambda x: x.addr):
        t = L.type
        cls = []
        if t is None:
            continue
        decls = []
        for src, d in model.types.get(L.addr, []):
            if src != "src-decl":
                continue
            try:
                dt = parse_desc(d)
            except ValueError:
                continue
            if not isinstance(dt, str) and dt[0] == "arr" and dt[1] is None:
                dt = fit_size(dt, L.size)[0]     # `T x[]`: the C reads the whole label
                if dt[1] is None:
                    dt = ("arr", max(1, L.size // max(1, layout(dt[2], 4)[0])), dt[2])
            decls.append(dt)
        uses = lines_by_label.get(L.name, [])
        sp = L.span
        if sp is not None and sp["head"] is L:
            cls.append("span")
            if span_room(model, sp):
                cls.append("span-room")
        if L.sec in BSS_SECS:
            if L.tsrc == "asm-directive":
                # untyped bss: only a hazard if the PC C uses it
                if uses:
                    if not decls:
                        cls.append("untyped-bss")
                    elif any(layout(d, 4)[0] > L.size for d in decls) and sp is None:
                        cls.append("bss-decl-overrun")
                    else:
                        cls.append("bss-prefix-decl")
            elif has_ptr(t):
                cls.append("typed-bss-with-pointers")
        else:
            p = has_ptr(t)
            if p:
                inner = t
                while not isinstance(inner, str) and inner[0] == "arr":
                    inner = inner[2]
                if L.tsrc in ("asm-directive", "sym-hint"):
                    if L.name not in reached and not uses:
                        cls.append("unreferenced")      # dead data: no code, no data, no C reads it
                    else:
                        cls.append("ptr-array" if inner == "ptr" else "mixed-struct-untyped")
                else:
                    cls.append("typed-with-pointers")
            if "raw-ptr" in L.notes:
                cls.append("raw-pointer-value")
            if "interior-ptr" in L.notes:
                cls.append("interior-pointer")
            if L.packed:
                cls.append("packed")
            # the C's own view of the label vs what data2c emits (PC layout)
            if uses:
                views = {c_view(d, t, L.size) for d in decls} - {None}
                if sp is not None:
                    views.discard("overrun")        # the span object holds the whole view
                for v in ("pointer", "overrun", "width"):
                    if v in views:
                        cls.append("c-view-" + v)
        bytes_decl = any(not isinstance(d, str) and d[0] == "arr" and d[2] in ("u8", "s8", "char")
                         for d in decls)
        rx = offs_rx(re.escape(L.name), bytes_decl)
        byoff = [u for u in uses if rx.search(u[2])]
        if cls and byoff:
            cls.append("code-byte-offset")
        if not cls:
            continue
        sev = severity(cls)
        tr = triage.get(L.name)
        if sev == "fix" and tr is not None and tr[0] == ",".join(cls) and tr[1] == "ok":
            sev = "triaged"
        rows.append((L, cls, layout(t, 4)[0], layout(t, 8)[0], uses, byoff, sev))
        if sev == "fix":
            site = decl_site(model, L.name, files) if uses else ""
            need = []
            if "c-view-pointer" in cls:
                need.append(f"declare with pointer slots where the DOL has relocations (data2c emits {fmt_desc(t)[:90]})")
            if "c-view-overrun" in cls:
                need.append("C object larger than the label: it reads the next label (not adjacent on PC): declare the real extent or split the access")
            if "c-view-width" in cls:
                need.append("C reads scalars of another width/offset than the emitted type: give the table a real struct type")
            if "span-room" in cls:
                need.append("span view pads over pointer-bearing labels: "
                            + ", ".join(f"{Y.name} needs 0x{nd:X} B on PC, gets 0x{rm:X}"
                                        for Y, _, rm, nd in span_room(model, L.span)[:4])
                            + " -- embed the real member types in the view struct")
            if "bss-decl-overrun" in cls:
                need.append("bss declared larger than its label: fix symbols.txt size or the declaration")
            if "code-byte-offset" in cls:
                need.append("hand byte offsets / int casts on a pointer-bearing label: use typed members / uptr: "
                            + ", ".join(f"{u[0]}:{u[1]}" for u in byoff[:4]))
            if "untyped-bss" in cls:
                need.append("used by C with no convertible declaration: declare it with a real type")
            if "mixed-struct-untyped" in cls or "ptr-array" in cls:
                need.append("no C type for this pointer-bearing table: a hand row in port/data/types.tsv "
                            "(port/data/d2c_hand.h) or a C declaration")
            if "raw-pointer-value" in cls:
                need.append("a pointer slot holds a non-relocated nonzero word: the C type is wrong there or it is an ID")
            if "interior-pointer" in cls:
                need.append("&label+off into a pointer-bearing label: the offset is GC-only")
            if "packed" in cls:
                need.append("natural layout differs from the DOL: needs a real type")
            srcfix.append((L, cls, site, len(uses), "; ".join(need)))
    if write:
        with open(HAZ_TSV, "w") as f:
            f.write("# port/tools/data2c.py hazards: emitted labels whose layout changes on a 64-bit host (or whose C use\n"
                    "# assumes the GC layout).  class: ptr-array (void*[]: safe iff C indexes it typed) | mixed-struct-untyped\n"
                    "# (pointers + non-pointers, generated struct: NEEDS A REAL TYPE) | typed-with-pointers (src/hand type;\n"
                    "# layout follows the type) | raw-pointer-value (a pointer slot holds a non-relocated nonzero word) |\n"
                    "# interior-pointer (&label+off into a pointer-bearing label: offset is GC-only) | packed | untyped-bss\n"
                    "# (C uses it, no convertible declaration) | span (one object for a C view over several labels,\n"
                    "# port/notes/data2c_spans.tsv) | span-room (a covered label needs more PC room than the view gives) | unreferenced (untyped pointer-bearing, but nothing -- code,\n"
                    "# another label, the C -- reaches it: dead data) | bss-prefix-decl (C declares a prefix; PC allocation covers\n"
                    "# every declaration) | bss-decl-overrun | c-view-pointer/width/overrun (a C declaration reads the emitted\n"
                    "# PC layout wrongly: pointer vs int slot, other scalar widths, past the label) | code-byte-offset (the\n"
                    "# PORT's C -- musyx/ excluded, overrides included, comments stripped -- computes offsets by hand).\n")
            f.write("# severity: fix = needs a real type / a code change before the 64-bit port can trust it;\n"
                    "#   review = layout changes but follows a type the C also uses (safe unless the C does raw offsets);\n"
                    "#   triaged = a `fix` read by hand and found harmless (port/notes/data2c_hazards_triage.tsv, same classes).\n")
            f.write("address\tlabel\tsection\tsize_gc\tsize_pc\ttype_source\ttype\tseverity\tclass\tsrc_uses\tbyte_offset_uses\n")
            for L, cls, g, p, uses, byoff, sev in rows:
                bo = " | ".join(f"{u[0]}:{u[1]}" for u in byoff[:4])
                f.write(f"0x{L.addr:08X}\t{L.name}\t{L.sec}\t0x{g:X}\t0x{p:X}\t{L.tsrc}\t"
                        f"{fmt_desc(L.type)[:200]}\t{sev}\t{','.join(cls)}\t{len(uses)}\t{bo}\n")
        with open(SRCFIX_TSV, "w") as f:
            f.write("# port/tools/data2c.py hazards --write: the `fix` hazards as work items.  owner: port = a hand\n"
                    "# type in port/data (types.tsv + d2c_hand.h) closes it; src = needs a src/ or include/ change\n"
                    "# (matching must stay byte-identical).  decl = first declaration site\n"
                    "# in the PORT's C or include/ (blank: no C uses it -- reached through other data).\n")
            f.write("address\tlabel\towner\tclass\tdecl\tc_uses\tneeded\n")
            for L, cls, site, nu, need in srcfix:
                own = "src" if (set(cls) & {"c-view-pointer", "c-view-overrun", "c-view-width", "code-byte-offset",
                                            "untyped-bss", "bss-decl-overrun", "span-room"}) else "port"
                f.write(f"0x{L.addr:08X}\t{L.name}\t{own}\t{','.join(cls)}\t{site}\t{nu}\t{need}\n")
    c = collections.Counter()
    for r in rows:
        for k in r[1]:
            c[k] += 1
    sv = collections.Counter(r[6] for r in rows)
    print(f"hazards: {len(rows)} labels ({sv['fix']} fix, {sv['triaged']} triaged, {sv['review']} review); " + ", ".join(f"{k} {v}" for k, v in c.most_common()))
    return rows


def span_room(model, sp):
    """[(label, pc_off, room, need)] covered labels whose OWN C declarations need more PC
    bytes than the span gives them (the view pads over a pointer-bearing label: its later
    fields are at GC offsets -- a src/ type fix, the port cannot place both)."""
    al = sorted((X for X in sp["labels"] if X.span is sp), key=lambda x: x.addr)
    end = layout(span_type(sp, "pc"), 8)[0]
    out = []
    for i, X in enumerate(al):
        if X is sp["head"]:
            continue
        off = span_off(sp, X, "pc")
        for src, d in model.types.get(X.addr, []):
            if src not in ("hand", "src-decl"):
                continue
            t = _view_type(d, X.size)
            if t is None:
                continue
            # a nested view may itself cover the next labels: room up to the first alias
            # past its own GC extent
            gend = X.addr + layout(t, 4)[0]
            nxt = next((span_off(sp, Y, "pc") for Y in al[i + 1:] if Y.addr >= gend), end)
            need = layout(t, 8)[0]
            if need > nxt - off:
                out.append((X, off, nxt - off, need))
                break
    return out


def spans_report(model, write):
    """port/notes/data2c_spans.tsv: every span (one object, aliases at member offsets)
    and every blocked span candidate.  Types and offsets only, no values."""
    rows = []
    for sp in model.spans:
        H = sp["head"]
        for X in sp["labels"]:
            st = "alias" if X.span is sp else f"covered({X.action}:{X.reason.split(',')[0]})"
            g = X.addr - H.addr
            mem = (map_path(sp["type"], g) if g < sp["S"] else f".tail+0x{g - sp['S']:X}") or "(start)"
            pc = span_off(sp, X, "pc") if X.span is sp else ""
            short = {Y.name: (room, need) for Y, _, room, need in span_room(model, sp)}
            if X.name in short:
                st += f",ROOM-SHORT(pc room 0x{short[X.name][0]:X} < own decl 0x{short[X.name][1]:X})"
            if X in pc_span(sp)["misaligned"]:
                st += ",MISALIGNED(pc_off not 16-aligned under a real view member: x86-64 clang assumes 16-aligned arrays >= 16 B -- give it an aligned slot or keep its C declarations non-array)"
            rows.append((H, sp["cname"], X.name, st, f"0x{g:X}", "" if pc == "" else f"0x{pc:X}",
                         f"0x{X.size:X}", mem, f"0x{sp['E']:X}", f"0x{layout(span_type(sp, 'pc'), 8)[0]:X}",
                         sp["desc"][:160]))
    for H, d, why in model.span_blocked:
        rows.append((H, "BLOCKED", H.name, why, "", "", f"0x{H.size:X}", "", "", "", d[:160]))
    if write:
        with open(SPANS_TSV, "w") as f:
            f.write("# port/tools/data2c.py check --write: SPANS -- a C declaration larger than its label that covers the\n"
                    "# following labels is emitted as ONE object (span, d2c_span_<ADDR>) of the declared type; each covered\n"
                    "# label is an assembler alias (.set) at its member's offset (gc_off on GC, pc_off on PC).  C code keeps\n"
                    "# using the label names.  BLOCKED rows: the candidate and why it stays separate objects.  No values.\n")
            f.write("head_addr\tspan\tlabel\tstatus\tgc_off\tpc_off\tlabel_size\tmember\tspan_gc_size\tspan_pc_size\tview_type\n")
            for r in rows:
                f.write(f"0x{r[0].addr:08X}\t" + "\t".join(r[1:]) + "\n")
    nmis = sum(len(pc_span(sp)["misaligned"]) for sp in model.spans)
    print(f"spans: {len(model.spans)} emitted ({sum(1 for sp in model.spans for X in sp['labels'] if X.span is sp)} "
          f"labels aliased), {len(model.span_blocked)} blocked, {nmis} aliases left misaligned on PC")
    return rows


# --------------------------------------------------------------------------- CLI

def njscan(model):
    """DOL data labels shaped like Ninja structures the engine reads through
    NJPTR slots -- NJS_OBJECT (0x34/0x38 stride: evalflags < 0x10000, relocations only at
    +4/+0x2C/+0x30), NJS_CNK_MODEL (0x18: relocations only at +0/+4) and NJS_TEXLIST (a
    relocation to an array of 0xC NJS_TEXNAME records followed by their count).  Each
    needs a `hand` row whose d2c_hand.h type spells those slots `d2c_njptr`; a native
    `ptr` there is 8 bytes on the PC and the engine reads 0 / the high half.  Returns the
    number of shapes whose type still has no nptr at a slot.  NOT proven: shapes the
    heuristic misses (an object with no relocation, a model whose lists are both NULL,
    texlists whose entries are not all relocated) -- and a hit is a candidate."""
    def w(L, o):
        return struct.unpack_from(">I", L.raw, o)[0] if o + 4 <= len(L.raw) else None
    byname = {L.name: L for L in model.labels}
    bad = 0

    def report(kind, L, slots):
        nonlocal bad
        t = L.type
        offs = {}

        def walk(u, o):
            if isinstance(u, str):
                offs[o] = u
            elif u[0] == "arr":
                es = layout(u[2], 4)[0]
                for k in range(min(u[1] or 0, 4096)):
                    walk(u[2], o + k * es)
            else:
                for (_, f), fo in zip(u[1], field_offsets(u, 4)):
                    walk(f, o + fo)
        if t is not None:
            walk(t, 0)
        ok = all(offs.get(o) == "nptr" for o in slots)
        bad += not ok
        print(f"{'ok ' if ok else 'BAD'} {kind:4} {L.name:14} 0x{L.addr:08X} size 0x{len(L.raw):X} "
              f"{L.action:5} {L.tsrc}:{fmt_desc(t)[:50] if t else ''}")
    for L in sorted(model.labels, key=lambda x: x.addr):
        if not L.raw or not L.relocs:
            continue
        n = len(L.raw)
        for stride in (0x34, 0x38):
            if n % stride and n != 0x38:
                continue
            good, slots = True, []
            for b in range(0, n - 0x33, stride):
                ev = w(L, b)
                if ev is None or ev >= 0x10000 or any((b + o) in L.relocs for o in range(8, 0x2C, 4)):
                    good = False
                    break
                for o in (4, 0x2C, 0x30):
                    if (b + o) in L.relocs:
                        slots.append(b + o)
                    elif w(L, b + o) != 0:
                        good = False
            if good and slots:
                report("OBJ", L, slots)
                break
        if n % 0x18 == 0 and n <= 0x18 * 64:
            good, slots = True, []
            for b in range(0, n, 0x18):
                for o in (0, 4):
                    if (b + o) in L.relocs:
                        slots.append(b + o)
                    elif w(L, b + o) != 0:
                        good = False
                if any((b + o) in L.relocs for o in range(8, 0x18, 4)):
                    good = False
            if good and slots:
                report("MDL", L, slots)
        for b in range(0, n - 7, 4):
            if b in L.relocs and (b + 4) not in L.relocs:
                cnt = w(L, b + 4)
                tg, a = L.relocs[b]
                T = byname.get(tg)
                if T is None or not T.raw or not T.relocs or not cnt or cnt > 0x400 or a:
                    continue
                if len(T.raw) >= cnt * 0xC and all(i * 0xC in T.relocs and i * 0xC + 4 not in T.relocs
                                                   for i in range(cnt)):
                    report("TEXL", L, [b])
                    report("TEXN", T, [i * 0xC for i in range(cnt)])
    print(f"njscan: {bad} Ninja-shaped DOL label(s) without d2c_njptr slots")
    return bad


PADSCAN_TSV = soapaths.REPORTS / "data2c_padscan.tsv"
PADSCAN_TRIAGE_TSV = soapaths.PORT / "notes" / "data2c_padscan_triage.tsv"


def _width_map(t, size):
    """(width, bytepaths): width[b] = the byte width of the scalar leaf of `t` (GC layout) that covers
    byte b (0 = padding / outside any leaf; a union keeps its WIDEST member), and
    paths = [(off, len, path)] for every 1-byte leaf or run of them (for the report)."""
    width = bytearray(size)
    paths = []

    def put(off, n, w):
        if off >= size:
            return
        n = min(n, size - off)
        if w == 1 and not any(width[off:off + n]):
            width[off:off + n] = b"\1" * n
        elif w > 1:
            for k in range(off, off + n, 1):
                if width[k] < w:
                    width[k] = w

    def walk(u, off, path):
        if off >= size:
            return
        if isinstance(u, str):
            sz = layout(u, 4)[0]
            put(off, sz, sz)
            if sz == 1:
                paths.append((off, 1, path))
        elif u[0] == "arr":
            es = layout(u[2], 4)[0]
            n = u[1] or 0
            if isinstance(u[2], str) and es:
                put(off, es * n, es) if es > 1 else None
                if es == 1:
                    put(off, n, 1)
                    paths.append((off, n, path))
                elif es > 1 and u[2] != "ptr":
                    pass
            else:
                for k in range(n):
                    walk(u[2], off + k * es, f"{path}[{k}]" if n <= 8 else f"{path}[]")
        else:
            for i, ((fn, f), fo) in enumerate(zip(u[1], field_offsets(u, 4))):
                walk(f, off + fo, f"{path}.{fn or f'f{i}'}")
    walk(t, 0, "")
    return width, paths


_BYTE_KIND = {"w": "4byte", "h": "2byte", "f": "float", "d": "double", "p": "reloc", "r": "jtbl",
              "b": "byte", "s": "string", "z": "skip"}


def _looks_floaty(v):
    """A 32-bit word that decodes to a finite float of ordinary magnitude (0.00001 .. 1e7), nonzero."""
    if v == 0:
        return False
    f = struct.unpack(">f", struct.pack(">I", v))[0]
    return f == f and 1e-5 <= abs(f) <= 1e7


_LOAD_W = {"lbz": 1, "lbzu": 1, "lhz": 2, "lhzu": 2, "lha": 2, "lhau": 2, "lwz": 4, "lwzu": 4,
           "lfs": 4, "lfsu": 4, "lfd": 8, "lfdu": 8}
_NO_DEST = re.compile(r"^(st|cmp|b|mt|psq_st|dcb|icbi|sync|isync|tw|nop|\.)")


def scan_code_reads(model):
    """label -> {(offset, width, 'f'|'i'): [function names]} for every load the GC text does from a data label.

    A linear pass over dtk's text asm: `lis rA, sym@ha` + `addi rB, rA, sym@l` (or a load straight off
    `sym@l(rA)` / `sym@sda21(r0|r2|r13)`) binds a register to the label, `addi`/`mr` carry the binding, any
    other write to the register (or a `bl` for r0/r3-r12, a new function for all) drops it, and a load
    `lwz/lhz/lbz/lfs/lfd rD, imm(rA)` through a bound register is a read of label+offset.  Indexed loads
    (`lwzx`), paired-single loads, bases reloaded in another block under a different name and loops that
    advance the pointer are NOT seen: a floor, never the full set of readers."""
    ins = re.compile(r"^/\* [0-9A-F]{8} [0-9A-F]{8}  (?:[0-9A-F]{2} ){4}\*/\t(\S+)\s+(.*?)\s*$")
    mem = re.compile(r"^(-?0x[0-9a-fA-F]+|-?\d+|[A-Za-z_][\w.$@]*(?:\+0x[0-9a-fA-F]+)?@(?:l|sda21|sda2))\((r\d+)\)$")
    names = {L.name for L in model.labels}
    out = collections.defaultdict(lambda: collections.defaultdict(list))
    for unit, path in load_units(model.root, model.build):
        fn, reg = None, {}
        try:
            lines = open(path, encoding="utf-8", errors="replace").read().split("\n")
        except OSError:
            continue
        for line in lines:
            if line.startswith(".fn "):
                fn, reg = line.split()[1].rstrip(","), {}
                continue
            m = ins.match(line)
            if not m or fn is None:
                continue
            op, rest = m.group(1), m.group(2).split("#")[0]
            a = [x.strip() for x in rest.split(",")]
            if op == "bl" or op == "bctrl" or op == "blrl":
                for r in ["r0"] + [f"r{i}" for i in range(3, 13)]:
                    reg.pop(r, None)
                continue
            if op == "lis" and len(a) == 2 and a[1].endswith("@ha"):
                sym = a[1][:-3]
                if sym in names:
                    reg[a[0]] = (sym, 0, "ha")
                else:
                    reg.pop(a[0], None)
                continue
            if op == "addi" and len(a) == 3:
                b = reg.get(a[1])
                if a[2].endswith("@l") and b and b[2] == "ha" and a[2][:-2] == b[0]:
                    reg[a[0]] = (b[0], 0, "full")
                elif b and b[2] == "full" and re.fullmatch(r"-?(0x[0-9a-fA-F]+|\d+)", a[2]):
                    reg[a[0]] = (b[0], b[1] + int(a[2], 0), "full")
                else:
                    reg.pop(a[0], None)
                continue
            if op == "mr" and len(a) == 2:
                if a[1] in reg:
                    reg[a[0]] = reg[a[1]]
                else:
                    reg.pop(a[0], None)
                continue
            if op in _LOAD_W and len(a) == 2:
                w = _LOAD_W[op]
                mm = mem.match(a[1])
                if mm:
                    d, base = mm.group(1), mm.group(2)
                    sym = off = None
                    if d.endswith("@l"):
                        b = reg.get(base)
                        if b and b[2] == "ha" and d[:-2] == b[0]:
                            sym, off = b[0], 0
                        elif "+0x" in d[:-2]:
                            sym, off = d[:-2].split("+0x")[0], int(d[:-2].split("+0x")[1], 16)
                    elif d.endswith(("@sda21", "@sda2")):
                        dd = d.rsplit("@", 1)[0]
                        sym, off = (dd.split("+0x")[0], int(dd.split("+0x")[1], 16)) if "+0x" in dd else (dd, 0)
                    elif base in reg and reg[base][2] == "full":
                        sym, off = reg[base][0], reg[base][1] + int(d, 0)
                    if sym in names:
                        k = (off, w, "f" if op.startswith("lf") else "i")
                        if len(out[sym][k]) < 3 and fn not in out[sym][k]:
                            out[sym][k].append(fn)
                    if op.endswith("u") and mm.group(1).endswith("@l"):
                        pass
                # a load overwrites its destination (and the base for the update forms)
                if a[0] in reg:
                    reg.pop(a[0], None)
                if op.endswith("u") and mm:
                    b = reg.get(mm.group(2))
                    reg.pop(mm.group(2), None)
                    if mm.group(1).endswith("@l") and b and b[2] == "ha":
                        reg[mm.group(2)] = (b[0], 0, "full")
                continue
            if a and not _NO_DEST.match(op) and re.fullmatch(r"r\d+", a[0]):
                reg.pop(a[0], None)
    return out


def _leaf_walk(t, base=0, path="", out=None):
    """[(offset, size, class f/i/p, member path)] scalar leaves of t (GC layout; arrays capped at 4096 elements)."""
    if out is None:
        out = []
    if isinstance(t, str):
        sz = layout(t, 4)[0]
        out.append((base, sz, "p" if t == "ptr" else "f" if t in ("f32", "f64") else "i", path))
    elif t[0] == "arr":
        es = layout(t[2], 4)[0]
        for k in range(min(t[1] or 0, 4096)):
            _leaf_walk(t[2], base + k * es, path + ("[]" if k == 0 else ""), out)
    else:
        for i, ((fn, f), fo) in enumerate(zip(t[1], field_offsets(t, 4))):
            _leaf_walk(f, base + fo, f"{path}.{fn or f'f{i}'}", out)
    return out


def _texty(v):
    """A 32-bit word that spells ASCII: four printable bytes, or >= 3 printable then NULs."""
    b = v.to_bytes(4, "big")
    k = len(b.rstrip(b"\0"))
    return k >= 3 and all(32 <= c < 127 for c in b[:k])


def padscan(model, write):
    """byte-typed declarations over multi-byte DOL data, in everything data2c EMITS.

    The PC build emits a label from its declared type: a `u8 pad00[0x60]` over `.float` words is
    emitted as raw u8 -- the GC's big-endian bytes -- and a little-endian host reads every float as
    denormal garbage (B011).  `check` cannot see it: the GC bytes are identical either way.
    For every emitted label (and every span, whose covered labels share one declared view) this walks the
    FINAL type data2c emits (L.type: src-decl / hand / merged / byte-view / text) and compares, byte for
    byte, the width of the scalar leaf that covers it with dtk's asm element directives and the DOL value:
      narrow       declared leaf narrower than the DOL element (u8/s8/char/s16 over a .float, .double, .4byte
                   or relocation); the bytes stay big-endian on the PC.
      wide-over-byte  declared leaf wider than the DOL element (u32 over .byte / .string): inverse, weak.
    Evidence grades (column `grade`): certain = .float/.double/relocation (dtk only emits those on proof:
    a relocation or a typed symbol); likely = a nonzero .4byte whose value is a plausible float or a
    0x8xxxxxxx address; weak = any other nonzero .2byte/.4byte (dtk guesses these from alignment, so
    `u8 flags[4]` over `.4byte 0x01000200` is NOT a bug).  All-zero elements are never reported (zero is
    byte-order blind).  `reads` lists the PC C files that name the label (hazards' token scan; blank =
    none) and `code_refs` the instruction regions that reference it in the GC text; `triage` comes from
    the hand file port/notes/data2c_padscan_triage.tsv (label[+0xOFF], or a rule `*grade/type_source`, -> read|fixed|unread|ok|n/a|lead|unreviewed; blank = nobody looked).

    `data_refs` lists the labels whose DATA relocations point at the flagged label (a sprite list's `uv`/`cells`
    slots, a table of pointers): such a label is read through that pointer by code that never names it, so the
    `reads` / `code_refs` columns can be empty or point at a neighbour and the label is still read.
    A row triaged `unread` that has data_refs is printed as a WARNING and written with triage `unread?` -- re-triage it.

    DOES NOT PROVE: that a flagged range is READ (the reads column is a token match: a view through a
    pointer, an offset into another label or a data-driven access is invisible -- triage by hand, data_refs only
    covers relocations in DOL data, not an address computed in code); that an
    unflagged label is right (a wide declared type over bytes the C reads as another width, an
    undeclared access, and u8 over `.4byte` that dtk guessed WRONG in the other direction are not seen);
    anything about bss (all zero), `c`-owned data (compiled from C), skipped labels, or the 64-bit
    pointer layout (that is `hazards`).  A hit is a candidate."""
    emitted = [L for L in model.labels if L.action == "emit" and L.sec not in BSS_SECS]
    files = pc_c_files(model)
    tok = re.compile(r"[A-Za-z_][A-Za-z0-9_]*")
    names = {L.name for L in emitted}
    used = collections.defaultdict(set)
    for disp, p in files:
        try:
            txt = strip_comments(p.read_text(encoding="utf-8", errors="replace"))
        except OSError:
            continue
        for t in set(tok.findall(txt)) & names:
            used[t].add(disp)
    triage = {}
    if PADSCAN_TRIAGE_TSV.exists():
        for ln in open(PADSCAN_TRIAGE_TSV):
            if ln.startswith("#") or not ln.strip() or ln.startswith("label\t"):
                continue
            p = ln.rstrip("\n").split("\t")
            if len(p) >= 3:
                triage[p[0]] = (p[1], p[2])
    # units of work: (anchor label, type, raw, items[(off, kind, size, tgt, add)], covered labels)
    work, seen = [], set()
    for L in emitted:
        if L.span is not None:
            sp = L.span
            if id(sp) in seen:
                continue
            seen.add(id(sp))
            items = []
            for X in sp["labels"]:
                if X.action != "emit":
                    continue
                for it in X.obj["items"]:
                    items.append((X.addr - sp["head"].addr + it[0],) + tuple(it[1:]))
            work.append((sp["head"], span_type(sp, "gc"), sp["raw"], items, [X for X in sp["labels"] if X.action == "emit"], sp["head"].addr))
        else:
            work.append((L, L.type, L.raw, L.obj["items"], [L], L.addr))
    cread = scan_code_reads(model)
    dref = collections.defaultdict(set)     # target label name -> labels whose data relocations point at it
    for DL in model.labels:
        for it in (getattr(DL, "obj", None) or {}).get("items", ()):
            if it[1] == "p" and it[3] != DL.name:
                dref[it[3]].add(DL.name)
    rows, nlab, skipped_text = [], 0, 0
    for A, T, raw, items, cov, base in work:
        nlab += len(cov)
        if T is None or not raw:
            continue
        width, paths = _width_map(T, len(raw))
        hits = []          # (off, size, dol kind, class, value word or None)
        for off, kind, sz, tgt, add in items:
            if kind in ("z", "r") or off + sz > len(raw):
                continue
            w = width[off:off + sz]
            if kind in ("w", "h", "f", "d", "p"):
                if not any(raw[off:off + sz]) and kind != "p":
                    continue          # zero is byte-order blind
                if min(w) < sz and max(w) > 0:
                    # `byte` = a 1-byte leaf under part of the element, `narrow` = only a 2-byte leaf
                    hits.append((off, sz, kind, "byte-over-wide" if min(w) == 1 else "half-over-word", ""))
            elif kind in ("b", "s"):
                if any(raw[off:off + sz]) and all(x > 1 for x in w):
                    hits.append((off, sz, kind, "wide-over-byte", ""))
        # C VIEWS: another declaration of the same bytes (a src-decl row of a second TU, or a covered label's
        # own type under a span) that reads a leaf WIDER than the type data2c emits there
        views = []
        for X in cov:
            sh = X.addr - base
            cands = [X.type] if X.span is not None and X.tsrc in ("src-decl", "hand", "src-merge") else []
            for src, d in model.types.get(X.addr, []):
                if src != "src-decl":
                    continue
                try:
                    vt = fit_size(parse_desc(d), X.size)[0]
                except ValueError:
                    continue
                if layout(vt, 4)[0] == X.size:
                    cands.append(vt)
            for vt in cands:
                if vt is not None and vt != T:
                    views.append((vt, sh))
        vseen = set()
        for vt, sh in views:
            for lo, lsz, lcls, lpath in _leaf_walk(vt, sh):
                if lsz < 2 or lo + lsz > len(raw) or not any(raw[lo:lo + lsz]):
                    continue
                if min(width[lo:lo + lsz]) < lsz and max(width[lo:lo + lsz]) > 0 and (lo, lsz) not in vseen:
                    vseen.add((lo, lsz))
                    hits.append((lo, lsz, "v" + lcls, "view-narrow", re.sub(r"\[\]", "", lpath)))
        # CODE READS: FLOAT loads (lfs/lfd) the GC text does from this label (scan_code_reads) over an emitted leaf narrower than the load
        for X in cov:
            for (co, cw, cc), cfns in cread.get(X.name, {}).items():
                uo = X.addr - base + co
                if cc != "f":
                    continue      # integer loads: struct copies by word (lwz/stw) read every u8/s16 table wider: noise
                if uo < 0 or uo + cw > len(raw) or co + cw > X.size or not any(raw[uo:uo + cw]):
                    continue
                if min(width[uo:uo + cw]) < cw:
                    hits.append((uo, cw, "c" + cc, "code-read-wider", ",".join(cfns[:2])))
        # one range per declared field: adjacent hits (zero words between them do not break a range)
        def fieldof(o):
            return next((p for po, ln, p in paths if po <= o < po + ln), "")
        def owner(o):
            return next((x.addr for x in cov if x.addr - base <= o < x.addr - base + x.size), 0)
        merged = []
        for h in sorted(hits):
            fld = re.sub(r"\[\d*\]", "[]", fieldof(h[0]))
            if merged:
                m0 = merged[-1]
                gap = raw[m0[0] + m0[1]:h[0]]
                if (m0[2] == h[2] and m0[6] == h[4] and owner(m0[0]) == owner(h[0]) and m0[3] == h[3] and m0[5] == fld and h[0] >= m0[0] + m0[1] and not any(gap)
                        and len(gap) < 4096):
                    merged[-1] = (m0[0], h[0] + h[1] - m0[0], h[2], h[3], m0[4] + 1, fld, m0[6])
                    continue
            merged.append((h[0], h[1], h[2], h[3], 1, fld, h[4]))
        for off, n, kind, cls, cnt, fld, vpath in merged:
            sz1 = {"w": 4, "h": 2, "f": 4, "d": 8, "p": 4, "b": 1, "s": 1, "vf": 4, "vi": 4, "vp": 4, "cf": 4, "ci": 4}[kind]
            nz = [o for o in range(off, off + n, sz1 if kind != "s" else 1) if any(raw[o:o + sz1])]
            vals = []
            for o in nz[:3]:
                if kind == "f":
                    vals.append(repr(struct.unpack_from(">f", raw, o)[0]))
                elif kind == "d":
                    vals.append(repr(struct.unpack_from(">d", raw, o)[0]))
                elif kind == "p":
                    it = next((i for i in items if i[0] == o and i[1] == "p"), None)
                    vals.append(f"&{it[3]}" + (f"+{it[4]:#x}" if it and it[4] else "") if it else "?")
                elif kind in ("w", "h"):
                    vals.append("0x" + raw[o:o + sz1].hex())
                else:
                    vals.append(raw[o:o + 4].hex())
            floaty_n = 0
            if kind[0] in "vc":
                nz = [o for o in range(off, off + n, 1) if any(raw[o:o + 1])]
                if kind in ("vf", "cf"):
                    vals = [repr(struct.unpack_from(">d" if n == 8 else ">f", raw, off)[0])]
                else:
                    vals = ["0x" + raw[off:off + min(n, 4)].hex()]
                grade = {"vf": "certain", "vi": "likely", "cf": "certain", "ci": "weak"}[kind]
            elif cls == "wide-over-byte":
                grade = "weak"
            elif kind in ("f", "d", "p"):
                grade = "certain"
            else:
                ws = [struct.unpack_from(">I", raw, o)[0] for o in nz] if kind == "w" else []
                nt = sum(1 for v in ws if _texty(v))
                good = sum(1 for v in ws if _looks_floaty(v) or 0x80003000 <= v < 0x80400000)
                if ws and nt * 2 >= len(ws) and cls == "byte-over-wide":
                    skipped_text += 1           # ASCII in a byte array: genuine byte data
                    continue
                grade = "likely" if ws and good * 2 >= len(ws) else "weak"
                floaty_n = sum(1 for v in ws if _looks_floaty(v) and not _texty(v))
            cnt = max(1, len(nz)) if kind[0] not in "vc" else max(1, n // 4)
            # owning label
            X = next((x for x in cov if x.addr - base <= off < x.addr - base + x.size), cov[0])
            xo = off - (X.addr - base)
            dp = next((p for o, ln, p in paths if o <= off < o + ln), "")
            decl = ""
            for src, d in model.types.get(X.addr, [])[:1]:
                decl = src
            rows.append(dict(addr=X.addr + xo, label=X.name, unit=X.unit, off=xo, n=n, cls=cls, kind=kind,
                             dp=(fld or dp).lstrip("."), dol=(f"view {vpath}" if kind[0] == "v" else f"code {vpath}" if kind[0] == "c" else _BYTE_KIND[kind]) + (f"x{cnt}" if cnt > 1 else ""),
                             grade=grade, floaty=floaty_n, vals=" ".join(vals), tsrc=X.tsrc or "", sec=X.sec,
                             span="span" if X.span is not None else "",
                             reads=",".join(sorted(used.get(X.name, ()))[:3]) + (f",+{len(used[X.name]) - 3}" if len(used.get(X.name, ())) > 3 else ""),
                             coderefs=",".join(f"{k}{v}" for k, v in sorted(model.text_refs.get(X.name, {}).items()))
                             if X.name not in model.dup else "dup", size=X.size,
                             datarefs=",".join(sorted(dref.get(X.name, ()))[:3]) + (f",+{len(dref[X.name]) - 3}" if len(dref.get(X.name, ())) > 3 else "")))
    # one row per (label, declared field, class, DOL kind, grade): repeated records of a table fold into it
    agg = {}
    for r in rows:
        k = (r["label"], r["dp"], r["cls"], r["dol"].split("x")[0], r["grade"])
        a = agg.get(k)
        if a is None:
            r["occ"], r["lo"], r["hi"] = 1, r["off"], r["off"] + r["n"]
            agg[k] = r
        else:
            a["occ"] += 1
            a["hi"] = max(a["hi"], r["off"] + r["n"])
            a["floaty"] += r["floaty"]
    rows = sorted(agg.values(), key=lambda r: r["addr"])
    for r in rows:
        v = (triage.get(f"{r['label']}+0x{r['off']:X}") or triage.get(r["label"])
             or triage.get(f"*{r['grade']}/{r['tsrc']}") or triage.get(f"*{r['grade']}"))
        r["triage"] = f"{v[0]}" if v else ""
        r["note"] = v[1] if v else ""
        if r["triage"] == "unread" and r["datarefs"]:
            r["triage"] = "unread?"      # a pointer in DOL data reaches the label: the C reads it through that pointer
            print(f"padscan: WARNING {r['label']}+0x{r['off']:X} is triaged `unread` but data relocations in "
                  f"{r['datarefs']} point at it -- re-triage")
    gr = collections.Counter((r["cls"], r["grade"]) for r in rows)
    nl = len({r["label"] for r in rows})
    tri = collections.Counter(r["triage"] or "untriaged" for r in rows)
    print(f"padscan: {nlab} emitted initialised labels scanned, {len(rows)} ranges in {nl} labels "
          f"({skipped_text} ASCII-in-bytes ranges dropped); "
          + ", ".join(f"{k[0]}/{k[1]} {v}" for k, v in sorted(gr.items()))
          + "; triage: " + ", ".join(f"{k} {v}" for k, v in sorted(tri.items())))
    if write:
        with open(PADSCAN_TSV, "w") as f:
            f.write("# port/tools/data2c.py padscan --write: an emitted label whose declared type has NARROWER leaves than dtk's\n"
                    "# element directives / the DOL value (u8 pad over .float: left big-endian on the PC, B011/B012), or\n"
                    "# the inverse (wide-over-byte).  grade: certain (.float/.double/reloc) | likely (nonzero .4byte that\n"
                    "# reads as a float or 0x8xxxxxxx address) | weak (other .2byte/.4byte: dtk guesses those).  reads = PC C\n"
                    "# files naming the label (token match).  triage: hand file data2c_padscan_triage.tsv.  Does NOT prove a\n"
                    "# range is read, nor that an unflagged label is right -- see padscan()'s docstring.\n")
            f.write("address\tlabel\tsection\tunit\trange\tdeclared\tdol\tclass\tgrade\ttype_source\tfloaty_words\tsamples\treads\tcode_refs\tdata_refs\ttriage\tnote\n")
            for r in rows:
                f.write(f"0x{r['addr']:08X}\t{r['label']}\t{r['sec']}\t{r['unit']}\t+0x{r['lo']:X}..+0x{r['hi']:X}{'' if r['occ'] == 1 else f' x{r['occ']}'}\t"
                        f"{r['dp'] or '?'}\t{r['dol']}\t{r['cls']}\t{r['grade']}\t{r['tsrc']}{'/span' if r['span'] else ''}\t"
                        f"{r['floaty']}\t{r['vals']}\t{r['reads']}\t{r['coderefs']}\t{r['datarefs']}\t{r['triage']}\t{r['note']}\n")
    return rows


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0],
                                 formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cmd", choices=("emit", "check", "types", "hazards", "list", "njscan", "padscan"))
    ap.add_argument("--dol", default=str(ROOT / "orig" / VERSION / "sys" / "main.dol"))
    ap.add_argument("--out", default=str(DEFAULT_OUT))
    ap.add_argument("--target", choices=("pc", "gc"), default="pc")
    ap.add_argument("--root", default=str(ROOT), help="repo root (inputs are read from here)")
    ap.add_argument("--build", default=None, help="dtk build dir (default <root>/build/GEAE8P)")
    ap.add_argument("--regions", default="ABD?", help="regions whose data is emitted unreferenced")
    ap.add_argument("--write", action="store_true", help="write the committed tsv (types/check/hazards)")
    ap.add_argument("-j", "--jobs", type=int, default=None)
    ap.add_argument("--aurora-include", default=None,
                    help="Aurora's include dir: GX object sizes on the PC (default $SOA_AURORA_INCLUDE, then a pinned table)")
    ap.add_argument("--external-defs", default=None,
                    help="file of symbol names (one per line, '#' comments) that an external "
                         "library linked into the PC build already defines (e.g. AxioDL musyx: "
                         "`nm --defined-only -j libmusyx.a`); those labels are not emitted")
    a = ap.parse_args()
    root = pathlib.Path(a.root).resolve()
    build = pathlib.Path(a.build) if a.build else root / "build" / VERSION
    if not (build / "config.json").exists():
        raise SystemExit(f"{build}/config.json missing: run the dtk split (ninja) first")
    m = Model(root, build, a.dol, a.regions, a.aurora_include)
    if a.external_defs:
        ext = {ln.split("#")[0].strip() for ln in open(a.external_defs)} - {""}
        for L in m.labels:
            if L.action == "emit" and (L.name in ext or L.cname in ext):
                L.action, L.reason = "skip", "external-lib"
    m.resolve_types()
    out = pathlib.Path(a.out)
    if a.cmd == "emit":
        files = m.emit(out, a.target)
        n = sum(1 for L in m.labels if L.action == "emit")
        print(f"data2c: {n} labels in {len(files)} files -> {out}")
    elif a.cmd == "check":
        run_check(m, out, a.write, a.jobs)
        hazards(m, a.write)
        typefix(m, a.write)
        spans_report(m, a.write)
    elif a.cmd == "hazards":
        m.emit(out / "pc", "pc")
        hazards(m, a.write)
    elif a.cmd == "padscan":
        m.emit(out / "pc", "pc")
        padscan(m, a.write)
    elif a.cmd == "types":
        res, stat, names = extract_types(root, m, a.jobs)
        print("clang: " + ", ".join(f"{k} {v}" for k, v in stat.items()))
        nl = len(res)
        ok = sum(1 for v in res.values() if any(not d.startswith("!") for d, *_ in v))
        conf = sum(1 for v in res.values() if len({d for d, *_ in v}) > 1)
        print(f"src-decl: {nl} data labels declared in C, {ok} convertible, {conf} with conflicting declarations")
        if a.write:
            rows = write_types(root, m, res, names)
            print(f"wrote {TYPES_TSV} ({len(rows)} rows)")
    elif a.cmd == "njscan":
        sys.exit(1 if njscan(m) else 0)
    elif a.cmd == "list":
        c = collections.Counter((L.action, L.reason.split(",")[0]) for L in m.labels)
        for k, v in sorted(c.items()):
            print(f"{k[0]:6} {k[1]:40} {v}")


if __name__ == "__main__":
    main()
