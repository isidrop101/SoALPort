#!/usr/bin/env python3
"""allocscan: fixed-size allocations that are too small for their struct on a 64-bit host.

The game sizes many allocations with a GC constant (`memCallocField(1, 0x124)`) and stores the result in a typed pointer.  A
struct that holds pointers grows on the host: the block is too small, and the overflow corrupts the next heap cell (a crash
much later, inside OSAllocFromHeap).

usage: allocscan.py FILE.c...                      every allocation, checked inside its own function
       allocscan.py --xslots [--weak] [FILE.c...]  allocation and view in different functions or files (default: src/game/menu)

Each file is laid out by clang for the GC (i386 -malign-double) and the host (x86_64).  Reported, for a call of mem* / OSAlloc*
with a literal size:
  - host sizeof > literal >= GC sizeof of the pointee, also through an out parameter (`memAllocClear(&p->rec, 0x58, 0)`).
    Fix: spell the size as sizeof(T).
  - `count * K` or memCalloc(n, K) for an array of pointers (4 bytes each), or of a struct that grows
  - the same stored in a `void*` slot that the function later indexes as a pointer array through a cast, or reads as a record
  - `memAllocClear(blk + 0x6C, ..)`: the out pointer lies at a raw GC byte offset
  - COMPOSITE: the stride of an array of task nodes with an inline FldEnt; spell it TASK_NODE_SIZE + sizeof(FldEnt)
    (FLD_TILE_SUB_SIZE, game/field/map/fld_map.h)
  - UNCHECKED: the pointee is only forward-declared in this TU, so there is no size to compare

--xslots pairs by MEMBER NAME: `->NAME = mem*(size)` anywhere in the sources with a field `T* NAME` in the given files.  A pair
counts when the slot has the same GC offset in the allocating TU's own record; for a name stored from many places (`work`,
`next`, `data`) also the pointee type has to be the same.  Other pairs are only counted; --weak lists them.

Limits.  Slots are matched by name, so two records that share a member name can pair: read the creator.  Not seen: sizes
computed otherwise (n * 0xC + 8, shifts), composites of other shapes, a slot stored through a function parameter, records that
only pass through a void* parameter, structs embedded by byte offset.  A clean run is no proof; the canary check at run time
(SOA_HEAPCHECK=1 with port/tools/heapcheck_hook.patch) is.
"""
import json
import os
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


UNNAMED = re.compile(r"\(unnamed(?: \w+)? at (.+):(\d+):(\d+)\)")
import tempfile  # noqa: E402
SCRATCH = pathlib.Path(os.environ.get("SOA_SCRATCH") or tempfile.gettempdir()) / "allocscan"


def typedef_records(ast):
    """typedef name -> record key.  A `typedef struct {..} Name;` is an UNNAMED record to clang (the layout dump says
    `struct (unnamed at FILE:L:C)`), so the key is 'name' or 'unnamed:FILE:L:C'."""
    recs, cur, out = {}, [""], {}
    for n in ast.get("inner", []):
        for loc in (n.get("loc", {}), n.get("loc", {}).get("spellingLoc", {}), n.get("range", {}).get("begin", {}),
                    n.get("range", {}).get("begin", {}).get("spellingLoc", {})):
            if isinstance(loc, dict) and "file" in loc:
                cur[0] = loc["file"]
        if n.get("kind") in ("RecordDecl",) and n.get("completeDefinition"):
            loc = n.get("loc", {})
            loc = loc.get("spellingLoc", loc)
            recs[n["id"]] = ("unnamed:%s:%s:%s" % (os.path.realpath(cur[0]), loc.get("line"), loc.get("col"))) if not n.get("name") \
                else n["name"]
    def find(n):
        if n.get("kind") == "RecordType" and "decl" in n:
            return n["decl"]["id"]
        for c in n.get("inner", []) or []:
            r = find(c) if isinstance(c, dict) else None
            if r:
                return r
    for n in ast.get("inner", []):
        if n.get("kind") == "TypedefDecl" and n.get("name") and n.get("inner"):
            if n["inner"][0].get("kind") in ("PointerType", "ConstantArrayType", "FunctionProtoType", "BuiltinType"):
                continue
            rid = find(n["inner"][0])
            if rid in recs:
                out[n["name"]] = recs[rid]
    return out


