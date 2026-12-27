#!/usr/bin/env python3
"""cmdlayout: the battle effect / FP command records -- payload layouts and record views.

A battle command (.STD record archive, kind 3 = btlEffCmdTbl, kind 5 = btlCmdTbl) is a
BtlRec {s16 id; s16 kind; s32; s32 size; u32 data} whose payload is big-endian on the
disc.  The PC loader (port/sdk/loader_btl.c, BTL_LOAD_RECS) must swap every payload
field by its width, and nothing on the disc says which words are s16 pairs.  This tool
recovers the widths from the CODE that reads each command:

  opcode --(btlEffCmdTbl / btlCmdTbl, from the split asm)--> spawner S (handler B)
  S: `Sub* sub = NJP(Sub, c->sub)`, `t = tasSetTask(.., F)`, `r = t->rec`, `r->M = sub`
     (or a copy of the payload into the record: memcpy / struct assignment)
  F: `R2* rec = task->rec`; R2's member at M's GC offset is the payload pointer P2*
  evidence = every member ACCESS on a P*-typed expression (S's own Sub, P2 in F's TU,
     and one level of calls that pass rec / rec->sub on), each leaf's GC offset + width;
     for a copied payload, accesses on R2 inside the copy's range.
Words no code reads are classified from the disc instances (--disc): a word whose
high half is ever a large non-0xFFFF value is 32-bit (float or flags); a word whose
high and low halves are both small and non-zero is a pair of s16; all-zero words do
not matter.  Code evidence wins over the data guess; a conflict (one reader says 4,
another 2 at the same offset) is reported and resolved to the CODE reading the
narrower field, with the disc guess as the tie breaker.

It reports PAYLOAD drift: a payload (or payload copy) member read through a native
pointer type (8 bytes on the PC where the disc holds 4).
It also reports RECORD drift: the spawner's view R and the task's view R2 of the task
record must put `sub`/`obj` at the same HOST offset, and the task view's host sizeof
must fit the spawner's allocation (memAllocClear(&t->rec, SIZE): a GC literal, or
sizeof(T) taken at T's HOST size), and so must the task's view of a
second record the spawner allocates into the first (memAllocClear(&r->w4C, SIZE)).

Limits:
  - views are compared at `sub`/`obj` and in size only; viewcheck.py --peers/--canon compares the rest.
  - a drift on a command that no archive carries is harmless (SOA_BTL_LOG lists the commands of each loaded archive).
  - a task that allocates its own work, or never reads its record, is not checked properly.
  - accesses through raw byte offsets ((u8*)sub + 0x10) or a memcpy of sub-ranges are invisible; a payload that a helper
    stores somewhere else than in t->rec gets only S's own evidence.
  - evidence is per TYPE NAME within a TU: a `Cmd` shared by two tasks merges both readers.
  - the data guess cannot tell a byte pair from an s16 (it says s16), nor an s32 whose high half is always 0 from an
    s16 pair (it says 32-bit; an s16 there reads as 0 on the PC).
  - a second record reached through a `void* w` member, or a pointee that is an unnamed struct or `void`, is not followed.
    The layout is then the disc guess alone; a WARNING line at the end lists every such command that a disc archive uses.

The analysis compiles force-include cmdlayout_njptr.h, which writes a slot's pointee into its type text, so a member
NJPTR(T) is followed like a `T *` and a payload read NJP(T, w->p)->m counts as evidence.

usage:
  cmdlayout.py [--disc DIR] [--op 3:0x2A] [-v]        report
  cmdlayout.py --disc DIR --write port/sdk/btlcmd_layout.inc   emit the loader table
"""
import argparse
import collections
import concurrent.futures as cf
import glob
import json
import os
import pathlib
import re
import struct
import subprocess
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(soapaths.PORT / "tools"))
import portsrc  # noqa: E402

ASM = ROOT / "build" / "GEAE8P" / "asm"
# readers of EVERY command's payload header (file, function, payload view type)
COMMON = [("src/game/sound/snd_voice.c", "btlTriggerFits", "SndSub"),
          ("src/game/battle/btl_record.c", "btlCollectActionKeys", "BtlTrig"),
          ("src/game/battle/btl_record.c", "btlFindRecord", "BtlTrig"),
          ("src/game/battle/btl_record.c", "btlRecCountMatching", "BtlTrig")]
SPAWN = {"tasSetTask", "btlTaskSpawn", "btlFpTaskSpawn"}
SCALAR = {"s8": 1, "u8": 1, "char": 1, "signed char": 1, "unsigned char": 1, "s16": 2, "u16": 2,
          "short": 2, "unsigned short": 2, "s32": 4, "u32": 4, "int": 4, "unsigned int": 4, "long": 4,
          "unsigned long": 4, "f32": 4, "float": 4, "uptr": 4, "BOOL": 4}
LINE = re.compile(r"^\s*(\d+)(?::\d+-\d+)? \|( +)(.*\S)\s*$")
SIZE = re.compile(r"\[sizeof=(\d+)")


