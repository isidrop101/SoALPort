#!/usr/bin/env python3
"""blockview: two views of ONE runtime block that disagree on a member's host offset or width.

The game spells one block through several TU-local records: a task node as `u8 pad[0x19]` + state byte here and as the real
Task there, an effect job as one type in the spawner and another in the consumer.  On the GameCube every pointer is 4 bytes,
so any view with the right GC offsets works.  On the 64-bit host a view that pads over a pointer slot, or declares it as a u32
(or the reverse), reads and writes the wrong bytes.  allocscan sees only the allocation size; viewcheck needs a canonical
struct or a hand-made --group.  This tool FINDS the pairs.

A pair of views (A, B) of one block is formed from evidence in the AST (x86_64 host, port include path):
  cast      a pointer to record A converted to a pointer to record B (explicit cast, assignment, or a
            call argument whose parameter is B*)
  ret       a function's RESULT viewed as several records in different places (generic allocators mem*/OSAlloc* are skipped)
  slot      a block stored into / read out of a member slot (`task->work`, `->data`, `->job`): function F views slot N as S,
            and a function CB that F passes as a callback (in ANY file) views slot N as T.
            --loose also pairs two views of the same slot name inside one function.
  spawn     `t = SPAWN(CB)`: the spawner's task record against the first parameter type of CB, in any two files.  A slot that
            one or both sides keep untyped (`void* work`) is resolved through the typed reads of that slot name in the
            spawner and the task function only.  --spawn lists only these pairs.
Views reached from a pair through pointer members at one GC offset are paired too ("member-chain": leads, not proof).
Each pair is compared at GC (i386 -malign-double) and host layouts, over the FLATTENED leaf members
(nested structs are expanded, so `TaskHdr hdr` and `u8 pad[0x19]; u8 state` compare byte for byte):
  OFFSET   a leaf of B at GC offset o that A also has as a leaf of equal GC size: host offsets differ
  WIDTH    same host offset, but one side is pointer-wide and the other is not (T* over NJPTR u32)
  PAD      a leaf of B inside a pad / scalar leaf of A (the byte pad over pointer slots): the host offset
           B gives it differs from A's pad start + the distance into the pad
  SPLIT    B names a part of a leaf that is a pointer in A
Both directions are checked.  Exit status 1 when a drift is found.

Limits:
  - it does not prove that two views share ONE block.  A `ret` pair rests on the function name, a `slot` pair on the callback
    link, a `spawn` pair on the spawning function (one that spawns several task kinds pairs them all): read the sites.
  - a drift names the pair, not which side to fix, and not whether both sides read the member.
  - not seen: blocks reached by raw byte offsets ((u8*)p + 0x1C8), through void* parameters or memcpy; tasks started through a
    table or a macro; members whose GC size is unknown (the last leaf of a padded record).
  - allocation SIZE is allocscan's job, SDK structs handed to native APIs are sdkwidth.py's.
A clean run is no proof; the heap checks at run time (SOA_HEAP_CHECK, SOA_MEM_POISON) are the real test.

usage: blockview.py [--root DIR] [--cache DIR] [-j N] [--loose] [--min-drift N] [--only NAME] [--spawn] [-v] FILE.c...
       blockview.py --selftest
  --root DIR   a checkout (or `git worktree add DIR <rev>^`) whose include/ and port/include/ are used
  --cache DIR  per-file extraction cache keyed by file mtime+size (for a sweep over all of src/game)
  -v           also lists the spawn sites with no task view
"""
import argparse
import hashlib
import json
import multiprocessing
import os
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(HERE))
import portsrc  # noqa: E402

LINE = re.compile(r"^\s*(\d+)(?::\d+-\d+)? \|( +)(.*\S)\s*$")
SIZE = re.compile(r"\[sizeof=(\d+)")
UNNAMED = re.compile(r"\(unnamed(?: \w+)? at (.+):(\d+):(\d+)\)")
PTRINT = re.compile(r"^(const )?(uptr|sptr|uintptr_t|intptr_t)$")
GENERIC = re.compile(r"^(mem|OSAlloc|OSFree|malloc|calloc|realloc|bsearch)")
SLOTT = re.compile(r"^(const )?(void|u8|s8|u16|s16|u32|s32|int|long|unsigned int|unsigned long|uptr|sptr)\s*\*?$")


def wide(t):
    return "*" in t or bool(PTRINT.match(t)) or "(*)" in t


# ---------------------------------------------------------------- per-file extraction
def strip(n):
    while n.get("kind") in ("ImplicitCastExpr", "CStyleCastExpr", "ParenExpr"):
        n = n["inner"][0]
    return n


def base_type(qt):
    """'const struct Foo *' -> ('Foo', nstars)"""
    qt = re.sub(r"\bconst\b|\bvolatile\b|\bstruct\b|\bunion\b|\benum\b", "", qt).strip()
    m = re.match(r"^(\w+)\s*((?:\*\s*)*)$", qt)
    if not m:
        return None, 0
    return m.group(1), m.group(2).count("*")


