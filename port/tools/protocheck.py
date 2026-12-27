#!/usr/bin/env python3
"""protocheck.py -- f32/f64 prototype mismatches across TUs.

    python3 port/tools/protocheck.py          list conflicts, exit 1 if any
    python3 port/tools/protocheck.py --void   also: void definitions another TU declares non-void
    python3 port/tools/protocheck.py --count  print the two counts
    python3 port/tools/protocheck.py --ptr    pointer-vs-integer parameter/return conflicts
    python3 port/tools/protocheck.py --intparam [--callers]
                                              definitions whose INTEGER parameter is used as a pointer
    python3 port/tools/protocheck.py --narrow     a definition's 8/16-bit integer parameter declared as another
                                              integer type in another TU: x86-64 callees trust the caller's extension
    python3 port/tools/protocheck.py --structptr
                                              one function, two struct types at the same pointer parameter, the two
                                              records disagreeing about a POINTER slot at one GC offset

WHY.  On the GameCube an f32 and an f64 argument (or return value) travel in the same FPR, so a caller that declares
`f32 sysSqrt(f32)` while the definition is `f32 sysSqrt(f64 x)` compiles to correct code.  On x86-64 the caller puts a
single-precision float in xmm0 and the callee reads the whole register as a double: garbage.  hostcheck.py does not see this
(each TU is self-consistent), so this tool compares every declaration and definition of the PC build's C (src/game,
src/ninja, include, port/override in place of its src file) and reports any function whose declarations disagree f32-vs-f64
at the same parameter position or in the return type.

FIX RULE.  The definition is the truth: change the callers' prototypes to it.  When a caller passes an int expression,
`(f32)expr` at the call keeps mwcc's single-precision convert (sbPathAimNode).  The decomp has to stay byte-identical.

LIMITS.  It is a regex scan, not a compiler: a float typedef other than f32/f64/float/double, a macro, a function pointer
type or a K&R definition is invisible; so are struct-by-value and variadic calls.

--ptr        pointer vs integer at one position.  A parameter spelled through a typedef (pointer typedefs, enums, structs by
             value) is never flagged, and a pointer that ALL declarations call an integer is not seen.
--intparam   a DEFINITION parameter spelled s32/u32/int/... that the body casts to a pointer (`(T*)p`, `(T *)(p + n)`).
             Right on the GC, wrong on the host for a stack or heap address above 4 GB.  STACK-ARG = parameter index >= 6, passed
             on the stack: a caller that stores 32 bits leaves the upper half of the 8-byte slot garbage.  With
             --callers the call sites that pass `&local` / a local array are listed: these break.  A row is not always a bug
             (a static pointer below 4 GB survives), and a pointer that goes through a local, a union, a macro such as
             NJP or another callee is not seen.
--structptr  a (function, parameter) whose declarations name two different records that disagree about a native pointer
             vs a 32-bit slot at one GC offset: every member after it moves on the host.  Read both views.  It sees only records with
             `/* 0xNN */ type name;` member comments, first-level members only, no pointer typedefs, and no callee that
             casts a `void*` argument itself.
"""
import argparse
import collections
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
GLOBS = ["src/game/**/*.c", "src/ninja/**/*.c", "include/**/*.h", "port/override/**/*.c"]
SKIP = ("src/musyx/",)
DECL = re.compile(r"(?:^|\n)\s*(?:extern\s+|static\s+|inline\s+)*([A-Za-z_][\w\s\*]*?)\b([A-Za-z_]\w*)\s*\(([^()]*)\)\s*(;|\{)")
FP = {"f32": "f32", "float": "f32", "f64": "f64", "double": "f64"}
KEYWORDS = {"if", "while", "for", "switch", "return", "sizeof"}


def klass(t):
    t = t.strip()
    if not t or t == "void":
        return None
    if "*" in t or "[" in t:
        return "-"
    words = [w for w in re.findall(r"\w+", t) if w not in ("const", "volatile", "register", "struct")]
    return FP.get(words[0], "-") if words else "-"


def param_type(p):
    p = p.strip()
    if p == "...":
        return p
    # drop a trailing parameter name
    if re.search(r"[\w\*\]]\s+[A-Za-z_]\w*$", p) or re.search(r"\*\s*[A-Za-z_]\w*$", p):
        p = re.sub(r"\b[A-Za-z_]\w*\s*$", "", p)
    return klass(p) or "-"