# ---------------------------------------------------------------- tables (asm)
def cmd_tables():
    """[(kind, id, name, spawner)] from btlEffCmdTbl / btlCmdTbl (0x2C records)."""
    out = []
    for f in sorted(ASM.glob("*.s")):
        src = f.read_text(errors="replace")
        for tname in ("btlEffCmdTbl", "btlCmdTbl"):
            m = re.search(r"\.obj %s, global\n(.*?)\.endobj" % tname, src, re.S)
            if not m:
                continue
            by = []
            for ln in m.group(1).splitlines():
                ln = ln.strip()
                if ln.startswith(".2byte"):
                    by += list(int(ln.split()[1], 16).to_bytes(2, "big"))
                elif ln.startswith(".byte"):
                    by += [int(x, 16) for x in ln.split(None, 1)[1].split(",")]
                elif ln.startswith(".4byte"):
                    v = ln.split()[1]
                    by += list(int(v, 16).to_bytes(4, "big")) if v.startswith("0x") else [v, None, None, None]
            for i in range(0, len(by) - 0x2B, 0x2C):
                r = by[i:i + 0x2C]
                lo, hi = (r[0] << 8) | r[1], (r[2] << 8) | r[3]
                nm = bytes(x for x in r[4:0x24] if isinstance(x, int)).split(b"\0")[0].decode("latin1")
                b = r[0x28]
                out.append((hi, lo, nm, b if isinstance(b, str) else None))
    return out


# ---------------------------------------------------------------- clang
def cflags():
    # cmdlayout_njptr.h: slots keep their pointee in the type text (slot_key)
    return portsrc.game_cflags(ROOT) + ["-include", str(soapaths.PORT / "tools" / "cmdlayout_njptr.h")]


def layouts(path):
    """GC (i386) record layouts: key -> {"size", "members": [(off, type, name)], "leaves": [(off, w, type)]}"""
    cmd = ["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete", "-target",
           "i386-linux-gnu", "-malign-double"] + cflags() + [str(path)]
    out = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT).stdout
    recs, cur, stack = {}, None, []
    for ln in out.splitlines():
        if ln.startswith("*** Dumping AST Record Layout"):
            cur = None
            continue
        m = LINE.match(ln)
        if m:
            off, ind, body = int(m.group(1)), len(m.group(2)), m.group(3)
            if ind == 1:
                key = reckey(body)
                cur = None if key in recs else {"size": None, "members": [], "leaves": []}
                if cur is not None:
                    recs[key] = cur
                continue
            if cur is None:
                continue
            toks = body.rsplit(None, 1)
            if len(toks) != 2:
                continue
            typ, name = toks
            if ind == 3:
                cur["members"].append((off, typ, name))
            w, n = scalar_width(typ)
            if w and not (w == 1 and n > 1):  # byte arrays are pads: no evidence
                for k in range(n):
                    cur["leaves"].append((off + k * w, w, typ))
            continue
        m = SIZE.search(ln)
        if m and cur is not None and cur["size"] is None:
            cur["size"] = int(m.group(1))
    return recs


def reckey(body):
    m = re.search(r"\(unnamed(?: struct| union)? at ([^)]*)\)", body)
    if m:
        return "@" + m.group(1)
    return body.split()[-1]


def scalar_width(typ):
    """(width, count) for a scalar or a scalar array type, (0, 0) otherwise; pointers are 4."""
    t = typ.replace("const ", "").replace("volatile ", "").strip()
    m = re.match(r"^(.*?)\s*\[(\d+)\]$", t)
    n = 1
    if m:
        t, n = m.group(1).strip(), int(m.group(2))
    if t.startswith("typeof ((unsigned int)"):
        return 4, n  # a 32-bit slot NJPTR(T) (cmdlayout_njptr.h)
    if t.endswith("*") or "(*)" in t:
        return 4, n
    if t.startswith("enum "):
        return 4, n
    return (SCALAR[t], n) if t in SCALAR else (0, 0)


def ast(path):
    cmd = ["clang", "-fsyntax-only", "-w", "-Xclang", "-ast-dump=json", "-target", "i386-linux-gnu",
           "-malign-double"] + cflags() + [str(path)]
    r = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT)
    try:
        return json.loads(r.stdout)
    except Exception:
        return None


def strip(n):
    while n and n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr"):
        n = n["inner"][0]
    return n


def qt(n):
    t = n.get("type", {})
    return t.get("desugaredQualType") or t.get("qualType", "")


def ptr_key(q):
    """record key of a `T *` type string (desugared), else None"""
    q = q.strip()
    if not q.endswith("*") or q.endswith("**"):
        return None
    base = q[:-1].strip()
    m = re.search(r"\(unnamed(?: struct| union)? at ([^)]*)\)", base)
    if m:
        return "@" + m.group(1)
    m = re.match(r"^(?:const )?(?:struct |union )?(\w+)$", base)
    return m.group(1) if m else None


SLOT = re.compile(r"^typeof \(\(unsigned int\)\(0 \* sizeof\((?:const )?(?:struct |union )?(\w+) \*\)\)\)$")


def slot_key(q):
    """pointee record key of a 32-bit slot member NJPTR(T) (cmdlayout_njptr.h's type text)"""
    m = SLOT.match(q.strip())
    return m.group(1) if m else None


def mptr_key(q):
    """record key a member of type q points at: a native `T *` or a slot NJPTR(T)"""
    return ptr_key(q) or slot_key(q)


def rec_key(q):
    q = q.strip()
    m = re.search(r"\(unnamed(?: struct| union)? at ([^)]*)\)", q)
    if m:
        return "@" + m.group(1)
    m = re.match(r"^(?:const )?(?:struct |union )?(\w+)$", q)
    return m.group(1) if m else None


def walk(n, fn):
    if isinstance(n, dict):
        fn(n)
        for c in n.get("inner", []) or []:
            walk(c, fn)