class Ctx:
    def __init__(self, ast, path):
        self.path = os.path.realpath(path)
        self.td = {}        # typedef name -> record key
        self.named = set()  # struct names
        self.alias = {}     # typedef name -> typedef name
        self.line = 0
        self.file = self.path
        recs, cur = {}, [""]
        for n in ast.get("inner", []):
            for loc in (n.get("loc", {}), n.get("loc", {}).get("spellingLoc", {}),
                        n.get("range", {}).get("begin", {}), n.get("range", {}).get("begin", {}).get("spellingLoc", {})):
                if isinstance(loc, dict) and "file" in loc:
                    cur[0] = loc["file"]
            if n.get("kind") == "RecordDecl" and n.get("completeDefinition"):
                loc = n.get("loc", {})
                loc = loc.get("spellingLoc", loc)
                if n.get("name"):
                    recs[n["id"]] = n["name"]
                    self.named.add(n["name"])
                else:
                    recs[n["id"]] = "unnamed:%s:%s:%s" % (os.path.realpath(cur[0]), loc.get("line"), loc.get("col"))
        def find(n):
            if n.get("kind") == "RecordType" and "decl" in n:
                return n["decl"]["id"]
            for c in n.get("inner", []) or []:
                r = find(c) if isinstance(c, dict) else None
                if r:
                    return r
        for n in ast.get("inner", []):
            if n.get("kind") == "TypedefDecl" and n.get("name") and n.get("inner"):
                i0 = n["inner"][0]
                if i0.get("kind") in ("PointerType", "ConstantArrayType", "FunctionProtoType", "BuiltinType"):
                    continue
                if i0.get("kind") == "TypedefType":
                    self.alias[n["name"]] = i0.get("type", {}).get("qualType", "")
                    continue
                rid = find(i0)
                if rid in recs:
                    self.td[n["name"]] = recs[rid]

    def resolve(self, name):
        for _ in range(8):
            if name in self.td:
                return self.td[name]
            if name in self.alias:
                name = self.alias[name]
                continue
            break
        return name if name in self.named else None

    def rec_ptr(self, qt):
        """record key if qt is exactly `Rec *`"""
        b, st = base_type(qt)
        if b is None or st != 1:
            return None
        return self.resolve(b)


def sig_params(ctx, qt):
    """record keys of the parameters of a function type string `ret (A *, B *)` (None where not Rec*)"""
    m = re.match(r"^[^()]*(?:\(\*\))?\s*\((.*)\)\s*$", qt)
    if not m:
        return []
    depth, cur, parts = 0, "", []
    for ch in m.group(1):
        if ch == "(":
            depth += 1
        elif ch == ")":
            depth -= 1
        if ch == "," and depth == 0:
            parts.append(cur)
            cur = ""
        else:
            cur += ch
    parts.append(cur)
    return [ctx.rec_ptr(x) for x in parts]


def track(ctx, n):
    for key in ("loc", "range"):
        v = n.get(key)
        if isinstance(v, dict):
            for c in (v, v.get("begin", {})):
                if not isinstance(c, dict):
                    continue
                c = c.get("expansionLoc", c)  # a macro's spelling is in a header: use where it is used
                if "line" in c:
                    if "file" in c:
                        ctx.file = c["file"]
                    ctx.line = c["line"]


def slot_of(n):
    """('m:name' | 'r:Func') for a slot expression, with a flag for a non-record-pointer slot"""
    n = strip(n)
    if n.get("kind") == "MemberExpr":
        return "m:" + n.get("name", "")
    if n.get("kind") == "CallExpr":
        callee = strip(n["inner"][0])
        name = callee.get("referencedDecl", {}).get("name", "")
        if name and not GENERIC.match(name):
            return "r:" + name
    return None


def spawn_cbs(n):
    """names of the functions passed by reference to the (non-allocator) call `n` (casts stripped)"""
    n = strip(n)
    if n.get("kind") != "CallExpr" or not n.get("inner"):
        return []
    name = strip(n["inner"][0]).get("referencedDecl", {}).get("name", "")
    if not name or GENERIC.match(name):
        return []
    out = []
    for a in n["inner"][1:]:
        a = strip(a)
        if a.get("kind") == "DeclRefExpr" and a.get("referencedDecl", {}).get("kind") == "FunctionDecl":
            out.append(a["referencedDecl"]["name"])
    return out