def layouts(path, target, tdmap=None):
    t = ["-target", "i386-linux-gnu", "-malign-double"] if target == "gc" else ["-target", "x86_64-linux-gnu"]
    tdmap = tdmap or {}
    SCRATCH.mkdir(parents=True, exist_ok=True)
    wrap = SCRATCH / ("allocscan_wrap_%d.c" % os.getpid())
    # force every typedef'd record's layout to be computed (the dump lists only laid-out records)
    wrap.write_text('#include "%s"\n' % pathlib.Path(path).resolve() + "".join("enum { __rs_%d = sizeof(%s) };\n" % (i, nm)
                                                        for i, nm in enumerate(sorted(tdmap))))
    out = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete"] + t +
                         ["-I", str(pathlib.Path(path).resolve().parent)] +
                         portsrc.game_cflags(ROOT) + [str(wrap)], capture_output=True, text=True).stdout
    wrap.unlink()
    sizes, cur = {}, None
    for ln in portsrc.slots_as_int(out).splitlines():
        if ln.startswith("*** Dumping AST Record Layout"):
            cur = None
            continue
        m = LINE.match(ln)
        if m and len(m.group(2)) == 1:
            um = UNNAMED.search(m.group(3))
            cur = ("unnamed:%s:%s:%s" % (os.path.realpath(um.group(1)), um.group(2), um.group(3))) if um else m.group(3).split()[-1]
            continue
        m = SIZE.search(ln)
        if m and cur and cur not in sizes:
            sizes[cur] = int(m.group(1))
            cur = None
    for nm, key in tdmap.items():
        if key in sizes:
            sizes.setdefault(nm, sizes[key])
    return sizes


class Stride(tuple):
    """call_info result of memCalloc(count, K) with a non-literal count: K is an array element stride."""


def base_sizes():
    """GC / host sizeof of TaskNode and FldEnt (the composite of every field-object sub-array), from a wrapper TU."""
    out = {}
    SCRATCH.mkdir(parents=True, exist_ok=True)
    wrap = SCRATCH / ("allocscan_base_%d.c" % os.getpid())
    wrap.write_text('#include "types.h"\n#include "game/sys/sys_task.h"\n#include "game/field/object/fld_obj.h"\n'
                    'enum { __b0 = sizeof(TaskNode), __b1 = sizeof(FldEnt) };\n')
    for target in ("gc", "host"):
        t = ["-target", "i386-linux-gnu", "-malign-double"] if target == "gc" else ["-target", "x86_64-linux-gnu"]
        o = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete"] + t +
                           portsrc.game_cflags(ROOT) + [str(wrap)], capture_output=True, text=True).stdout
        cur, sz = None, {}
        for ln in o.splitlines():
            m = LINE.match(ln)
            if m and len(m.group(2)) == 1:
                cur = m.group(3).split()[-1]
                continue
            m = SIZE.search(ln)
            if m and cur and cur not in sz:
                sz[cur] = int(m.group(1))
                cur = None
        out[target] = sz
    wrap.unlink()
    return out


def composite_of(lit, base):
    """TaskNode + FldEnt + slack: the GC size of one field-object task node with its inline entity.  -> slack or None."""
    g = base["gc"]
    if "TaskNode" not in g or "FldEnt" not in g:
        return None
    for slack in range(0, 0x11, 4):
        if lit == g["TaskNode"] + g["FldEnt"] + slack:
            return slack
    return None


def strip_casts(n):
    while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr"):
        n = n["inner"][0]
    return n