class TU:
    def __init__(self, path):
        self.path = path
        self.a = ast(path) or {}
        self.lay = layouts(path)
        self.funcs = {}
        typedefs = {}
        for n in self.a.get("inner", []):
            if n.get("kind") == "FunctionDecl" and any(c.get("kind") == "CompoundStmt" for c in n.get("inner", [])):
                self.funcs[n["name"]] = n
            if n.get("kind") == "TypedefDecl":
                typedefs[n["name"]] = n.get("type", {}).get("qualType", "")
        # anonymous typedefs (`typedef struct { ... } NAME;`): map NAME onto the layout key of
        # the unnamed record, "@file:line:col" of its `struct` keyword (scanned from the source)
        self.alias = {}
        src = pathlib.Path(soapaths.locate(path)).read_text(errors="replace")
        for m in re.finditer(r"typedef\s+(struct|union)\s*\{", src):
            pos = m.start(1)
            line = src.count("\n", 0, pos) + 1
            col = pos - (src.rfind("\n", 0, pos) + 1) + 1
            depth, i = 0, m.end() - 1
            while i < len(src):
                if src[i] == "{":
                    depth += 1
                elif src[i] == "}":
                    depth -= 1
                    if depth == 0:
                        break
                i += 1
            mm = re.match(r"\}\s*(\w+)\s*;", src[i:i + 200])
            k = "@%s:%d:%d" % (path, line, col)
            if mm and k in self.lay and mm.group(1) not in self.lay:
                self.lay[mm.group(1)] = self.lay[k]
                self.alias[mm.group(1)] = k
        # the same for unnamed records declared in a HEADER (`typedef struct { u32 w[10]; } SubCopy;`): without their layout
        # a payload copy through such a typedef has no range, and the task's reads of the copy would not count
        for k in list(self.lay):
            mk = re.match(r"^@(/[^:]+):(\d+):(\d+)$", k)
            if not mk or not mk.group(1).startswith(str(ROOT)):
                continue
            try:
                hl = pathlib.Path(mk.group(1)).read_text(errors="replace").splitlines()
                ln0, col0 = int(mk.group(2)), int(mk.group(3))
                tail = "\n".join(hl[ln0 - 1:ln0 + 40])[col0 - 1:]
            except OSError:
                continue
            if not re.match(r"(struct|union)\s*\{", tail):
                continue
            depth, i = 0, tail.index("{")
            while i < len(tail):
                if tail[i] == "{":
                    depth += 1
                elif tail[i] == "}":
                    depth -= 1
                    if depth == 0:
                        break
                i += 1
            mm = re.match(r"\}\s*(\w+)\s*;", tail[i:i + 200])
            if mm and mm.group(1) not in self.lay:
                self.lay[mm.group(1)] = self.lay[k]
                self.alias[mm.group(1)] = k

    def member_off(self, key, name):
        r = self.lay.get(key)
        if not r:
            return None
        for off, typ, nm in r["members"]:
            if nm == name:
                return off, typ
        return None

    def member_at(self, key, off):
        r = self.lay.get(key)
        if not r:
            return None
        for o, typ, nm in r["members"]:
            if o == off:
                return nm, typ
        return None

    def access(self, n):
        """MemberExpr chain -> (root pointer key, GC offset, type of the accessed member) or None.
        Root = the record a `->` member was taken on."""
        off = 0
        cur = n
        while True:
            if cur.get("kind") == "MemberExpr":
                base = cur["inner"][0]
                bkey = ptr_key(qt(strip(base))) if cur.get("isArrow") else rec_key(qt(strip(base)))
                if bkey is None and cur.get("isArrow"):
                    # a slot read NJP(T, w->p)->m is a CStyleCast to T* over integer arithmetic
                    # (port/include/hooks/nj_ptr.h); strip() goes past the cast and loses T: take
                    # the cast's own type when the stripped base has none.
                    lite = base
                    while lite and lite.get("kind") in ("ImplicitCastExpr", "ParenExpr"):
                        lite = lite["inner"][0]
                    bkey = ptr_key(qt(lite))
                    if bkey is not None:
                        mo = self.member_off(bkey, cur["name"])
                        if mo is None:
                            return None
                        return bkey, off + mo[0], lite
                if bkey is None:
                    return None
                mo = self.member_off(bkey, cur["name"])
                if mo is None:
                    return None
                off += mo[0]
                if cur.get("isArrow"):
                    return bkey, off, strip(base)
                cur = strip(base)
                continue
            if cur.get("kind") == "ArraySubscriptExpr":
                arr, idx = cur["inner"][0], strip(cur["inner"][1])
                if idx.get("kind") != "IntegerLiteral":
                    return None
                w, _ = scalar_width(qt(cur))
                rk = rec_key(qt(cur))
                if not w and rk in self.lay:
                    w = self.lay[rk]["size"]
                if not w:
                    return None
                off += int(idx["value"]) * w
                cur = strip(arr)
                continue
            return None


def reach(tu, roots):
    """functions of tu reachable from `roots` through calls to functions defined in tu"""
    done, todo = set(), [r for r in roots if r in tu.funcs]
    while todo:
        fn = todo.pop()
        if fn in done:
            continue
        done.add(fn)

        def visit(n):
            if n.get("kind") == "DeclRefExpr":
                d = n.get("referencedDecl", {})
                if d.get("kind") == "FunctionDecl" and d.get("name") in tu.funcs and d["name"] not in done:
                    todo.append(d["name"])
        walk(tu.funcs[fn], visit)
    return done