def walk(ctx, n, fn):
    track(ctx, n)
    k = n.get("kind")
    site = (ctx.file if ctx.file == ctx.path else os.path.basename(ctx.file), ctx.line)
    here = (os.path.basename(ctx.file), ctx.line)
    if k in ("ImplicitCastExpr", "CStyleCastExpr") and n.get("castKind") in ("BitCast", "NoOp") and n.get("inner"):
        a = ctx.rec_ptr(n["inner"][0].get("type", {}).get("qualType", ""))
        b = ctx.rec_ptr(n.get("type", {}).get("qualType", ""))
        if a and b and a != b:
            fn["casts"].append((a, b, here))
    # a typed view of a slot: (T*)x->N, T* v = x->N, x->N = (T*)v
    lhs_t = rhs = None
    if k == "CStyleCastExpr" and n.get("inner"):
        lhs_t, rhs = n.get("type", {}).get("qualType", ""), n["inner"][0]
    elif k == "VarDecl" and n.get("inner"):
        lhs_t, rhs = n.get("type", {}).get("qualType", ""), n["inner"][-1]
    elif k == "BinaryOperator" and n.get("opcode") == "=" and len(n.get("inner", [])) == 2:
        l, r = n["inner"]
        sl = slot_of(l)
        if sl and sl.startswith("m:"):
            rt = ctx.rec_ptr(strip(r).get("type", {}).get("qualType", ""))
            lt = strip(l).get("type", {}).get("qualType", "")
            if rt and not ctx.rec_ptr(lt):
                fn["views"].append((sl, rt, here))
        lhs_t, rhs = l.get("type", {}).get("qualType", ""), r
    if rhs is not None:
        # spawn evidence: `T* t = spawn(CB)` / `t = spawn(CB)` / `(T*)spawn(CB)`
        sp = spawn_cbs(rhs)
        if sp:
            t1 = ctx.rec_ptr(lhs_t)
            if t1:
                for cb in sp:
                    fn["spawns"].append((cb, t1, here))
    if rhs is not None:
        t = ctx.rec_ptr(lhs_t)
        sl = slot_of(rhs)
        if t and sl:
            st = strip(rhs).get("type", {}).get("qualType", "")
            if not ctx.rec_ptr(st) or sl.startswith("r:"):
                fn["views"].append((sl, t, here))
    if k == "CallExpr":
        # ... and a spawn call whose own (prototype) return type is the task record
        t1 = ctx.rec_ptr(n.get("type", {}).get("qualType", ""))
        if t1:
            for cb in spawn_cbs(n) or []:
                fn["spawns"].append((cb, t1, here))
        callee = strip(n["inner"][0])
        rd = callee.get("referencedDecl", {})
        if callee.get("kind") == "DeclRefExpr" and rd.get("kind") == "FunctionDecl":
            ps = sig_params(ctx, rd.get("type", {}).get("qualType", ""))
            if any(ps):
                fn["sigs"].setdefault(rd["name"], ps)
        for a in n["inner"][1:]:
            a = strip(a)
            if a.get("kind") == "DeclRefExpr" and a.get("referencedDecl", {}).get("kind") == "FunctionDecl":
                fn["cbs"].append(a["referencedDecl"]["name"])
    for c in n.get("inner", []) or []:
        if isinstance(c, dict):
            walk(ctx, c, fn)


def leaves(lines):
    """flatten a layout dump body [(off, indent, text)] into leaf members [(path, off, type)]"""
    out = []
    stack = []
    for i, (off, ind, body) in enumerate(lines):
        nxt = lines[i + 1][1] if i + 1 < len(lines) else 0
        toks = body.split()
        name, typ = toks[-1], " ".join(toks[:-1])
        while stack and stack[-1][0] >= ind:
            stack.pop()
        path = ".".join([s[1] for s in stack] + [name])
        if nxt > ind:
            stack.append((ind, name))
        else:
            out.append((path, off, typ))
    return out


def dump_layouts(path, target, forced):
    t = ["-target", "i386-linux-gnu", "-malign-double"] if target == "gc" else ["-target", "x86_64-linux-gnu"]
    wrap = pathlib.Path(os.environ.get("BLOCKVIEW_TMP", "/tmp")) / ("blockview_%d_%s.c" % (os.getpid(), target))
    wrap.write_text('#include "%s"\n' % pathlib.Path(path).resolve() + "".join(
        "enum { __bv_%d = sizeof(%s) };\n" % (i, s) for i, s in enumerate(forced)))
    out = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-fdump-record-layouts-complete"] + t +
                         ["-I", str(pathlib.Path(path).resolve().parent)] + portsrc.game_cflags(ARGS_ROOT) + [str(wrap)],
                         capture_output=True, text=True).stdout
    wrap.unlink()
    recs, cur, body = {}, None, None
    for ln in portsrc.slots_as_int(out).splitlines():
        if ln.startswith("*** Dumping AST Record Layout"):
            cur = None
            continue
        m = LINE.match(ln)
        if m:
            off, ind, txt = int(m.group(1)), len(m.group(2)), m.group(3)
            if ind == 1:
                um = UNNAMED.search(txt)
                key = ("unnamed:%s:%s:%s" % (os.path.realpath(um.group(1)), um.group(2), um.group(3))) if um \
                    else txt.split()[-1]
                cur = None if key in recs else {"lines": [], "size": None}
                if cur is not None:
                    recs[key] = cur
            elif cur is not None:
                cur["lines"].append((off, ind, txt))
            continue
        m = SIZE.search(ln)
        if m and cur is not None and cur["size"] is None:
            cur["size"] = int(m.group(1))
    return {k: {"leaves": leaves(v["lines"]), "size": v["size"]} for k, v in recs.items() if v["size"] is not None}