def scan():
    decls = collections.defaultdict(lambda: collections.defaultdict(list))
    for g in GLOBS:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue  # the PC build compiles the override instead
            s = f.read_text(errors="replace")
            s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in DECL.finditer(s):
                ret, name, params, _ = m.groups()
                if name in KEYWORDS or re.search(r"\b(return|else|case|typedef)\b", ret):
                    continue
                ps = params.split(",")
                sig = () if len(ps) == 1 and ps[0].strip() in ("", "void") else tuple(param_type(p) for p in ps)
                rw = ret.split()
                if rw and rw[-1] == "void" and "*" not in ret:
                    r = "void"
                else:
                    r = (klass(rw[-1]) if rw else "-") or "-"
                decls[name][(r, sig)].append(rel + ("{" if m.group(4) == "{" else ""))
    return decls


def conflicts(decls):
    out = []
    for name, sigs in sorted(decls.items()):
        keys = list(sigs)
        bad = False
        for a in keys:
            for b in keys:
                if {a[0], b[0]} == {"f32", "f64"}:
                    bad = True
                if len(a[1]) == len(b[1]) and any({x, y} == {"f32", "f64"} for x, y in zip(a[1], b[1])):
                    bad = True
        if bad:
            out.append((name, sigs))
    return out


INTS = {"s8", "u8", "s16", "u16", "s32", "u32", "int", "short", "long", "char", "unsigned", "signed", "s64", "u64", "BOOL",
        "bool", "size_t", "uptr", "sptr"}


def pclass(t):
    """P pointer/array, I integer scalar (<= 4 bytes on the GC), F float, o anything else (typedef'd
    struct/pointer/enum names it cannot resolve: never flagged)."""
    t = t.strip()
    if "*" in t or "[" in t:
        return "P"
    words = [w for w in re.findall(r"\w+", t) if w not in ("const", "volatile", "register", "struct", "unsigned", "signed")]
    if not words:
        return "I"
    if words[0] in FP:
        return "F"
    return "I" if words[0] in INTS else "o"


def same_fp_shape(a, b):
    """Positions are comparable only when both signatures put their floats at the same places: integer
    and float arguments are assigned to separate register files (GC r3../f1.., SysV rdi../xmm0..), so
    `(void*, f32, s16)` and `(void*, s16, f32)` are the SAME call."""
    return [x == "F" for x in a] == [x == "F" for x in b]


def ptr_conflicts():
    """Functions whose declarations/definition disagree pointer-vs-integer at one parameter
    position (or in the return type).  On the host a callee that takes an `s32` sees the low 32 bits of a
    64-bit address."""
    decls = collections.defaultdict(lambda: collections.defaultdict(list))
    for g in GLOBS:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue
            s = f.read_text(errors="replace")
            s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in DECL.finditer(s):
                ret, name, params, kind = m.groups()
                if name in KEYWORDS or re.search(r"\b(return|else|case|typedef)\b", ret):
                    continue
                ps = [x for x in params.split(",")]
                if len(ps) == 1 and ps[0].strip() in ("", "void"):
                    sig = ()
                else:
                    sig = []
                    for q in ps:
                        q = q.strip()
                        if q == "..." or "(" in q:
                            sig.append("o")
                            continue
                        if re.search(r"[\w\*\]]\s+[A-Za-z_]\w*(\s*\[[^\]]*\])*$", q) or re.search(r"\*\s*[A-Za-z_]\w*$", q):
                            q = re.sub(r"\b[A-Za-z_]\w*\s*(\[[^\]]*\]\s*)*$", lambda mm: "[]" if "[" in mm.group(0) else "", q)
                        sig.append(pclass(q))
                    sig = tuple(sig)
                rw = ret.split()
                r = "v" if (rw and rw[-1] == "void" and "*" not in ret) else (pclass(" ".join(rw)) if rw else "o")
                decls[name][(r, sig)].append(rel + ("{" if kind == "{" else ""))
    out = []
    for name, sigs in sorted(decls.items()):
        keys = list(sigs)
        flag = []
        for a in keys:
            for b in keys:
                if a < b:
                    if {a[0], b[0]} == {"P", "I"}:
                        flag.append("return")
                    if len(a[1]) == len(b[1]) and same_fp_shape(a[1], b[1]):
                        for i, (x, y) in enumerate(zip(a[1], b[1])):
                            if {x, y} == {"P", "I"}:
                                flag.append(f"arg{i}")
        if flag:
            out.append((name, sorted(set(flag)), sigs))
    return out