def call_info(n):
    n = strip_casts(n)
    if n.get("kind") != "CallExpr":
        return None
    callee = strip_casts(n["inner"][0])
    name = callee.get("referencedDecl", {}).get("name", "")
    if not (name.startswith("mem") or name.startswith("OSAlloc")):
        return None
    last = strip_casts(n["inner"][-1])
    if "Calloc" in name and len(n["inner"]) == 3:
        # memCalloc(n, size) / memCalloc(size, n): both literals -> the byte total
        # (memCalloc(0x10, 1) is 0x10 bytes, not "1 byte")
        a, b = (strip_casts(x) for x in n["inner"][1:3])
        if a.get("kind") == "IntegerLiteral" and b.get("kind") == "IntegerLiteral":
            return name, int(a["value"]) * int(b["value"]), False
    if "Calloc" in name and len(n["inner"]) == 3 and last.get("kind") == "IntegerLiteral" and int(last["value"]) == 1:
        return None  # memCalloc(<non-literal size>, 1): the size is spelled by an expression
    if last.get("kind") == "IntegerLiteral":
        if "Calloc" in name and len(n["inner"]) == 3:
            return Stride((name, int(last["value"]), False))  # memCalloc(count, K): K is the element size
        return name, int(last["value"]), False
    # `count * K` (an array of K-byte elements, K a GC size)
    if last.get("kind") == "BinaryOperator" and last.get("opcode") == "*":
        for op in last["inner"]:
            op = strip_casts(op)
            if op.get("kind") == "IntegerLiteral":
                return name, int(op["value"]), True
    return None


def pointee(qt):
    m = re.match(r"^(?:struct\s+)?(\w+)\s*\*$", qt.strip())
    return m.group(1) if m else None


_line = [0]


def _track(n):
    for key in ("loc", "range"):
        v = n.get(key)
        if isinstance(v, dict):
            for c in (v, v.get("begin", {}), v.get("spellingLoc", {}), v.get("begin", {}).get("spellingLoc", {})):
                if isinstance(c, dict) and "line" in c and "includedFrom" not in c:
                    _line[0] = c["line"]


def out_param(n):
    """memAllocClear(&p->field, SIZE, fill) -- an allocator that stores through
    its first argument.  -> (qualType of the stored pointer, (name, SIZE, False)) or None"""
    if n.get("kind") != "CallExpr":
        return None
    callee = strip_casts(n["inner"][0])
    name = callee.get("referencedDecl", {}).get("name", "")
    if not (name.startswith("mem") or name.startswith("OSAlloc")) or len(n["inner"]) < 3:
        return None
    a0 = strip_casts(n["inner"][1])
    a1 = strip_casts(n["inner"][2])
    if "AllocClear" in name and a0.get("kind") == "BinaryOperator" and a0.get("opcode") == "+" and \
            any(strip_casts(o).get("kind") == "IntegerLiteral" for o in a0.get("inner", [])):
        # memAllocClear(t->work + 0x6C, ..) -- the out pointer is a raw byte
        # offset into an untyped block: on the host it stores 8 bytes there, while the typed
        # reader (BtlCamWork.rec) sits at the host offset of its pointer member.
        off = [int(strip_casts(o)["value"]) for o in a0["inner"] if strip_casts(o).get("kind") == "IntegerLiteral"][0]
        if off == 0:
            return None  # +0 is +0 on the host too
        return "RAWOFF", (name, off, False), None
    if a0.get("kind") != "UnaryOperator" or a0.get("opcode") != "&" or a1.get("kind") != "IntegerLiteral":
        return None
    lv = a0["inner"][0]
    return lv.get("type", {}).get("qualType", ""), (name, int(a1["value"]), False), slot_key(lv)


def slot_key(n):
    """the name of the slot an expression denotes (member or variable)."""
    n = strip_casts(n)
    if n.get("kind") == "MemberExpr":
        return "m:" + n.get("name", "")
    if n.get("kind") == "DeclRefExpr":
        return "d:" + n.get("referencedDecl", {}).get("name", "")
    return None