ARGS_ROOT = ROOT
ARGS_CACHE = None


def extract(path):
    r = subprocess.run(["clang", "-fsyntax-only", "-w", "-Xclang", "-ast-dump=json", "-target", "x86_64-linux-gnu"] +
                       portsrc.game_cflags(ARGS_ROOT) + [str(path)], capture_output=True, text=True)
    try:
        ast = json.loads(portsrc.slots_as_int(r.stdout))
    except Exception:
        return None
    ctx = Ctx(ast, path)
    funcs = {}
    for n in ast.get("inner", []):
        if n.get("kind") != "FunctionDecl" or not any(c.get("kind") == "CompoundStmt" for c in n.get("inner", []) or []):
            continue
        ctx.file = ctx.path
        fn = {"casts": [], "views": [], "cbs": [], "sigs": {}, "spawns": []}
        ps = sig_params(ctx, n.get("type", {}).get("qualType", ""))
        if any(ps):
            fn["sigs"].setdefault(n["name"], ps)
            fn["defs"] = n["name"]
        walk(ctx, n, fn)
        if fn["casts"] or fn["views"] or fn["cbs"] or fn["sigs"] or fn["spawns"]:
            funcs[n["name"]] = fn
    used = set()
    for fn in funcs.values():
        for a, b, _ in fn["casts"]:
            used.update((a, b))
        for _, t, _ in fn["views"]:
            used.add(t)
        for _, t, _ in fn["spawns"]:
            used.add(t)
        for ps in fn["sigs"].values():
            used.update(x for x in ps if x)
    if not used:
        return {"file": str(path), "funcs": funcs, "recs": {}}
    # force layouts of every record we name, then of the records their pointer members point to
    # (2 rounds: the member-chain closure in main() pairs `job->w` with `blk->w4C`)
    byname = {}
    for nm, key in ctx.td.items():
        byname.setdefault(key, nm)
    gc = host = {}
    for rnd in range(3):
        forced = [byname[k] if k in byname else "struct " + k
                  for k in sorted(used) if k in byname or not k.startswith("unnamed:")]
        gc, host = dump_layouts(path, "gc", forced), dump_layouts(path, "host", forced)
        if rnd == 2:
            break
        new = set()
        for k in used:
            if k in gc:
                for _, _, t in gc[k]["leaves"]:
                    pk = ctx.rec_ptr(t)
                    if pk and pk not in used:
                        new.add(pk)
        if not new:
            break
        used |= new
    recs = {}
    for k in used:
        if k in gc and k in host and len(gc[k]["leaves"]) == len(host[k]["leaves"]):
            lv = [list(x) + [ctx.rec_ptr(x[2])] for x in gc[k]["leaves"]]
            recs[k] = {"name": byname.get(k, k), "gc": {"leaves": lv, "size": gc[k]["size"]}, "host": host[k]}
    return {"file": str(path), "funcs": funcs, "recs": recs}


def cached(path):
    cdir = ARGS_CACHE
    if cdir:
        st = os.stat(path)
        h = hashlib.md5(("%s|%d|%d|%s" % (os.path.realpath(path), st.st_mtime_ns, st.st_size, ARGS_ROOT)).encode()).hexdigest()
        cf = pathlib.Path(cdir) / (h + ".json")
        if cf.exists():
            return json.loads(cf.read_text())
    try:
        res = extract(path)
    except Exception as e:  # keep the sweep going
        print("blockview: %s: %s" % (path, e), file=sys.stderr)
        res = None
    if cdir and res is not None:
        pathlib.Path(cdir).mkdir(parents=True, exist_ok=True)
        cf.write_text(json.dumps(res))
    return res


# ---------------------------------------------------------------- comparison
def flat(rec):
    out = []
    g, h = rec["gc"]["leaves"], rec["host"]["leaves"]
    for i, (p, o, t, pt) in enumerate(g):
        end = g[i + 1][1] if i + 1 < len(g) else rec["gc"]["size"]
        out.append({"path": p, "gc": o, "size": end - o, "gtype": t, "host": h[i][1], "htype": h[i][2], "pt": pt})
    return out