def accesses(tu, keys, funcs=None):
    """every member access in tu (or in `funcs` of it) rooted at a pointer to one of `keys` ->
    {key: [(gc_off, width, type, func)]} ; an access of a struct-typed member yields its leaves."""
    out = collections.defaultdict(list)
    seen = set()

    for fname, f in tu.funcs.items():
        if funcs is not None and fname not in funcs:
            continue

        def bases(n):  # sub-expressions that are only the base of a longer member chain
            if n.get("kind") in ("MemberExpr", "ArraySubscriptExpr"):
                b = strip(n["inner"][0])
                if b.get("kind") in ("MemberExpr", "ArraySubscriptExpr") and \
                        not (n.get("kind") == "MemberExpr" and n.get("isArrow")):
                    seen.add(id(b))
        walk(f, bases)

        def visit(n, fname=fname):
            if n.get("kind") not in ("MemberExpr", "ArraySubscriptExpr"):
                return
            if id(n) in seen:
                return
            r = tu.access(n)
            if not r:
                return
            key, off, _ = r
            if key not in keys:
                return
            t = qt(n)
            w, cnt = scalar_width(t)
            if w == 1 and cnt > 1:
                return  # a whole byte array (a pad handed on / copied): no width evidence
            if w:
                for k in range(cnt):
                    out[key].append((off + k * w, w, t, fname))
            else:
                rk = rec_key(t)
                if rk in tu.lay:
                    for lo, lw, lt in tu.lay[rk]["leaves"]:
                        out[key].append((off + lo, lw, lt, fname))
        walk(f, visit)
    return out


# ---------------------------------------------------------------- spawner / task linking
def find_defs():
    defs = {}
    pat = re.compile(r"^[A-Za-z_][\w \*]*?\b(\w+)\s*\([^;]*\)\s*\{", re.M)
    for f in sorted((ROOT / "src" / "game").rglob("*.c")):
        try:
            s = f.read_text(errors="replace")
        except Exception:
            continue
        for m in pat.finditer(s):
            defs.setdefault(m.group(1), soapaths.rel(f))
    return defs


_tus = {}


def tu_of(path):
    path = str(path)
    if path not in _tus:
        _tus[path] = TU(path)
    return _tus[path]


def analyse_spawner(tu, fname):
    """-> dict(entry, size, sub=(path, off, key), obj=(path, off, key), copies[(path, off, size)],
    subkey).  `path` = the GC offsets of the record pointers followed from t->rec (a
    LOADFIRST spawner stores into r->w4C's record: path (0x4C,))."""
    f = tu.funcs.get(fname)
    if not f:
        return None
    info = {"entry": None, "size": None, "sub": None, "obj": None, "copies": [], "subkey": None,
            "subvar": None, "others": [], "allocs": []}
    paths = {}  # var -> (path, key)

    def recsrc(rhs):
        """`t->rec` -> ((), None); `r->w4C` with r known -> (path + (off,), None)"""
        rhs = strip(rhs)
        if rhs.get("kind") != "MemberExpr" or not rhs.get("isArrow"):
            return None
        base = strip(rhs["inner"][0])
        if base.get("kind") != "DeclRefExpr":
            return None
        bn = base.get("referencedDecl", {}).get("name")
        if rhs["name"] == "rec" and bn not in paths:
            return ()
        if bn in paths:
            r = tu.access(rhs)
            if r:
                return paths[bn][0] + (r[1],)
        return None

    def visit(n):
        k = n.get("kind")
        if k == "VarDecl" and n.get("inner"):
            init = strip(n["inner"][-1])
            txt = json.dumps(init)
            if '"name": "sub"' in txt and ptr_key(qt(n)) and info["subvar"] is None and \
                    '"kind": "MemberExpr"' in txt:
                info["subvar"], info["subkey"] = n["name"], ptr_key(qt(n))
        if k == "CallExpr":
            callee = strip(n["inner"][0])
            cname = callee.get("referencedDecl", {}).get("name", "")
            if cname in SPAWN:
                for a in n["inner"][1:]:
                    a = strip(a)
                    if a.get("kind") == "DeclRefExpr" and a.get("referencedDecl", {}).get("kind") == "FunctionDecl":
                        info["entry"] = a["referencedDecl"]["name"]
            if cname == "memAllocClear" and len(n["inner"]) >= 3:
                lit = strip(n["inner"][2])
                dst = strip(n["inner"][1])
                # the size: a GC literal, or sizeof(T) -- host-sized on the PC
                sz = None
                if lit.get("kind") == "IntegerLiteral":
                    sz = int(lit["value"])
                elif lit.get("kind") == "UnaryExprOrTypeTraitExpr" and lit.get("name") == "sizeof":
                    at = lit.get("argType") or (lit.get("inner") or [{}])[0].get("type") or {}
                    sz = rec_key(at.get("desugaredQualType") or at.get("qualType", ""))
                if sz is not None and info["size"] is None and '"name": "rec"' in json.dumps(dst):
                    info["size"] = sz
                elif sz is not None:
                    # a second record allocated into the first: memAllocClear(&r->w4C, N)
                    d = strip(dst["inner"][0]) if dst.get("kind") == "UnaryOperator" and \
                        dst.get("opcode") == "&" else None
                    r = tu.access(d) if d and d.get("kind") == "MemberExpr" else None
                    bv = root_var(d) if d else None
                    if r and bv in paths:
                        info["allocs"].append((paths[bv][0] + (r[1],), sz))
            if cname == "memcpy" and len(n["inner"]) >= 4 and info["subvar"]:
                dst, src, ln = strip(n["inner"][1]), strip(n["inner"][2]), strip(n["inner"][3])
                if src.get("kind") == "DeclRefExpr" and src.get("referencedDecl", {}).get("name") == info["subvar"]:
                    if dst.get("kind") == "UnaryOperator" and dst.get("opcode") == "&":
                        dst = strip(dst["inner"][0])
                    r = tu.access(dst) if dst.get("kind") in ("MemberExpr", "ArraySubscriptExpr") else None
                    bv = root_var(dst)
                    if r and ln.get("kind") == "IntegerLiteral" and bv in paths:
                        info["copies"].append((paths[bv][0], r[1], int(ln["value"])))
        if k == "BinaryOperator" and n.get("opcode") == "=":
            lhs, rhs = strip(n["inner"][0]), unslot(n["inner"][1])
            if lhs.get("kind") == "DeclRefExpr":
                p = recsrc(rhs)
                if p is not None:
                    paths[lhs["referencedDecl"]["name"]] = (p, ptr_key(qt(lhs)))
            if rhs.get("kind") == "DeclRefExpr" and lhs.get("kind") == "MemberExpr":
                rn = rhs.get("referencedDecl", {}).get("name")
                r = tu.access(lhs)
                bv = root_var(lhs)
                if r and bv in paths:
                    if rn == info["subvar"]:
                        info["sub"] = (paths[bv][0], r[1], r[0])
                    elif rn == "o":
                        info["obj"] = (paths[bv][0], r[1], r[0])
            # struct assignment copy: *(T*)&r->c = *(T*)sub
            if lhs.get("kind") == "UnaryOperator" and lhs.get("opcode") == "*" and \
                    rhs.get("kind") == "UnaryOperator" and rhs.get("opcode") == "*":
                sv = strip(rhs["inner"][0])
                d = strip(lhs["inner"][0])
                if sv.get("kind") == "DeclRefExpr" and sv.get("referencedDecl", {}).get("name") == info["subvar"]:
                    if d.get("kind") == "UnaryOperator" and d.get("opcode") == "&":
                        d = strip(d["inner"][0])
                    r = tu.access(d) if d.get("kind") in ("MemberExpr", "ArraySubscriptExpr") else None
                    rk = rec_key(qt(lhs))
                    bv = root_var(d)
                    if r and rk in tu.lay and bv in paths:
                        info["copies"].append((paths[bv][0], r[1], tu.lay[rk]["size"]))
        if k == "VarDecl" and n.get("inner"):
            p = recsrc(n["inner"][-1])
            if p is not None:
                paths[n["name"]] = (p, ptr_key(qt(n)))
    walk(f, visit)
    return info