def ptr_array_casts(n, keys):
    """slots cast to a pointer-to-pointer type ((void**)task->data)."""
    if n.get("kind") == "CStyleCastExpr" and re.search(r"\*\s*\*$", n.get("type", {}).get("qualType", "")):
        k = slot_key(n["inner"][0])
        if k:
            keys.add(k)
    for c in n.get("inner", []) or []:
        if isinstance(c, dict):
            ptr_array_casts(c, keys)


def slot_views(n, views):
    """the typed views a slot is read through.  A block stored into a void* slot (`memAllocClear(&r->w4C, 0x1c0, 0)`,
    `p->data = memAlloc(..)`) is later viewed as a record (`r2 = r->w4C;` with a typed r2, or `(T*)slot`).
    views[key] = {record type names}."""
    k = n.get("kind")
    lhs_t = rhs = None
    if k == "BinaryOperator" and n.get("opcode") == "=":
        lhs_t, rhs = n["inner"][0].get("type", {}).get("qualType", ""), n["inner"][1]
    elif k == "VarDecl" and n.get("inner"):
        lhs_t, rhs = n.get("type", {}).get("qualType", ""), n["inner"][-1]
    elif k == "CStyleCastExpr" and n.get("inner"):
        lhs_t, rhs = n.get("type", {}).get("qualType", ""), n["inner"][0]
    if rhs is not None:
        t, key = pointee(lhs_t), slot_key(rhs)
        if t and key and t != "void":
            views.setdefault(key, set()).add(t)
    for c in n.get("inner", []) or []:
        if isinstance(c, dict):
            slot_views(c, views)


def walk(n, hits):
    _track(n)
    k = n.get("kind")
    op = out_param(n)
    if op and op[0] == "RAWOFF":
        hits.append((op[0], op[1], {"line": _line[0]}))
    elif op:
        hits.append((op[0], op[1], {"line": _line[0], "key": op[2]}))
    if k == "BinaryOperator" and n.get("opcode") == "=":
        lhs, rhs = n["inner"]
        ci = call_info(rhs)
        if ci:
            hits.append((lhs.get("type", {}).get("qualType", ""), ci, {"line": _line[0], "key": slot_key(lhs)}))
    elif k == "VarDecl" and n.get("inner"):
        ci = call_info(n["inner"][-1])
        if ci:
            hits.append((n.get("type", {}).get("qualType", ""), ci, {"line": _line[0]}))
    for c in n.get("inner", []) or []:
        if isinstance(c, dict):
            walk(c, hits)


_NUM = re.compile(r"^\(?\s*(0x[0-9A-Fa-f]+|\d+)\s*\)?$")
_SIZEOF = re.compile(r"^sizeof\s*\(\s*(?:struct\s+)?(\w+)\s*\)$")
_MUL = re.compile(r"^(?:\w+|\([^()]*\))\s*\*\s*(0x[0-9A-Fa-f]+|\d+)$|^(0x[0-9A-Fa-f]+|\d+)\s*\*\s*(?:\w+|\([^()]*\))$")


def _split_args(s):
    out, depth, cur = [], 0, ""
    for ch in s:
        if ch in "([{":
            depth += 1
        elif ch in ")]}":
            depth -= 1
        if ch == "," and depth == 0:
            out.append(cur.strip())
            cur = ""
        else:
            cur += ch
    out.append(cur.strip())
    return out


def _size_arg(fn, args):
    """(kind, value) of an allocator call's size: ('lit', N) | ('sizeof', 'T') | ('stride', K), or None.
    memCalloc*(1, K) is one K block; memCalloc*(n, K) an array of K-byte elements; memAllocClear(&p, size, pool) takes arg 1;
    every other mem*/OSAlloc* the first argument (OSAllocClearFromHeap(heap, size) the last non-pool one)."""
    if "Calloc" in fn and len(args) >= 2:
        cnt, size = args[0], args[-1]
        k = _arg_kind(size)
        if k and k[0] == "lit" and not (_NUM.match(cnt) and int(_NUM.match(cnt).group(1), 0) == 1):
            return ("stride", k[1])
        return k
    if "Clear" in fn and args and args[0].startswith("&") and len(args) >= 2:
        return _arg_kind(args[1])
    if fn.startswith("OSAlloc") and len(args) >= 2:
        return _arg_kind(args[1])
    return _arg_kind(args[0]) if args else None