def split_args(text, i):
    """text[i] == '(' -> list of top-level argument strings, end index."""
    depth, cur, args = 0, [], []
    j = i
    while j < len(text):
        c = text[j]
        if c in "([{":
            depth += 1
            if depth > 1:
                cur.append(c)
        elif c in ")]}":
            depth -= 1
            if depth == 0:
                args.append("".join(cur).strip())
                return args, j
            cur.append(c)
        elif c == "," and depth == 1:
            args.append("".join(cur).strip())
            cur = []
        else:
            cur.append(c)
        j += 1
    return args, j


def stack_callers(pc, want=None):
    """For each function whose DEFINITION takes an integer where another prototype says pointer
    (TRUNC), find the call sites that pass a STACK address (`&local`, `&local.f`, a local array)
    at that position.  A static/heap address below 4 GB survives the truncation (MEM1_BASE = 0,
    non-PIE image); a stack address does not -- so these are the sites that break today."""
    if want is None:
        want = {}
    for name, flag, sigs in (pc if want == {} else []):
        for (r, sig), files in sigs.items():
            if any(f.endswith("{") for f in files):
                for i, t in enumerate(sig):
                    if t == "I" and any(s2[i:i + 1] == ("P",) for (r2, s2) in sigs if len(s2) == len(sig)):
                        want.setdefault(name, set()).add(i)
    if not want:
        print("protocheck --callers: nothing to scan", file=sys.stderr)
        return 0
    rx = re.compile(r"(?<![\w.>])(" + "|".join(sorted(want)) + r")\s*\(")
    n = 0
    for g in GLOBS[:2]:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue
            s = f.read_text(errors="replace")
            s = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in rx.finditer(s):
                name = m.group(1)
                args, _ = split_args(s, m.end() - 1)
                fstart = max(s.rfind("\n{", 0, m.start()), s.rfind("\n}", 0, m.start()))
                body = s[fstart:m.start()]
                for i in sorted(want[name]):
                    if i >= len(args):
                        continue
                    a_ = args[i]
                    mm = re.match(r"&\s*\(?\s*([A-Za-z_]\w*)", a_) or re.match(r"([A-Za-z_]\w*)$", a_)
                    if not mm:
                        continue
                    ident = mm.group(1)
                    amp = a_.startswith("&")
                    pat = r"\b(?:[A-Za-z_]\w*)\s+\**\s*" + ident + (r"\s*[;,=\[)]" if True else "")
                    dm = re.search(pat, body)
                    if not dm or re.search(r"\bextern\b[^;]*\b" + ident + r"\b", s[:m.start()]):
                        continue
                    if not amp and not re.search(r"\b" + ident + r"\s*\[", body):
                        continue            # a bare local that is not an array: its value, not its address
                    if amp and re.search(r"\*\s*" + ident + r"\s*[;=,)]", body) and not re.search(r"\b" + ident + r"\s*(\[|;)", body):
                        pass
                    line = s.count("\n", 0, m.start()) + 1
                    n += 1
                    print(f"STACK {name} arg{i} {rel}:{line}  {a_[:50]}")
    print(f"protocheck --ptr --callers: {n} call site(s) pass a stack address to an integer parameter", file=sys.stderr)
    return 1 if n else 0


DEFN = re.compile(r"(?:^|\n)[ \t]*(?:static\s+|inline\s+)*([A-Za-z_][\w \t\*]*?)\b([A-Za-z_]\w*)\s*\(([^()]*)\)\s*\{")


def body_of(s, i):
    """s[i] == '{' -> index one past the matching '}'"""
    depth = 0
    for j in range(i, len(s)):
        if s[j] == "{":
            depth += 1
        elif s[j] == "}":
            depth -= 1
            if depth == 0:
                return j + 1
    return len(s)