def one_way(na, A, nb, B, out):
    for b in B:
        a = next((x for x in A if x["gc"] <= b["gc"] < x["gc"] + max(x["size"], 1)), None)
        if a is None:
            continue
        if a["gc"] == b["gc"]:
            if a["size"] != b["size"]:
                continue
            if a["host"] != b["host"]:
                out.add("OFFSET @GC 0x%X: %s.%s host 0x%X vs %s.%s host 0x%X" % (b["gc"], na, a["path"], a["host"], nb, b["path"], b["host"]))
            elif wide(a["htype"]) != wide(b["htype"]):
                out.add("WIDTH  @GC 0x%X: %s.%s %s vs %s.%s %s" % (b["gc"], na, a["path"], a["htype"], nb, b["path"], b["htype"]))
        elif wide(a["htype"]):
            out.add("SPLIT  @GC 0x%X: %s.%s is a pointer (%s), %s names its part %s" % (b["gc"], na, a["path"], a["htype"], nb, b["path"]))
        else:
            want = a["host"] + (b["gc"] - a["gc"])
            if b["host"] != want:
                out.add("PAD    @GC 0x%X: %s.%s (pad/scalar at host 0x%X, %s) puts it at 0x%X, %s.%s is at host 0x%X"
                        % (b["gc"], na, a["path"], a["host"], a["htype"], want, nb, b["path"], b["host"]))


def compare(ra, rb):
    out = set()
    A, B = flat(ra), flat(rb)
    na, nb = ra["name"], rb["name"]
    one_way(na, A, nb, B, out)
    one_way(nb, B, na, A, out)
    return sorted(out)


_SELFTEST = {
    # the spawner's work view pads over Set {u32 count; T* parts;} that the task declares, so `mtx` / `src` (GC 0x28) sit
    # 8 bytes apart on the host
    "st_sp_bad.c": """#include "types.h"
typedef struct WA { u8 pad00[0x1C]; u8 pad1C[0xC]; void* mtx; s32 w2C; } WA;
typedef struct JA { u8 hdr[0x4C]; WA* work; } JA;
typedef struct TA { u8 hdr[0x24]; JA* job; } TA;
void stTaskBad(TA*);
TA* stSpawn(void (*)(TA*));
void stMakeBad(void) { TA* t = stSpawn(stTaskBad); (void)t; }
""",
    "st_tk_bad.c": """#include "types.h"
typedef struct Part { u8 p[0x3C]; } Part;
typedef struct Set { u32 count; Part* parts; } Set;
typedef struct WT { u8 pad00[0x20]; Set set; void* src; s32 id; } WT;
typedef struct JT { u8 hdr[0x4C]; WT* w; } JT;
typedef struct TT { u8 hdr[0x24]; JT* job; } TT;
void stTaskBad(TT* t) { t->job->w->id = 1; }
""",
    # the spawner reaches the work through an UNTYPED slot (`void* work`) and views it as DbA; the task has it typed as DbT
    "st_db_sp.c": """#include "types.h"
typedef struct PL { u32 n; void* p; } PL;
typedef struct DbA { u8 pad00[0x4C]; PL list; s32 tick; } DbA;
typedef struct JobU { u8 hdr[0x4C]; void* work; } JobU;
typedef struct TskU { u8 hdr[0x24]; JobU* job; } TskU;
void stTaskDb(TskU*);
TskU* stSpawn2(void (*)(TskU*));
void stMakeDb(void) { TskU* t = stSpawn2(stTaskDb); DbA* w = t->job->work; w->list.n = 1; }
""",
    "st_db_tk.c": """#include "types.h"
typedef struct DbT { u8 pad00[0x4C]; s32 w4C; void* draw; u8 pad54[0x78]; s16 tick; } DbT;
typedef struct JobT { u8 hdr[0x4C]; DbT* w; } JobT;
typedef struct TskT { u8 hdr[0x24]; JobT* job; } TskT;
void stTaskDb(TskT* t) { t->job->w->tick = 2; }
""",
    # BOTH sides keep the slots untyped (`void* rec`, then `void* w4C` / `void* w`); the spawner fills 32-bit handles, the task
    # reads native pointers (AW.target / .param)
    "st_mb_sp.c": """#include "types.h"
typedef struct R2 { u8 p[4]; unsigned obj; u8 q[0x2C]; unsigned sub; } R2;
typedef struct RT { u8 a[0x4C]; void* w4C; } RT;
typedef struct TM { u8 hdr[0x24]; void* rec; } TM;
void stTaskMb(TM*);
TM* stSpawn4(void (*)(TM*));
void stMakeMb(void) { TM* t = stSpawn4(stTaskMb); RT* r = t->rec; R2* r2 = r->w4C; r2->obj = 1; }
""",
    "st_mb_tk.c": """#include "types.h"
typedef struct AW { s16 f; u8 p2[2]; void* target; u8 q[0x2C]; void* param; } AW;
typedef struct JT2 { u8 a[0x4C]; void* w; } JT2;
typedef struct TM2 { u8 hdr[0x24]; void* rec; } TM2;
void stTaskMb(TM2* t) { JT2* j = t->rec; AW* w = j->w; w->f = 1; }
""",
    # control: both views declare the same record shape
    "st_ok_sp.c": """#include "types.h"
typedef struct WO { u8 pad00[0x28]; void* mtx; s32 w2C; } WO;
typedef struct JO { u8 hdr[0x4C]; WO* work; } JO;
typedef struct TO { u8 hdr[0x24]; JO* job; } TO;
void stTaskOk(TO*);
TO* stSpawn3(void (*)(TO*));
void stMakeOk(void) { TO* t = stSpawn3(stTaskOk); (void)t; }
""",
    "st_ok_tk.c": """#include "types.h"
typedef struct WP { u8 pad00[0x28]; void* src; s32 id; } WP;
typedef struct JP { u8 hdr[0x4C]; WP* w; } JP;
typedef struct TP { u8 hdr[0x24]; JP* job; } TP;
void stTaskOk(TP* t) { t->job->w->id = 1; }
""",
}