def _arg_kind(a):
    a = re.sub(r"^\((?:u32|s32|int|size_t|u16)\)\s*", "", a.strip())
    m = _NUM.match(a)
    if m:
        return ("lit", int(m.group(1), 0))
    m = _SIZEOF.match(a)
    if m:
        return ("sizeof", m.group(1))
    m = _MUL.match(a)
    if m:
        return ("stride", int((m.group(1) or m.group(2)), 0))
    return None


def xslots_collect():
    """Phase 1 of --xslots: member name -> [(kind, value, 'file:line', receiver-type or None, file)] over the compiled sources
    (override wins). kind lit | sizeof | stride (see _size_arg); receiver type = the type the receiver variable
    of `recv->NAME = mem*(..)` was declared with, nearest declaration above the site."""
    srcs = compiled_sources_all()
    asg = re.compile(r"((?:\w+(?:\[[^\]]*\])?(?:->|\.))*)(\w+)\s*=\s*(?:\([^()]*\)\s*)?(mem\w*|OSAlloc\w*)\s*\(")
    out = {}
    for f in srcs:
        text = f.read_text(errors="replace")
        text = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)
        text = re.sub(r"//[^\n]*", "", text)
        for m in asg.finditer(text):
            fn = m.group(3)
            k = m.end()
            depth, e = 1, k
            while e < len(text) and depth:
                depth += (text[e] == "(") - (text[e] == ")")
                e += 1
            sz = _size_arg(fn, _split_args(text[k:e - 1]))
            if not sz:
                continue
            line = text.count("\n", 0, m.start()) + 1
            site = "%s:%d" % (soapaths.rel(f), line)
            prefix, name = m.group(1), m.group(2)
            if prefix:
                recv = re.match(r"(\w+)(?:->|\.)$", prefix)
                rt = None
                if recv:
                    decls = [d for d in re.finditer(r"\b(?:struct\s+)?(\w+)\s*\*\s*%s\b" % re.escape(recv.group(1)), text[:m.start()])]
                    rt = decls[-1].group(1) if decls else None
                out.setdefault(name, []).append((sz[0], sz[1], site, rt, str(f)))
            else:
                # `v = mem*(..); ... ->NAME = v;` within the next 40 lines
                lines = text[m.start():].split("\n")
                st = re.compile(r"(\w+)\s*(?:->|\.)\s*(\w+)\s*=\s*%s\s*;" % re.escape(name))
                for jn in range(1, min(41, len(lines))):
                    if re.match(r"^\}", lines[jn]):
                        break
                    m2 = st.search(lines[jn])
                    if m2:
                        decls = [d for d in re.finditer(r"\b(?:struct\s+)?(\w+)\s*\*\s*%s\b" % re.escape(m2.group(1)), text[:m.start()])]
                        out.setdefault(m2.group(2), []).append((sz[0], sz[1], site, decls[-1].group(1) if decls else None, str(f)))
    return out


def compiled_sources_all():
    root = ROOT / "src"
    files = sorted(root.rglob("*.c"))
    return [soapaths.PORT / "override" / f.relative_to(root) if (soapaths.PORT / "override" / f.relative_to(root)).exists() else f
            for f in files]


_LCACHE = {}


def _file_layouts(f):
    """(tdmap, gc sizes, host sizes) of file f, cached."""
    f = str(f)
    if f not in _LCACHE:
        r = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-ast-dump=json", "-target", "x86_64-linux-gnu"] +
                           portsrc.game_cflags(ROOT) + [f], capture_output=True, text=True)
        try:
            ast = json.loads(portsrc.slots_as_int(r.stdout))
        except Exception:
            _LCACHE[f] = None
            return None
        tdmap = typedef_records(ast)
        _LCACHE[f] = (tdmap, layouts(f, "gc", tdmap), layouts(f, "host", tdmap))
    return _LCACHE[f]


