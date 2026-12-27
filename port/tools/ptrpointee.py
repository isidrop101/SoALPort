#!/usr/bin/env python3
"""ptrpointee.py -- pointer tables whose TARGET records are typed as plain u32 words.

data2c types a DOL label it has no C declaration for from dtk's asm directives (`.4byte 0x........` -> `[N]u32`, source
`asm-directive`).  When C reads such a record through a pointer table (`SbSeDef* sbSeDefByIdTbl[270]`, an `SbSeDef` with
s8/s16 fields), the host holds each word as a host-endian u32, so every byte field and s16 in it is read word-REVERSED.
data2c's `check` cannot see it: the GC bytes are right.

    python3 port/tools/ptrpointee.py [--types port/data/types.tsv] [-v]

For every initialised (.data/.rodata) types.tsv `src-decl` row whose ctype is a pointer
table to a struct (`T *[N]`, `const T *const[N]`), resolve T in include/ + src/ (a
`typedef struct ... {...} T;`), and when T has a sub-word leaf (s8/u8/char/s16/u16) list
every table target whose chosen row is NOT `hand`/`src-decl` of a struct (i.e. typed by the
asm directives as u32 words).  Exit 1 when any is listed.  Fix: a `hand` row per target with
the struct's desc (see the `SbSeDef` rows in types.tsv).

Limits: a listed target may be read as words elsewhere.  Not seen: targets reached through an array of structs embedded in
another type or a pointer in a struct field, a table with no src-decl row, and a sub-word leaf inside a nested struct.
"""
import argparse, glob, os, re, sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
SUB = re.compile(r'\b(s8|u8|char|s16|u16|signed char|unsigned char|short|unsigned short)\b')


def load_types(path):
    rows = {}
    for l in open(path):
        if l.startswith(("#", "address\t")) or not l.strip():
            continue
        p = l.rstrip("\n").split("\t")
        if len(p) >= 7:
            rows.setdefault(p[1], []).append(p)
    return rows


def struct_body(name):
    pat = re.compile(r'typedef\s+struct\s*\w*\s*\{(.*?)\}\s*' + re.escape(name) + r'\s*;', re.S)
    for pat_dir in ("include", "src"):
        for f in glob.glob(os.path.join(ROOT, pat_dir, "**", "*.[ch]"), recursive=True):
            try:
                t = open(f, errors="replace").read()
            except OSError:
                continue
            if name not in t:
                continue
            m = pat.search(t)
            if m:
                return m.group(1), soapaths.rel(f)
    return None, None


def asm_tables(label):
    """.4byte targets of an `.obj label` block in dtk's asm dumps."""
    for f in glob.glob(os.path.join(ROOT, "build", "GEAE8P", "asm", "**", "*.s"), recursive=True):
        t = open(f, errors="replace").read()
        m = re.search(r'\.obj %s, \w+\n(.*?)\.endobj' % re.escape(label), t, re.S)
        if m:
            return re.findall(r'\.4byte (\w+)', m.group(1))
    return None


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--types", default=os.path.join(soapaths.PORT, "data", "types.tsv"))
    ap.add_argument("-v", action="store_true")
    a = ap.parse_args()
    rows = load_types(a.types)
    bad = 0
    for label, rs in sorted(rows.items(), key=lambda kv: kv[1][0][0]):
        r = next((x for x in rs if x[6] == "src-decl"), None)
        if not r or r[2] not in (".data", ".rodata"):
            continue
        m = re.match(r'(?:const\s+)?(\w+)\s*\*\s*(?:const\s*)?\[', r[4])
        if not m or m.group(1) in ("void", "char", "s8", "u8", "s16", "u16", "s32", "u32", "f32"):
            continue
        body, where = struct_body(m.group(1))
        if body is None:
            if a.v:
                print(f"{label}: struct {m.group(1)} not found (skipped)")
            continue
        if not SUB.search(body):
            if a.v:
                print(f"{label}: {m.group(1)} has no sub-word leaf")
            continue
        targets = asm_tables(label)
        if targets is None:
            print(f"{label}: no asm table found (run ninja for the dtk dumps)", file=sys.stderr)
            continue
        flagged = []
        for t in sorted(set(targets)):
            tr = rows.get(t)
            if not tr:
                continue
            chosen = next((x for x in tr if x[6] in ("hand", "src-decl")), None)
            if chosen is None:
                flagged.append((t, tr[0][5] or tr[0][4]))
        if flagged:
            bad += 1
            print(f"{label} ({m.group(1)} in {where}, sub-word fields): {len(flagged)} target(s) typed by asm directives:")
            for t, d in flagged[:6]:
                print(f"    {t}  {d}")
            if len(flagged) > 6:
                print(f"    ... {len(flagged) - 6} more")
        elif a.v:
            print(f"{label}: ok ({len(set(targets))} targets typed)")
    print("ptrpointee:", "FLAGGED %d table(s)" % bad if bad else "clean")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