def selftest():
    import tempfile
    d = pathlib.Path(tempfile.mkdtemp(prefix="blockview_st_"))
    for n, src in _SELFTEST.items():
        (d / n).write_text(src)
    r = subprocess.run([sys.executable, str(pathlib.Path(__file__).resolve()), "--spawn", "-j", "1"] + [str(d / n) for n in _SELFTEST],
                       capture_output=True, text=True)
    out = r.stdout
    fail = 0
    for want, label in (("WA ~ WT", "spawner/task work views with a pad over Set.parts"), ("DbA ~ DbT", "untyped `void* work` slot viewed as DbA vs the task's DbT"),
                        ("R2 ~ AW", "both slots untyped (`void* rec`)")):
        if want not in out and want.split(" ~ ")[::-1][0] + " ~ " + want.split(" ~ ")[0] not in out:
            fail += 1
            print("selftest FAIL: %s not reported (%s)" % (want, label))
    if "WO ~ WP" in out or "WP ~ WO" in out:
        fail += 1
        print("selftest FAIL: the control pair (equal views) must be silent")
    for n in _SELFTEST:
        (d / n).unlink()
    d.rmdir()
    print("blockview --selftest: %s" % ("FAIL" if fail else "ok (3 known spawn/task drifts found, 1 control silent)"))
    return 1 if fail else 0