def unslot(n):
    """the value under NJH(v) (port/include/hooks/nj_ptr.h: (unsigned)((uintptr_t)(v) - BASE)): a
    store into a 32-bit slot of a GC-shaped record -- else n stripped"""
    n = strip(n)
    while n and n.get("kind") == "BinaryOperator" and n.get("opcode") == "-":
        n = strip(n["inner"][0])
    return n


def root_var(n):
    """the DeclRefExpr variable a member chain starts from"""
    while n and n.get("kind") in ("MemberExpr", "ArraySubscriptExpr", "ImplicitCastExpr", "CStyleCastExpr",
                                  "ParenExpr", "UnaryOperator"):
        n = n["inner"][0]
    return n.get("referencedDecl", {}).get("name") if n and n.get("kind") == "DeclRefExpr" else None


def follow(tu, key, path):
    """the record key reached from `key` through the pointer members at the GC offsets of `path`"""
    for o in path:
        m = tu.member_at(key, o)
        if not m or not mptr_key(m[1]):
            return None
        key = mptr_key(m[1])
        if key not in tu.lay:
            return None
    return key


def follow_rec(tu, key, path):
    """follow(), tolerating a task whose record view IS the spawner's second record (btlWeaponTask reads the block that the
    spawner stores at r->w4C): a path that starts with the 0x4C slot and finds no pointer member there is retried without it."""
    r = follow(tu, key, path)
    if r is None and path and path[0] == 0x4C and not (tu.member_at(key, 0x4C) and mptr_key(tu.member_at(key, 0x4C)[1])):
        return follow(tu, key, path[1:])
    return r


def task_record(tu, fname):
    """the task entry's record view: the pointer type of a local initialised from `X->rec`."""
    f = tu.funcs.get(fname)
    if not f:
        return None
    found = []

    def visit(n):
        if n.get("kind") == "VarDecl" and n.get("inner"):
            init = strip(n["inner"][-1])
            if init.get("kind") == "MemberExpr" and init.get("name") in ("rec", "work", "unk24") and ptr_key(qt(n)):
                found.append(ptr_key(qt(n)))
        if n.get("kind") == "BinaryOperator" and n.get("opcode") == "=":
            lhs, rhs = strip(n["inner"][0]), strip(n["inner"][1])
            if rhs.get("kind") == "MemberExpr" and rhs.get("name") in ("rec", "work", "unk24") and \
                    lhs.get("kind") == "DeclRefExpr" and ptr_key(qt(lhs)):
                found.append(ptr_key(qt(lhs)))
    walk(f, visit)
    # the record member itself may be typed (Task { ...; Rec* rec; }) -- any member of the
    # task parameter at GC +0x24 (TaskNode.slot[0])
    if not found:
        ps = [c for c in f.get("inner", []) if c.get("kind") == "ParmVarDecl"]
        pk = ptr_key(qt(ps[0])) if ps else None
        m = tu.member_at(pk, 0x24) if pk else None
        if m and ptr_key(m[1]) and ptr_key(m[1]) != "void":
            found.append(ptr_key(m[1]))
        elif m:
            nm = m[0]

            def v3(n):
                if n.get("kind") == "VarDecl" and n.get("inner"):
                    init = strip(n["inner"][-1])
                    if init.get("kind") == "MemberExpr" and init.get("name") == nm and ptr_key(qt(n)):
                        found.append(ptr_key(qt(n)))
                if n.get("kind") == "BinaryOperator" and n.get("opcode") == "=":
                    lhs, rhs = strip(n["inner"][0]), strip(n["inner"][1])
                    if rhs.get("kind") == "MemberExpr" and rhs.get("name") == nm and \
                            lhs.get("kind") == "DeclRefExpr" and ptr_key(qt(lhs)):
                        found.append(ptr_key(qt(lhs)))
            walk(f, v3)
    if not found:
        def v2(n):
            if n.get("kind") == "MemberExpr" and n.get("name") in ("rec", "work") and ptr_key(qt(n)):
                found.append(ptr_key(qt(n)))
        walk(f, v2)
    return found[0] if found else None