def int_params():
    """(name, idx, pname, ptype, file, line, stack) for every definition INTEGER parameter the body casts to a pointer."""
    out = []
    for g in GLOBS[:2] + GLOBS[3:]:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue
            s = f.read_text(errors="replace")
            s = re.sub(r"/\*.*?\*/", lambda m: re.sub(r"[^\n]", " ", m.group(0)), s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in DEFN.finditer(s):
                ret, name, params = m.groups()
                if name in KEYWORDS or re.search(r"\b(return|else|case|typedef|struct\s*$)\b", ret):
                    continue
                end = body_of(s, m.end() - 1)
                body = s[m.end():end]
                ps = [q.strip() for q in params.split(",")]
                if ps == [""] or ps == ["void"]:
                    continue
                for i, q in enumerate(ps):
                    mm = re.match(r"^(.*?)\b([A-Za-z_]\w*)$", q)
                    if not mm or "(" in q or "*" in mm.group(1) or "[" in q or pclass(mm.group(1)) != "I":
                        continue
                    ptype, pn = mm.group(1).strip(), mm.group(2)
                    if not re.search(r"\(\s*(?:const\s+|volatile\s+|struct\s+)*[A-Za-z_]\w*(?:\s+\w+)*\s*\*+\s*\)\s*\(?\s*" + pn + r"\b(?!\s*\[)", body):
                        continue
                    out.append((name, i, pn, ptype, rel, s.count("\n", 0, m.start(2)) + 1, i >= 6))
    return out


REC = re.compile(r"(?:typedef\s+)?struct\s*(\w+)?\s*\{([^{}]*)\}\s*(\w+)?\s*;")
MEMB = re.compile(r"/\*\s*0x([0-9A-Fa-f]+)\s*\*/\s*([^;/]*?)\b([A-Za-z_]\w*)\s*(\[[^\]]*\])?\s*;")


def struct_ptr_views():
    """(function, param index) -> {(file, record name): {GC offset: 'P' | 'I'}} for every parameter spelled `Record*`
    where Record is a struct this file defines with `/* 0xNN */ type name;` member comments.  'P' = a native `T*`
    member (4 bytes on the GC, 8 on the host), 'I' = anything else (including NJPTR(T), which is a 32-bit slot)."""
    out = collections.defaultdict(dict)
    for g in GLOBS:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue
            s = f.read_text(errors="replace")
            recs = {}
            for m in REC.finditer(s):
                names = [n for n in (m.group(1), m.group(3)) if n]
                offs = {}
                for mm in MEMB.finditer(m.group(2)):
                    t = mm.group(2)
                    offs[int(mm.group(1), 16)] = "P" if ("*" in t and "NJPTR" not in t) else "I"
                if offs:
                    for n in names:
                        recs[n] = offs
            s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in DECL.finditer(s):
                ret, name, params, kind = m.groups()
                if name in KEYWORDS or re.search(r"\b(return|else|case|typedef)\b", ret):
                    continue
                for i, q in enumerate(params.split(",")):
                    mm = re.match(r"^\s*(?:const\s+)?(?:struct\s+)?(\w+)\s*\*\s*\w*\s*$", q)
                    if mm and mm.group(1) in recs:
                        out[(name, i)][(rel, mm.group(1))] = recs[mm.group(1)]
    return out


def struct_ptr_conflicts():
    rows = []
    for (name, i), views in sorted(struct_ptr_views().items()):
        keys = list(views)
        for a in range(len(keys)):
            for b in range(a + 1, len(keys)):
                va, vb = views[keys[a]], views[keys[b]]
                diff = sorted(o for o in set(va) & set(vb) if va[o] != vb[o])
                # the slots both records name at one GC offset but disagree on pointer-ness
                if diff and keys[a][1] != keys[b][1]:
                    rows.append((name, i, keys[a], keys[b], diff))
    return rows


INTW = {"u8": "u8", "unsigned char": "u8", "uchar": "u8", "s8": "s8", "signed char": "s8", "char": "s8", "u16": "u16",
        "unsigned short": "u16", "ushort": "u16", "s16": "s16", "short": "s16", "s32": "s32", "int": "s32", "long": "s32",
        "u32": "u32", "unsigned": "u32", "unsigned int": "u32", "unsigned long": "u32", "bool": "s32"}


def narrow_type(p):
    """canonical integer type of one parameter text ('u16 yaw' -> 'u16'), or None (pointer / float / struct / unknown)"""
    p = p.strip()
    if not p or p == "..." or "*" in p or "[" in p or "(" in p:
        return None
    p = re.sub(r"\b(const|volatile|register)\b", " ", p)
    words = p.split()
    if len(words) >= 2 and words[-1] not in ("char", "short", "int", "long", "unsigned", "signed") and words[-1] not in INTW:
        words = words[:-1]          # drop the parameter name
    elif len(words) >= 2 and words[-1] in INTW and " ".join(words[:-1]) in INTW:
        words = words[:-1]          # `unsigned x`: x is a name that happens to be... not an integer keyword
    return INTW.get(" ".join(words))


def narrow_conflicts():
    """(name, pos, def_type, def_file, other_type, [files]) where a DEFINITION takes a NARROW integer (8/16 bit) at one
    position and another declaration of the same function declares a different integer type there (size or signedness).
    On x86-64 clang compiles the callee assuming the CALLER already sign/zero-extended an 8/16-bit parameter to 32 bits
    according to the callee's own type; a caller whose prototype says s32 for a `u16` parameter passes 0xFFFFC000 for
    -16384 and the callee reads that as a corrupt u16 (sbGunArcMark(.., u16 yaw) called with a negative angle)."""
    info = collections.defaultdict(list)
    for g in GLOBS:
        for f in sorted(soapaths.glob(g)):
            rel = soapaths.rel(f)
            if rel.startswith(SKIP):
                continue
            if rel.startswith("src/") and (soapaths.PORT / "override" / rel[4:]).exists():
                continue
            s = f.read_text(errors="replace")
            s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
            s = re.sub(r"//[^\n]*", "", s)
            for m in DECL.finditer(s):
                ret, name, params, kind = m.groups()
                if name in KEYWORDS or re.search(r"\b(return|else|case|typedef)\b", ret):
                    continue
                ps = params.split(",")
                if len(ps) == 1 and ps[0].strip() in ("", "void"):
                    continue
                info[name].append((kind == "{", rel, [narrow_type(q) for q in ps]))
    out = []
    for name, rows in sorted(info.items()):
        for isdef, dfile, dts in rows:
            if not isdef:
                continue
            for pos, dt in enumerate(dts):
                if dt not in ("u8", "s8", "u16", "s16"):
                    continue
                other = collections.defaultdict(list)
                for isdef2, f2, ts in rows:
                    if len(ts) == len(dts) and ts[pos] is not None and ts[pos] != dt:
                        other[ts[pos]].append(f2)
                for t2, fs in other.items():
                    out.append((name, pos, dt, dfile, t2, fs))
    return out


def void_conflicts(decls):
    """Functions DEFINED returning void that another TU declares with a result.
    On GC the caller reads whatever r3/f1 holds (often the right value: a `void` body that never
    clobbers r3 returns its first argument or a callee's result); on x86-64 rax is garbage."""
    out = []
    for name, sigs in sorted(decls.items()):
        defs = [k for k, fs in sigs.items() if any(f.endswith("{") for f in fs)]
        if not defs or any(k[0] != "void" for k in defs):
            continue
        users = {k: fs for k, fs in sigs.items() if k[0] != "void"}
        if users:
            out.append((name, sigs))
    return out


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--count", action="store_true")
    ap.add_argument("--ptr", action="store_true", help="pointer-vs-integer parameter conflicts")
    ap.add_argument("--brief", action="store_true", help="with --ptr: one line per disagreement with a DEFINITION")
    ap.add_argument("--callers", action="store_true",
                    help="with --ptr: TRUNC rows whose CALL SITES pass a stack address (&local / local array) (the real hazard)")
    ap.add_argument("--intparam", action="store_true",
                    help="definitions whose integer parameter the body casts to a pointer; with --callers also the stack-address call sites")
    ap.add_argument("--structptr", action="store_true",
                    help="one function, two differently named struct types at one pointer parameter, disagreeing about a pointer slot")
    ap.add_argument("--narrow", action="store_true",
                    help="a definition's 8/16-bit integer parameter declared as another integer type elsewhere")
    ap.add_argument("--risky", action="store_true", help="with --narrow: only opposite-signedness disagreements (a negative value into a u8/u16 parameter, a >127 / >32767 one into an s8/s16)")
    ap.add_argument("--void", action="store_true",
                    help="also list void definitions declared non-void elsewhere")
    a = ap.parse_args()
    if a.narrow:
        rows = narrow_conflicts()
        if a.risky:   # opposite signedness: a value that is in range for one is out of range for the other
            rows = [r for r in rows if r[2][0] != r[4][0]]
        for name, pos, dt, dfile, t2, fs in rows:
            print(f"{name} arg{pos}: def {dt} ({dfile}) vs {t2} in {len(fs)} file(s): {', '.join(fs[:3])}")
        print(f"protocheck --narrow: {len(rows)} narrow-integer parameter disagreement(s)", file=sys.stderr)
        return 1 if rows else 0
    if a.structptr:
        rows = struct_ptr_conflicts()
        for name, i, ka, kb, diff in rows:
            print(f"{name} arg{i}: {ka[1]} ({ka[0]}) vs {kb[1]} ({kb[0]}): pointer-ness differs at GC +" + ", +".join(hex(o) for o in diff))
        print(f"protocheck --structptr: {len(rows)} (function, argument) pair(s) where two record views disagree about a pointer slot",
              file=sys.stderr)
        return 1 if rows else 0
    if a.intparam:
        rows = int_params()
        want = {}
        for name, i, pn, ptype, rel, line, stack in rows:
            if a.callers:
                want.setdefault(name, set()).add(i)
            else:
                print(f"{'STACK-ARG ' if stack else 'INT-PTR   '}{name} arg{i} {ptype} {pn}  {rel}:{line}")
        if a.callers:
            return stack_callers(None, want)
        print(f"protocheck --intparam: {len(rows)} integer parameter(s) cast to a pointer in their definition "
              f"({sum(1 for r in rows if r[6])} STACK-ARG)", file=sys.stderr)
        return 1 if rows else 0
    if a.ptr:
        pc = ptr_conflicts()
        if a.brief:
            # one line per (function, position) that the DEFINITION disagrees with: TRUNC = the body
            # takes an integer where callers' prototypes pass a pointer (the callee sees 32 bits of a
            # 64-bit address: breaks for stack addresses); WIDEN = the body takes a pointer where
            # callers' prototypes pass an integer (the high half of the register is not defined).
            n = 0
            for name, flag, sigs in pc:
                for (r, sig), files in sigs.items():
                    if not any(f.endswith("{") for f in files):
                        continue
                    pos = [("ret", r)] + [(f"arg{i}", t) for i, t in enumerate(sig)]
                    for k, (pn, t) in enumerate(pos):
                        for (r2, sig2), files2 in sigs.items():
                            if (r2, sig2) == (r, sig) or (k and (len(sig2) != len(sig) or not same_fp_shape(sig, sig2))):
                                continue
                            t2 = r2 if k == 0 else sig2[k - 1]
                            if {t, t2} == {"P", "I"}:
                                n += 1
                                d = [f for f in files if f.endswith("{")][0].rstrip("{")
                                stk = " STACK-ARG" if pn.startswith("arg") and int(pn[3:]) >= 6 else ""
                                print(f"{'TRUNC' if t == 'I' else 'WIDEN'} {name} {pn}{stk} def:{t} {d} vs {t2}: "
                                      f"{len(files2)} decl(s) {files2[0]}")
            print(f"protocheck --ptr: {n} definition/declaration disagreements", file=sys.stderr)
            return 1 if n else 0
        if a.callers:
            return stack_callers(pc)
        for name, flag, sigs in pc:
            print(name, "[" + ",".join(flag) + "]")
            for (r, sig), files in sigs.items():
                print(f"    ret {r} ({', '.join(sig)})  {len(files)} file(s): {', '.join(files[:4])}")
        print(f"protocheck --ptr: {len(pc)} function(s) with a pointer-vs-integer prototype conflict", file=sys.stderr)
        return 1 if pc else 0
    d = scan()
    c = conflicts(d)
    v = void_conflicts(d) if a.void else []
    if a.count:
        print(len(c), len(v))
        return 0
    for name, sigs in v:
        print("VOID-DEF", name)
        for (r, sig), files in sigs.items():
            print(f"    ret {r:4} ({', '.join(sig)})  {len(files)} file(s): {', '.join(files[:4])}")
    if a.void:
        print(f"protocheck: {len(v)} void definition(s) declared with a result elsewhere", file=sys.stderr)
    for name, sigs in c:
        print(name)
        for (r, sig), files in sigs.items():
            print(f"    ret {r:3} ({', '.join(sig)})  {len(files)} file(s): {', '.join(files[:4])}")
    print(f"protocheck: {len(c)} function(s) with f32/f64 prototype conflicts", file=sys.stderr)
    return 1 if c else 0


if __name__ == "__main__":
    sys.exit(main())