def main():
    global ARGS_ROOT, ARGS_CACHE
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--root", default=str(ROOT))
    ap.add_argument("--cache")
    ap.add_argument("-j", type=int, default=4)
    ap.add_argument("--loose", action="store_true")
    ap.add_argument("--min-drift", type=int, default=1)
    ap.add_argument("--only", action="append", default=[], help="report only pairs naming this record")
    ap.add_argument("--chain", type=int, default=4, help="member-chain rounds (default 4: task -> job -> work -> sub-record)")
    ap.add_argument("--no-chain", action="store_true", help="skip the member-chain closure")
    ap.add_argument("--no-ret", action="store_true")
    ap.add_argument("--spawn", action="store_true", help="list only pairs rooted in spawn evidence (`t = btlTaskSpawn(CB)` -> CB's task view, then job/work chain)")
    ap.add_argument("-v", "--verbose", action="store_true", help="list spawn sites that could not be paired")
    ap.add_argument("--selftest", action="store_true", help="run the built-in spawner / task fixtures")
    ap.add_argument("files", nargs="*")
    a = ap.parse_args()
    if a.selftest:
        sys.exit(selftest())
    ARGS_ROOT, ARGS_CACHE = pathlib.Path(a.root), a.cache
    tmp = pathlib.Path(os.environ.get("BLOCKVIEW_TMP", "/tmp"))
    tmp.mkdir(parents=True, exist_ok=True)
    if a.j > 1:
        with multiprocessing.Pool(a.j) as p:
            sums = p.map(cached, a.files, chunksize=1)
    else:
        sums = [cached(f) for f in a.files]
    sums = [s for s in sums if s]
    fidx = {}  # function name -> [(summary, fn)]
    for s in sums:
        for nm, fn in s["funcs"].items():
            fidx.setdefault(nm, []).append((s, fn))
    spawn_sites, spawn_miss = [], []
    pairs = {}  # (keyA, keyB) -> {"ra","rb","how":set()}

    def add(sa, ka, sb, kb, how, spawn=False, fns=(), spawnfn=None, cbfn=None, sites=()):
        # a SAME-NAME pair of two TUs is a real pair only with spawn evidence (both TUs may use one name for the task record
        # and lay it out differently); the key then carries the file names
        if ka == kb and not (spawn and sa is not sb):
            return
        ra, rb = sa["recs"].get(ka), sb["recs"].get(kb)
        if not ra or not rb:
            return
        if ka == kb or spawn:   # spawn-rooted pairs are per (spawner file, task file): their untyped-slot views are file-local
            key = tuple(sorted(((ra["name"], ka, sa["file"]), (rb["name"], kb, sb["file"]))))
        else:
            key = tuple(sorted(((ra["name"], ka), (rb["name"], kb))))
        e = pairs.setdefault(key, {"ra": ra, "rb": rb, "sa": sa, "sb": sb, "ka": ka, "kb": kb, "how": set(), "spawn": False, "fns": {}, "sites": {}})
        for st in sites:   # (spawner summary, spawner fn, task summary, task fn): the untyped-slot views of a chain are only taken inside ONE site
            e["sites"][(id(st[0]), st[1], id(st[2]), st[3])] = st
        e["how"].add(how)
        e["spawn"] = e["spawn"] or spawn
        if spawn:
            for (fs, fname) in fns:  # the spawner and the task function: their views of an untyped slot are evidence in the chain
                e["fns"][(id(fs), fname)] = (fs, fname)
        return e

    for s in sums:
        for nm, fn in s["funcs"].items():
            for ka, kb, (f, ln) in fn["casts"]:
                add(s, ka, s, kb, "cast %s:%d %s()" % (f, ln, nm))
            byslot = {}
            for sl, t, (f, ln) in fn["views"]:
                byslot.setdefault(sl, {}).setdefault(t, (f, ln))
            for cb in set(fn["cbs"]):
                for (s2, fn2) in fidx.get(cb, []):
                    for sl, t, (f2, ln2) in fn2["views"]:
                        for t0, (f, ln) in byslot.get(sl, {}).items():
                            if sl.startswith("m:"):
                                add(s, t0, s2, t, "slot %s: %s:%d %s() -> callback %s:%d %s()" % (sl[2:], f, ln, nm, f2, ln2, cb))
            for cb, t1, (f, ln) in sorted(set(map(tuple, fn["spawns"]))):
                spawn_sites.append((f, ln, nm, cb))
                ok = False
                for (s2, fn2) in fidx.get(cb, []):
                    if fn2.get("defs") != cb:
                        continue
                    ps = fn2["sigs"].get(cb) or []
                    if ps and ps[0]:
                        ok = True
                        add(s, t1, s2, ps[0], "spawn %s:%d %s() -> task %s() view" % (f, ln, nm, cb), spawn=True,
                            fns=((s, nm), (s2, cb)), sites=((s, nm, s2, cb),))
                if not ok:
                    spawn_miss.append("%s:%d %s() spawns %s: no definition with a record first parameter" % (f, ln, nm, cb))
            if a.loose:
                for sl, d in byslot.items():
                    if sl.startswith("m:") and len(d) > 1:
                        ks = sorted(d)
                        for i in range(len(ks)):
                            for j in range(i + 1, len(ks)):
                                add(s, ks[i], s, ks[j], "same-fn slot %s in %s()" % (sl[2:], nm))
    sigs = {}  # function name -> param index -> {rec key: (summary, def?)}
    for s in sums:
        for nm, fn in s["funcs"].items():
            for fname, ps in fn["sigs"].items():
                for i, k in enumerate(ps):
                    if k:
                        sigs.setdefault(fname, {}).setdefault(i, {}).setdefault(k, (s, fn.get("defs") == fname))
    for fname, byi in sigs.items():
        for i, d in byi.items():
            items = sorted(d.items())
            for x in range(len(items)):
                for y in range(x + 1, len(items)):
                    (ka, (sa, da)), (kb, (sb, db)) = items[x], items[y]
                    add(sa, ka, sb, kb, "prototype %s() param %d: %s (%s) vs %s (%s)" % (
                        fname, i, sa["recs"].get(ka, {}).get("name", ka), "def" if da else "decl",
                        sb["recs"].get(kb, {}).get("name", kb), "def" if db else "decl"))
    if not a.no_ret:
        rets = {}
        for s in sums:
            for nm, fn in s["funcs"].items():
                for sl, t, (f, ln) in fn["views"]:
                    if sl.startswith("r:"):
                        rets.setdefault(sl, {}).setdefault((t, id(s)), (s, f, ln, nm))
        for sl, d in rets.items():
            items = list(d.items())
            for i in range(len(items)):
                for j in range(i + 1, len(items)):
                    (ta, _), (sa, fa, la, na_) = items[i]
                    (tb, _), (sb, fb, lb, nb_) = items[j]
                    add(sa, ta, sb, tb, "ret %s(): %s:%d %s() vs %s:%d %s()" % (sl[2:], fa, la, na_, fb, lb, nb_))
    # member chain: for a pair (A, B), leaves at one GC offset whose pointees are different records are views of one block
    # too, and so is a typed pointee against a record that some function reads out of a same-named untyped slot.
    slotviews = {}
    for s in sums:
        for nm, fn in s["funcs"].items():
            for sl, t, _ in fn["views"]:
                if sl.startswith("m:"):
                    slotviews.setdefault(sl[2:], []).append((s, t))
    seen_chain = set()
    for _ in range(0 if a.no_chain else a.chain):
        for key, e in list(pairs.items()):
            if (key, e["spawn"]) in seen_chain:
                continue
            seen_chain.add((key, e["spawn"]))
            A, B = flat(e["ra"]), flat(e["rb"])
            bo = {}
            for b in B:
                bo.setdefault(b["gc"], b)
            for x in A:
                y = bo.get(x["gc"])
                if y is None or x["size"] != y["size"]:
                    continue
                via = "member %s.%s ~ %s.%s @GC 0x%X of %s ~ %s" % (e["ra"]["name"], x["path"], e["rb"]["name"], y["path"],
                                                                 x["gc"], e["ra"]["name"], e["rb"]["name"])
                if x["pt"] and y["pt"]:
                    add(e["sa"], x["pt"], e["sb"], y["pt"], via, spawn=e["spawn"], fns=e["fns"].values(), sites=e["sites"].values())
                if e["spawn"] and not x["pt"] and not y["pt"] and SLOTT.match(x["htype"].replace("const ", "").strip()) \
                        and SLOTT.match(y["htype"].replace("const ", "").strip()) and wide(x["htype"]) and wide(y["htype"]):
                    # BOTH sides keep the slot untyped (`void* rec` in the spawner's and in the task's record): the spawner's own
                    # typed reads of its slot (`R* r = t->rec`) against the task function's
                    sx_, sy_ = x["path"].split(".")[-1], y["path"].split(".")[-1]
                    for (fa_s, fa_n, fb_s, fb_n) in list(e["sites"].values()):
                        if not (fa_s is e["sa"] and fb_s is e["sb"]):
                            continue
                        va = [t for sl, t, _ in fa_s["funcs"][fa_n]["views"] if sl == "m:" + sx_]
                        vb = [t for sl, t, _ in fb_s["funcs"][fb_n]["views"] if sl == "m:" + sy_]
                        for ta in va:
                            for tb in vb:
                                add(fa_s, ta, fb_s, tb, via + " (both slots untyped: %s / %s views in %s() / %s())" % (sx_, sy_, fa_n, fb_n),
                                    spawn=True, fns=e["fns"].values(), sites=[(fa_s, fa_n, fb_s, fb_n)])
                for u, v, su, sv in ((x, y, e["sa"], e["sb"]), (y, x, e["sb"], e["sa"])):
                    if e["spawn"] and u["pt"] and not v["pt"] and SLOTT.match(v["htype"].replace("const ", "").strip()):
                        # the other side keeps this slot untyped (`void* work`): the spawner's and the task's own views of
                        # the slot (`DebrisWork* w = job->work`) are the types the block is read through
                        sn = v["path"].split(".")[-1]
                        for (fs, fname) in list(e["fns"].values()):
                            for sl, t, (vf, vl) in fs["funcs"][fname]["views"]:
                                if sl == "m:" + sn:
                                    add(su, u["pt"], fs, t, via + " (spawn-fn view of slot %s: %s:%d %s())" % (sn, vf, vl, fname),
                                        spawn=True, fns=e["fns"].values(), sites=e["sites"].values())
                    if u["pt"] and not v["pt"] and SLOTT.match(v["htype"].replace("const ", "").strip()):
                        for s2, t in slotviews.get(v["path"].split(".")[-1], []):
                            if s2 is not sv:
                                continue  # the slot name is only evidence inside the TU that declares the view
                            add(su, u["pt"], s2, t, via + " (slot " + v["path"].split(".")[-1] + ")")
    bad = 0
    rows = []
    for key, e in pairs.items():
        if a.only and not any(o in (e["ra"]["name"], e["rb"]["name"]) for o in a.only):
            continue
        if a.spawn and not e["spawn"]:
            continue
        d = compare(e["ra"], e["rb"])
        if len(d) < a.min_drift:
            continue
        direct = any(not h.startswith("member ") for h in e["how"])
        rows.append((not direct, -len(d), key, e, d, direct))
    rows.sort(key=lambda r: r[:3])
    for _, _, key, e, d, direct in rows:
        bad += 1
        print("%s ~ %s: DRIFT (%d) [%s]" % (e["ra"]["name"], e["rb"]["name"], len(d), ("direct" if direct else "member-chain") + (" spawn" if e["spawn"] else "")))
        for h in sorted(e["how"])[:4]:
            print("    via " + h)
        if len(e["how"]) > 4:
            print("    via ... %d more" % (len(e["how"]) - 4))
        for x in d[:8]:
            print("    " + x)
        if len(d) > 8:
            print("    ... %d more" % (len(d) - 8))
    print("blockview: %d file(s), %d candidate pair(s), %d drifting" % (len(sums), len(pairs), bad), file=sys.stderr)
    nsp = sum(1 for e in pairs.values() if e["spawn"])
    print("blockview: %d spawn site(s), %d paired with a task view, %d spawn-rooted pair(s) compared (spawn + job/work chain)"
          % (len(spawn_sites), len(spawn_sites) - len(spawn_miss), nsp), file=sys.stderr)
    if a.verbose:
        for m in spawn_miss:
            print("blockview: unpaired " + m, file=sys.stderr)
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