_DUMPS = {}


def _member(f, rec, name):
    """(GC offset, type string) of member `name` of record `rec` in file f (viewcheck's layout dump), or None."""
    import viewcheck
    if f not in _DUMPS:
        _DUMPS[f] = viewcheck.dump(f, "gc")
    g = _DUMPS[f].get(rec)
    if not g:
        return None
    for n, o, t in g["members"]:
        if n == name:
            return o, t
    return None


def _member_off(f, rec, name):
    m = _member(f, rec, name)
    return m[0] if m else None


def xslots(files, weak=False):
    allocs = xslots_collect()
    # a slot name stored from many unrelated sites (`work`, `next`, `icon`, `data`) pairs everything with everything:
    # such a name only counts when the allocating TU's own record declares the slot with the SAME pointee type
    generic = {n for n, v in allocs.items() if len(v) >= 8 and len({x[4] for x in v}) >= 4}
    fld = re.compile(r"^\s*(?:const\s+)?(?:struct\s+)?(\w+)\s*\*\s*(\w+)\s*;", re.M)
    bad, dropped = 0, 0
    seen, order = {}, []
    for f in files:
        text = pathlib.Path(f).read_text(errors="replace")
        cand = {}
        for m in fld.finditer(text):
            t, name = m.group(1), m.group(2)
            if name in allocs and t not in ("void", "char", "u8", "s8", "u16", "s16", "u32", "s32", "f32"):
                cand.setdefault(t, set()).add(name)
        if not cand:
            continue
        lay = _file_layouts(f)
        if not lay:
            continue
        tdmap, gc, host = lay
        for t, names in sorted(cand.items()):
            if t not in host or t not in gc or host[t] == gc[t]:
                continue
            for name in sorted(names):
                for kind, val, site, rt, af in allocs[name]:
                    if kind == "sizeof":
                        al = _file_layouts(af)
                        if not al or val not in al[2] or val == t:
                            continue
                        lit, shown = al[2][val], "sizeof(%s) = 0x%X on the host" % (val, al[2][val])
                        if not (host[t] > lit and gc[t] <= al[1].get(val, 0)):
                            continue
                    else:
                        lit, shown = val, "a 0x%X %s" % (val, "block" if kind == "lit" else "element stride")
                        if not (host[t] > lit >= gc[t]):
                            continue
                    # the name pairs allocation and view; the member's GC OFFSET confirms it (the generic `work` slot
                    # of unrelated task records pairs everything with everything otherwise)
                    conf = "unconfirmed"
                    if name in generic:
                        mt = _member(af, rt, name) if rt else None
                        if not (mt and re.search(r"\b%s\b" % re.escape(t), mt[1])):
                            dropped += 1
                            continue
                        conf = "generic slot `%s`, same pointee type at the allocation" % name
                    elif rt:
                        so = _member_off(af, rt, name)
                        vo = None
                        for cont in re.finditer(r"(?:typedef\s+)?struct\s*(\w*)\s*\{((?:[^{}]|\{[^{}]*\})*)\}\s*(\w*)\s*;", text):
                            if re.search(r"\b%s\s*\*\s*%s\s*;" % (re.escape(t), re.escape(name)), cont.group(2)):
                                vo = _member_off(f, cont.group(3) or cont.group(1), name)
                                break
                        if so is not None and vo is not None:
                            if so != vo:
                                dropped += 1
                                continue
                            conf = "slot offsets agree (0x%X)" % so
                    if conf == "unconfirmed" and not weak:
                        dropped += 1
                        continue
                    key = (str(f), t, name, shown, conf)
                    if key in seen:
                        seen[key].append(site)
                        continue
                    seen[key] = [site]
                    order.append((key, gc[t], host[t]))
    for key, g, h in order:
        f, t, name, shown, conf = key
        sites = seen[key]
        bad += 1
        print("%s: view %s* %s: GC sizeof 0x%X, host 0x%X, but %s stores %s into a slot named %s [%s]%s "
              "(native pointer members among GC-offset fields? NJPTR them, or size the allocation with sizeof)" %
              (f, t, name, g, h, sites[0], shown, name, conf, " (+%d more sites)" % (len(sites) - 1) if len(sites) > 1 else ""))
    print("allocscan --xslots: %d lead(s); %d name-only pairs dropped (slot offsets differ / not confirmed; --weak lists the latter)" %
          (bad, dropped), file=sys.stderr)
    return bad