def callees_with(tu, keys, funcs=None):
    """calls in tu (or in `funcs` of it) whose argument has a pointer type in `keys` ->
    [(callee, argidx, key)]"""
    out = set()
    for fname, f in tu.funcs.items():
        if funcs is not None and fname not in funcs:
            continue
        def visit(n):
            if n.get("kind") != "CallExpr":
                return
            callee = strip(n["inner"][0]).get("referencedDecl", {}).get("name", "")
            if not callee or callee in ("memcpy", "memset"):
                return
            for i, a in enumerate(n["inner"][1:]):
                k = ptr_key(qt(strip(a)))
                if k is None:
                    # an argument NJP(T, rec->def) is a CStyleCast to T* over integer arithmetic;
                    # strip() goes past the cast and loses T.  Same fallback as access().
                    lite = a
                    while lite and lite.get("kind") in ("ImplicitCastExpr", "ParenExpr"):
                        lite = lite["inner"][0]
                    k = ptr_key(qt(lite))
                if k in keys:
                    out.add((callee, i, k))
        walk(f, visit)
    return out


def param_key(tu, fname, idx):
    f = tu.funcs.get(fname)
    if not f:
        return None
    ps = [c for c in f.get("inner", []) if c.get("kind") == "ParmVarDecl"]
    if idx >= len(ps):
        return None
    return ptr_key(qt(ps[idx]))


# ---------------------------------------------------------------- per opcode
def analyse(op, defs, verbose=False):
    kind, cid, name, spawner = op
    res = {"op": (kind, cid), "name": name, "spawner": spawner, "ev": [], "notes": [], "drift": []}
    for path, fn, key in COMMON:
        for o, w, t, f in accesses(tu_of(path), {key}, {fn}).get(key, []):
            res["ev"].append((o, w, "%s:%s" % (fn, t)))
    if not spawner or spawner not in defs:
        res["notes"].append("no spawner source")
        return res
    stu = tu_of(defs[spawner])
    si = analyse_spawner(stu, spawner)
    if not si:
        res["notes"].append("spawner not parsed")
        return res
    if si["subkey"]:
        for o, w, t, fn in accesses(stu, {si["subkey"]}, {spawner}).get(si["subkey"], []):
            res["ev"].append((o, w, "%s:%s" % (spawner, t)))
    entry = si["entry"]
    res["entry"] = entry
    if not entry or entry not in defs:
        res["notes"].append("entry %s: no source" % entry)
        return res
    ttu = tu_of(defs[entry])
    top = task_record(ttu, entry)
    res["task_rec"] = top
    if not top or top not in ttu.lay:
        res["notes"].append("entry %s: record view not found" % entry)
        return res
    fns = reach(ttu, [entry])

    def alloc_size(sz):
        """host bytes of a spawner allocation: a literal as is, sizeof(T) by T's host layout"""
        if isinstance(sz, int):
            return sz, "0x%X" % sz
        h = host_sizeof(stu, sz)
        return h, "sizeof(%s) = 0x%X" % (sz, h) if h is not None else "sizeof(%s)" % sz

    if si["size"] is not None:
        host = host_sizeof(ttu, top)
        a, txt = alloc_size(si["size"])
        if a is None:
            res["notes"].append("allocation %s: host size unknown" % txt)
        if host is not None and a is not None and host > a:
            res["drift"].append("task view %s host sizeof 0x%X > spawner allocation %s" % (top, host, txt))
    # second records: memAllocClear(&r->w4C, N) against the task's view of r->w4C
    for path, sz in si["allocs"]:
        tk = follow_rec(ttu, top, path)
        if tk is None:
            continue
        host = host_sizeof(ttu, tk)
        a, txt = alloc_size(sz)
        if host is not None and a is not None and host > a:
            res["drift"].append("task view %s (at %s) host sizeof 0x%X > spawner allocation %s" % (
                tk, "->".join("0x%X" % o for o in path), host, txt))
    pkeys = set()
    recs = set()   # (task record key, copy off, copy size)
    for what in ("sub", "obj"):
        st = si[what]
        if not st:
            continue
        path, off, skey = st
        tk = follow_rec(ttu, top, path)
        if tk is None:
            res["notes"].append("task view %s: record path %s not followed" % (top, [hex(x) for x in path]))
            continue
        m = ttu.member_at(tk, off)
        if m is None:
            res["notes"].append("task view %s has no member at %s GC 0x%X" % (tk, what, off))
            continue
        if what == "sub" and mptr_key(m[1]):
            pkeys.add(mptr_key(m[1]))
        hs, ht = host_off(stu, skey, off), host_off(ttu, tk, off)
        if hs is not None and ht is not None and hs != ht:
            res["drift"].append("%s @GC 0x%X: spawner %s host 0x%X, task %s host 0x%X" % (what, off, skey, hs, tk, ht))
    for path, off, size in si["copies"]:
        tk = follow_rec(ttu, top, path)
        if tk is None:
            res["notes"].append("copy: record path %s not followed" % [hex(x) for x in path])
            continue
        recs.add((tk, off, size))
    ev_tu = [(ttu, pkeys, fns)]
    for callee, idx, k in callees_with(ttu, {top} | pkeys | {r[0] for r in recs}, fns):
        if callee not in defs:
            continue
        ctu = tu_of(defs[callee])
        pk = param_key(ctu, callee, idx)
        if not pk or pk not in ctu.lay:
            continue
        cf_ = reach(ctu, [callee])
        if k in pkeys:
            ev_tu.append((ctu, {pk}, cf_))
            continue
        if k == top and si["sub"]:
            tk = follow(ctu, pk, si["sub"][0])
            m = ctu.member_at(tk, si["sub"][1]) if tk else None
            if m and mptr_key(m[1]):
                ev_tu.append((ctu, {mptr_key(m[1])}, cf_))
        for tk, co, cs in recs:
            if k == tk:
                for o, w, t, fn in accesses(ctu, {pk}, cf_).get(pk, []):
                    if co <= o < co + cs:
                        res["ev"].append((o - co, w, "%s:%s" % (fn, t)))
    for t, keys, fs in ev_tu:
        if not keys:
            continue
        for key, lst in accesses(t, keys, fs).items():
            for o, w, ty, fn in lst:
                res["ev"].append((o, w, "%s:%s" % (fn, ty)))
    for tk, co, cs in recs:
        for o, w, t, fn in accesses(ttu, {tk}, fns).get(tk, []):
            if co <= o < co + cs:
                res["ev"].append((o - co, w, "%s:%s" % (fn, t)))
    # a payload is disc data (GC-shaped on both builds): a view member typed as a native
    # pointer reads 8 bytes on the PC and shifts every member after it
    for o, w, t in sorted(set(res["ev"])):
        ty = t.split(":", 1)[1] if ":" in t else t
        if ty.strip().endswith("*") or "(*)" in ty:
            res["drift"].append("payload @0x%X read as a native pointer (%s)" % (o, t))
    res["copies"] = si["copies"]
    res["si"] = si
    return res


_host = {}


def host_layout(tu):
    if tu.path not in _host:
        cmd = ["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete", "-target",
               "x86_64-linux-gnu"] + cflags() + [tu.path]
        out = subprocess.run(cmd, capture_output=True, text=True, cwd=ROOT).stdout
        recs, cur = {}, None
        for ln in out.splitlines():
            if ln.startswith("*** Dumping AST Record Layout"):
                cur = None
                continue
            m = LINE.match(ln)
            if m:
                off, ind, body = int(m.group(1)), len(m.group(2)), m.group(3)
                if ind == 1:
                    key = reckey(body)
                    cur = None if key in recs else {"size": None, "members": []}
                    if cur is not None:
                        recs[key] = cur
                elif ind == 3 and cur is not None:
                    recs_name = body.rsplit(None, 1)
                    if len(recs_name) == 2:
                        cur["members"].append((off, recs_name[1]))
                continue
            m = SIZE.search(ln)
            if m and cur is not None and cur["size"] is None:
                cur["size"] = int(m.group(1))
        # typedef aliases as in TU
        for name, r in tu.lay.items():
            for k, v in list(recs.items()):
                pass
        _host[tu.path] = recs
    return _host[tu.path]


def _alias(tu, key):
    """layout key in the host dump for a TU key (typedef names of unnamed records)"""
    if key in host_layout(tu):
        return key
    return tu.alias.get(key, key)


def host_off(tu, key, gcoff):
    m = tu.member_at(key, gcoff)
    if not m:
        return None
    h = host_layout(tu).get(_alias(tu, key))
    if not h:
        return None
    for off, nm in h["members"]:
        if nm == m[0]:
            return off
    return None


def host_sizeof(tu, key):
    h = host_layout(tu).get(_alias(tu, key))
    return h["size"] if h else None


# ---------------------------------------------------------------- disc guess
def disc_instances(root):
    inst = collections.defaultdict(list)
    for f in glob.glob(os.path.join(root, "**", "*"), recursive=True):
        if not f.lower().endswith(".std"):
            continue
        b = open(f, "rb").read()
        if len(b) < 0x20:
            continue
        p, recs, ok = 0x10, [], True
        while p + 16 <= len(b):
            i, k, u, s, o = struct.unpack(">hhIII", b[p:p + 16])
            if i < 0:
                break
            if k not in (3, 5) or 0x10 + o + s > len(b):
                ok = False
                break
            recs.append((k, i, s, o))
            p += 16
        else:
            ok = False
        if ok:
            for k, i, s, o in recs:
                inst[(k, i)].append(b[0x10 + o:0x10 + o + s])
    return inst


def disc_guess(datas, size):
    """per 4-byte word: 'W' 32-bit, 'H' s16 pair, 'Z' all zero (either), '?' undecided"""
    out = []
    for w in range(0, size - size % 4, 4):
        vals = [struct.unpack(">I", d[w:w + 4])[0] for d in datas if len(d) >= w + 4]
        nz = [v for v in vals if v]
        if not nz:
            out.append("Z")
            continue
        big = pair = 0
        for v in nz:
            hi, lo = v >> 16, v & 0xFFFF
            if 0x0800 <= hi < 0xF800:
                big += 1
            elif hi not in (0, 0xFFFF) and lo != 0:
                pair += 1
            elif hi == 0xFFFF and lo < 0x8000:
                pair += 1   # (-1, +x): an s32 would be < -32768 -- not a count
        out.append("W" if big and not pair else "H" if pair and not big else "W" if big else "?")
    if size % 4:
        out.append("H")
    return out