def main():
    if sys.argv[1:2] == ["--xslots"]:
        weak = "--weak" in sys.argv
        files = [a for a in sys.argv[2:] if a != "--weak"] or [str(p) for p in sorted((ROOT / "src" / "game" / "menu").glob("*.c"))]
        # the port compiles port/override/<path> in place of src/<path>
        ovr = soapaths.PORT / "override"
        files = [str(ovr / pathlib.Path(f).resolve().relative_to(ROOT / "src")) if str(pathlib.Path(f).resolve()).startswith(str(ROOT / "src"))
                 and (ovr / pathlib.Path(f).resolve().relative_to(ROOT / "src")).exists() else f for f in files]
        sys.exit(1 if xslots(files, weak) else 0)
    bad = 0
    for f in sys.argv[1:]:
        r = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-ast-dump=json", "-target", "x86_64-linux-gnu"] +
                           portsrc.game_cflags(ROOT) + [f], capture_output=True, text=True)
        try:
            ast = json.loads(portsrc.slots_as_int(r.stdout))
        except Exception:
            continue
        top = [n for n in ast.get("inner", []) if n.get("loc", {}).get("file", f) == f or "file" not in n.get("loc", {})]
        hits = []
        _line[0] = 0
        for n in ast.get("inner", []):
            if n.get("kind") == "FunctionDecl":
                fh = []
                walk(n, fh)
                keys = set()
                ptr_array_casts(n, keys)
                views = {}
                slot_views(n, views)
                for h in fh:
                    h[2]["ptrcast"] = h[2].get("key") in keys
                    h[2]["views"] = sorted(views.get(h[2].get("key"), ()))
                hits += fh
        if not hits:
            continue
        tdmap = typedef_records(ast)
        gc, host = layouts(f, "gc", tdmap), layouts(f, "host", tdmap)
        base = None
        for qt, ci, loc in hits:
            fn, lit, mul = ci
            stride = isinstance(ci, Stride) or mul
            if stride and lit >= 0x40 and qt.strip().endswith("*"):
                base = base or base_sizes()
                slack = composite_of(lit, base)
                if slack is not None:
                    bad += 1
                    print("%s:%s: %s(n, 0x%X): COMPOSITE array stride = TaskNode 0x%X + FldEnt 0x%X + 0x%X on the GC; host TaskNode 0x%X + "
                          "FldEnt 0x%X = 0x%X: spell it TASK_NODE_SIZE + sizeof(FldEnt) + 0x%X (FLD_TILE_SUB_SIZE, game/field/map/fld_map.h)" %
                          (f, loc.get("line", "?"), fn, lit, base["gc"]["TaskNode"], base["gc"]["FldEnt"], slack,
                           base["host"]["TaskNode"], base["host"]["FldEnt"],
                           base["host"]["TaskNode"] + base["host"]["FldEnt"] + slack, slack))
                    continue
            if qt == "RAWOFF":
                bad += 1
                print("%s:%s: %s(<block> + 0x%X, ..): out pointer stored at a raw GC byte offset "
                      "(8 bytes on the host; the reader's pointer member moves) -- type the block, "
                      "pass &blk->member" % (f, loc.get("line", "?"), fn, lit))
                continue
            pp = re.match(r"^(.*\S)\s*\*\s*\*$", qt.strip())
            if pp and mul and lit % 4 == 0:
                # an array of POINTERS sized count * (k * 4): 8 per pointer on the host
                bad += 1
                print("%s:%s: %s(.., n * 0x%X) for an array of %s*: %d GC pointer(s) per element, "
                      "use n * %d * sizeof(%s*)" % (f, loc.get("line", "?"), fn, lit, pp.group(1), lit // 4,
                                                   lit // 4, pp.group(1)))
                continue
            if mul and lit % 4 == 0 and qt.strip() == "void *" and loc.get("ptrcast"):
                bad += 1
                print("%s:%s: %s(.., n * 0x%X) into a void* slot used as a pointer array in this "
                      "function: %d GC pointer(s) per element, use n * (%d * sizeof(void*))" %
                      (f, loc.get("line", "?"), fn, lit, lit // 4, lit // 4))
                continue
            if not mul and lit % 4 == 0 and lit >= 8 and (
                    re.match(r"^.*\*\s*\*$", qt.strip()) or (qt.strip() == "void *" and loc.get("ptrcast"))):
                # a GC byte literal into a pointer-array slot (void** / T** or a
                # void* cast to void** here): lit/4 GC pointer slots are lit/4*8 bytes on the host
                bad += 1
                print("%s:%s: %s(.., 0x%X) into a pointer-array slot (%s): holds up to %d GC pointers, "
                      "needs n * sizeof(void*)" % (f, loc.get("line", "?"), fn, lit, qt, lit // 4))
                continue
            if qt.strip() == "void *" and not mul and loc.get("views"):
                # a GC-sized block in a void* slot that is later viewed as a record
                # (r2 = r->w4C): the record is the allocation's real type
                for vt in loc["views"]:
                    if vt in host and host[vt] > lit and gc.get(vt, 0) <= lit:
                        bad += 1
                        print("%s:%s: %s(.., 0x%X) viewed as %s: GC sizeof 0x%X, host 0x%X "
                              "(native pointer member among GC-offset slots? NJPTR it)" %
                              (f, loc.get("line", "?"), fn, lit, vt, gc.get(vt, 0), host[vt]))
                continue
            t = pointee(qt)
            if t and t not in host and lit >= 0x40 and qt.strip().startswith("struct ") and not mul:
                # the pointee has no layout in this TU (forward-declared), so no size check could run
                bad += 1
                print("%s:%s: %s(.., 0x%X) UNCHECKED: pointee %s is incomplete in this TU (look at the TU that defines it; "
                      "a composite stride? a struct with pointers?)" % (f, loc.get("line", "?"), fn, lit, t))
                continue
            if not t or t not in host:
                continue
            if mul:
                if gc.get(t) and lit % gc[t] == 0 and host[t] != gc[t]:
                    bad += 1
                    print("%s:%s: %s(.., n * 0x%X) for %s[]: GC sizeof 0x%X, host 0x%X" %
                          (f, loc.get("line", "?"), fn, lit, t, gc[t], host[t]))
                continue
            if host[t] > lit and gc.get(t, 0) > lit and host[t] != gc[t]:
                # the GC allocates only a PREFIX of the struct (CamSpline: 0x20 of 0x24,
                # the tail never touched); the host struct is wider than the literal AND grew
                bad += 1
                print("%s:%s: %s(.., 0x%X) for %s: partial GC alloc (GC sizeof 0x%X, host 0x%X) -- "
                      "check the tail members that the host layout moved" %
                      (f, loc.get("line", "?"), fn, lit, t, gc[t], host[t]))
                continue
            if host[t] > lit and gc.get(t, 0) <= lit:
                bad += 1
                print("%s:%s: %s(.., 0x%X) for %s: GC sizeof 0x%X, host 0x%X" %
                      (f, loc.get("line", "?"), fn, lit, t, gc.get(t, 0), host[t]))
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