# ---------------------------------------------------------------- merge
def grammar(res, size, guess):
    """per halfword code: 'W' (first half of a 32-bit word), 'w' (its second half), 'H' s16, 'B' bytes.
    Returns (codes, conflicts)."""
    nh = (size + 1) // 2
    code = [None] * nh
    src = [None] * nh
    conflicts = []
    ev = sorted(set(res["ev"]))
    # widths per byte offset
    wid = collections.defaultdict(set)
    for o, w, s in ev:
        if 0 <= o < size:
            wid[o].add((w, s))
    for o in sorted(wid):
        ws = {w for w, _ in wid[o]}
        if len(ws) > 1:
            conflicts.append("0x%X: %s" % (o, ", ".join(sorted("%d(%s)" % (w, s) for w, s in wid[o]))))
        w = min(ws)
        h = o // 2
        if w == 4 and o % 4 == 0 and h + 1 < nh:
            if code[h] in (None, "W") and code[h + 1] in (None, "w"):
                code[h], code[h + 1] = "W", "w"
            else:
                conflicts.append("0x%X: 32-bit read over narrower fields" % o)
        elif w == 2 and o % 2 == 0:
            if code[h] in ("W", "w"):
                conflicts.append("0x%X: s16 read inside a 32-bit field" % o)
                pair = h - (1 if code[h] == "w" else 0)
                code[pair] = code[pair + 1] = "H"
            code[h] = "H"
        elif w == 1:
            if code[h] is None:
                code[h] = "B"
            elif code[h] in ("W", "w"):
                conflicts.append("0x%X: byte read inside a 32-bit field" % o)
    # gaps: the disc guess, word by word
    for wi, g in enumerate(guess):
        h = wi * 2
        if h >= nh:
            break
        a = code[h]
        b = code[h + 1] if h + 1 < nh else "x"
        if a is None and b is None:
            if g in ("W", "Z", "?") and h + 1 < nh:
                code[h], code[h + 1] = "W", "w"
            else:
                code[h] = "H"
                if h + 1 < nh:
                    code[h + 1] = "H"
        elif a is None:
            code[h] = "H"
        elif b is None:
            code[h + 1] = "H"
    return "".join(c or "H" for c in code), conflicts


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--disc", help="a folder with the disc's files, decompressed (needed for the sizes, so for --write)")
    ap.add_argument("--op", action="append", default=[])
    ap.add_argument("--write", metavar="FILE")
    ap.add_argument("-v", "--verbose", action="store_true")
    ap.add_argument("-j", type=int, default=int(os.environ.get("SOA_JOBS", "4")))
    a = ap.parse_args()
    if a.write and not (a.disc and os.path.isdir(a.disc)):
        ap.error("--write needs --disc with an existing folder")
    ops = cmd_tables()
    if a.op:
        want = {tuple(int(x, 0) for x in o.split(":")) for o in a.op}
        ops = [o for o in ops if (o[0], o[1]) in want]
    defs = find_defs()
    # parse every involved TU in parallel first (clang runs dominate)
    paths = set()
    for k, i, n, s in ops:
        if s in defs:
            paths.add(str(defs[s]))
    with cf.ThreadPoolExecutor(a.j) as ex:
        for p, t in zip(paths, ex.map(TU, sorted(paths))):
            pass
    for p in sorted(paths):
        tu_of(p)
    inst = disc_instances(a.disc) if a.disc and os.path.isdir(a.disc) else {}
    rows = []
    for op in ops:
        r = analyse(op, defs, a.verbose)
        datas = inst.get(op[:2], [])
        size = max((len(d) for d in datas), default=0)
        g = disc_guess(datas, size) if datas else []
        codes, conf = grammar(r, size, g) if size else ("", [])
        r["size"], r["codes"], r["conflicts"], r["n"] = size, codes, conf, len(datas)
        rows.append(r)
        nev = len({(o, w) for o, w, _ in r["ev"]})
        print("%d:%-3X %-15s %-26s n=%-5d size=0x%-4X ev=%-3d %s%s" % (
            op[0], op[1], op[2][:15], (op[3] or "-")[:26], len(datas), size, nev,
            " ".join(r["notes"]), (" DRIFT" if r["drift"] else "")))
        for d in r["drift"]:
            print("      drift: " + d)
        for c in conf:
            print("      conflict " + c)
        if a.verbose and codes:
            print("      " + codes)
            for o, w, s in sorted(set(r["ev"])):
                print("        0x%03X %d %s" % (o, w, s))
    # a layout with no code evidence is the disc guess alone, and the guess calls an s16 pair whose second half is always 0
    # a 32-bit word: the two halves then swap places.  So list every command of a disc archive whose record chain the tool
    # could not follow.
    blind = [r for r in rows if r["n"] and any("not followed" in x for x in r["notes"])]
    if blind:
        print("WARNING: %d instanced command(s) have a disc-guess layout (record path not followed -- a `void* w` job member "
              "or an unnamed view; type it so the reader's accesses count): %s" % (
                  len(blind), ", ".join("%d:%X %s (n=%d)" % (r["op"][0], r["op"][1], r["name"], r["n"]) for r in blind)))
    if a.write:
        lines = ["/* GENERATED by port/tools/cmdlayout.py --write -- do not edit.",
                 " * Battle command payload layouts (BtlRec kind 3 / 5): one code per halfword,",
                 " * W = first half of a 32-bit word (w = its second half), H = s16, B = two bytes.",
                 " * From the code that reads each command (see the tool's docstring), gaps from the",
                 " * shape of the disc instances.  Field widths only: no game data. */"]
        for r in rows:
            if r["codes"]:
                lines.append('    { %d, 0x%02X, 0x%03X, "%s" },' % (r["op"][0], r["op"][1], r["size"], r["codes"]))
        pathlib.Path(a.write).write_text("\n".join(lines) + "\n")
        print("wrote %s (%d layouts)" % (a.write, sum(1 for r in rows if r["codes"])))


if __name__ == "__main__":
    main()
