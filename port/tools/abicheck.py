#!/usr/bin/env python3
"""abicheck.py -- does every caller's declaration of a function agree with its definition on the HOST ABI?

On the GC a `u8 f()` and an `s32 f()` both leave a clean value in r3, and the game's prototypes do not always agree.  On x86-64 a
function that returns u8 / s8 / u16 / s16 sets only the low byte / half of eax: a caller that declares s32 reads garbage above it.

It compiles each TU of the build's compdb to LLVM IR at -O0 (nothing linked) and compares each `declare` with the one `define`.  Classes:
  RETNARROW  the definition returns fewer bits than a caller reads (garbage in the upper bits): a bug if the value is used
  RETVOID    the definition returns void, a caller reads a value
  RETKIND    int <-> float/double, or an int of 32 bits read as a 64-bit pointer (upper half garbage / cut)
  ARGKIND    an argument passed in the wrong register class (float <-> double), or too few int / float arguments (their
             relative order is free: the two kinds are numbered separately on both ABIs)
  ARGNARROW  the caller passes a 32-bit int where the definition takes u8/s8/u16/s16: clang's callee trusts the caller to extend
Only calls count: a declaration that is never called in its TU is not reported.  RET* rows need the result used.

Not covered: calls through function pointers, the prototypes of --wrap hooks, a pointer passed as a 32-bit int (-Wint-conversion
reports that).  An ARGNARROW call that passes a small value is harmless.

usage: abicheck.py [--build DIR] [-j N] [--gen port/sdk/narrowret.c] [--class RETNARROW,...] [--func NAME]
Exit 1 when a RETNARROW / ARGKIND row is left.  The others are leads: the image and MEM1 sit below 4 GB, so an int <-> pointer
RETKIND row is harmless there.
"""
import argparse
import collections
import concurrent.futures as cf
import json
import re
import shlex
import subprocess
import sys

import soapaths  # noqa: E402

ATTR = re.compile(r"\b(?:noundef|zeroext|signext|dso_local|local_unnamed_addr|noalias|nonnull|returned|nocapture|readonly|writeonly|inreg|"
                  r"align \d+|dereferenceable(?:_or_null)?\(\d+\)|captures\([^)]*\)|(?:sret|byval)\([^)]*\)|extern_weak|weak|hidden|fastcc)\b ?")
FN = re.compile(r"^(declare|define)\s+(.*?)@([\w.$]+)\((.*?)\)(?: |$)")
CALL = re.compile(r"^\s*(%[\w.]+ = )?(?:tail |musttail |notail )?call (.*?)@([\w.$]+)\((.*)\)")


def split_args(s):
    out, d, cur = [], 0, ""
    for c in s:
        if c in "({[<":
            d += 1
        elif c in ")}]>":
            d -= 1
        if c == "," and d == 0:
            out.append(cur)
            cur = ""
        else:
            cur += c
    if cur.strip():
        out.append(cur)
    return [x.strip() for x in out]


def ty(s):
    """first type token of an IR parameter / return spelling"""
    raw = s.strip()
    if "byval(" in raw or "sret(" in raw:
        return "mem"
    s = ATTR.sub("", raw).strip()
    return s if s[:1] in "{[<" else (s.split() or [""])[0]


def cty(s, wide):
    """C type of an IR parameter / return spelling (wide: an 8/16-bit int as its 32-bit extension)"""
    t = ty(s)
    if t in ("i8", "i16"):
        return ("s" if "signext" in s else "u") + ("32" if wide else t[1:])
    return {"ptr": "void*", "float": "f32", "double": "f64", "void": "void", "i32": "s32", "i64": "s64"}[t]


def thunk(n, ret, params):
    """a --wrap thunk that returns the 32-bit extension the GC callee leaves in r3"""
    ps = split_args(params)
    real = ", ".join(cty(p, False) for p in ps) or "void"
    mine = ", ".join("%s a%d" % (cty(p, True), i) for i, p in enumerate(ps)) or "void"
    args = ", ".join("(%s)a%d" % (cty(p, False), i) if ty(p) in ("i8", "i16") else "a%d" % i for i, p in enumerate(ps))
    return "%s __real_%s(%s);\n%s __wrap_%s(%s) { return __real_%s(%s); }\n" % (cty(ret, False), n, real, cty(ret, True), n, mine, n, args)


def one(ent):
    a = ent.get("arguments") or shlex.split(ent["command"])
    out, skip = [], False
    for x in a:
        if skip:
            skip = False
        elif x in ("-o", "-MF", "-MT", "-MQ"):
            skip = True
        elif x not in ("-c", "-MD", "-MMD") and not re.match(r"-(O\w*|g\w*)$", x):
            out.append(x)
    r = subprocess.run(out + ["-O0", "-g0", "-w", "-S", "-emit-llvm", "-o", "-"], cwd=ent["directory"], capture_output=True, text=True)
    defs, calls = {}, {}
    if r.returncode:
        return ent["file"], defs, calls, r.stderr[:300]
    text = r.stdout
    local = set(re.findall(r"^define internal .*?@([\w.$]+)\(", text, re.M))
    body = ""
    for line in text.splitlines():
        m = FN.match(line)
        if m:
            if m[1] == "define":  # the value names (%5) are per function: look for a use in this body only
                a0 = text.index("\n" + line) + 1
                body = text[a0:text.index("\n}", a0)]
            if m[1] == "define" and " internal " not in " " + m[2]:
                defs[m[3]] = (ty(m[2]), [ty(p) for p in split_args(m[4])], m[2], m[4])
            continue
        m = CALL.match(line)
        if m and not m[3].startswith("llvm.") and m[3] not in local:
            rt = re.sub(r"\(.*", "", m[2]).strip()
            res = (m[1] or "").split(" ")[0]
            used = bool(res) and len(re.findall(re.escape(res) + r"\b", body)) > 1
            calls.setdefault((m[3], ty(rt), tuple(ty(p) for p in split_args(m[4])), used), 0)
    return ent["file"], defs, calls, ""


def kind(t):
    return "f" if t in ("float", "double") else "v" if t == "void" else "p" if t == "ptr" else "i" if re.match(r"i\d+$", t) else "x"


def bits(t):
    return 64 if t == "ptr" else int(t[1:]) if re.match(r"i\d+$", t) else 0


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("--build", default=str(soapaths.WORK / "build-us"))
    ap.add_argument("-j", type=int, default=10)
    ap.add_argument("--class", dest="cls")
    ap.add_argument("--func")
    ap.add_argument("--gen", metavar="FILE", help="write the --wrap thunks for the RETNARROW functions (port/sdk/narrowret.c)")
    a = ap.parse_args()
    db = json.loads(subprocess.run(["ninja", "-C", a.build, "-t", "compdb"], capture_output=True, text=True, check=True).stdout)
    ents = [e for e in db if e["file"].endswith(".c") and re.search(r"/soa\w*\.dir/", "/" + e.get("output", "")) and "/gen/" not in e["file"] and "/data/" not in e.get("output", "")]
    defs, calls, bad = {}, collections.defaultdict(list), []
    with cf.ThreadPoolExecutor(a.j) as ex:
        for f, d, c, err in ex.map(one, ents):
            if err:
                bad.append((f, err))
            for n, v in d.items():
                defs[n] = (v, f)
            for (n, rt, ar, used) in c:
                calls[n].append((rt, ar, used, f))
    rows, narrow = set(), set()
    for n, cs in calls.items():
        # a --wrap hook takes the calls from other TUs; its __real_ call goes to the game's definition
        tgt = n[7:] if n.startswith("__real_") else "__wrap_" + n if "__wrap_" + n in defs else n
        if tgt not in defs:
            continue
        (drt, dar, dret, dpar), df = defs[tgt]
        for rt, ar, used, f in cs:
            kd, kc = kind(drt), kind(rt)
            if used and rt != drt:
                if kd == "v":
                    rows.add(("RETVOID", n, drt, rt, df, f))
                elif kd == "i" and kc in "ip" and bits(drt) < 32 and bits(rt) > bits(drt):
                    rows.add(("RETNARROW", n, drt, rt, df, f))
                    narrow.add(n)
                elif kd != kc or kd in "fx" or bits(drt) < bits(rt):
                    rows.add(("RETKIND", n, drt, rt, df, f))
            if "..." in dar or "mem" in dar or "mem" in ar:
                continue
            # int and float arguments are numbered separately on both ABIs: compare the two sequences, not the positions
            for fl, nm in ((True, "float"), (False, "int")):
                dq = [t for t in dar if (kind(t) == "f") == fl]
                cq = [t for t in ar if (kind(t) == "f") == fl]
                if len(cq) < len(dq):
                    rows.add(("ARGKIND", n, "%d %s args" % (len(dq), nm), "%d" % len(cq), df, f))
                for i, (dt, ct) in enumerate(zip(dq, cq)):
                    if fl and dt != ct:
                        rows.add(("ARGKIND", n, "%s arg%d %s" % (nm, i + 1, dt), ct, df, f))
                    elif kind(dt) == "i" and bits(dt) < 32 and bits(ct) > bits(dt):
                        rows.add(("ARGNARROW", n, "%s arg%d %s" % (nm, i + 1, dt), ct, df, f))
    if a.gen:
        # keep the thunks already there (they hide their own rows), add the new ones
        for n in defs:
            if n.startswith("__wrap_") and defs[n][1].endswith("/narrowret.c") and n[7:] in defs:
                narrow.add(n[7:])
        with open(a.gen, "w") as fh:
            fh.write("/* GENERATED by port/tools/abicheck.py --gen: do not edit.  Functions that return u8 / s8 / u16 / s16 while a caller in\n"
                     " * another TU declares a 32-bit result.  On the GC r3 holds the extended value; an x86-64 callee sets only al / ax, so the\n"
                     " * caller would read garbage above it.  Each thunk returns the extended value.  port/CMakeLists.txt reads the --wrap names from this file. */\ntypedef signed char s8; typedef unsigned char u8; typedef short s16; typedef unsigned short u16;\n"
                     "typedef int s32; typedef unsigned int u32; typedef float f32; typedef double f64;\n\n")
            for n in sorted(narrow):
                fh.write(thunk(n, defs[n][0][2], defs[n][0][3]))
        print("wrote", a.gen, len(narrow), "thunks:", " ".join(sorted(narrow)))
    want = a.cls.split(",") if a.cls else None
    sh = lambda p: re.sub(r"^.*/(src|port)/", r"\1/", p)
    cnt = collections.Counter(r[0] for r in rows)
    for r in sorted(rows):
        if (want is None or r[0] in want) and (not a.func or a.func == r[1]):
            print("%-9s %-32s def %-12s call %-8s %s <- %s" % (r[0], r[1], r[2], r[3], sh(r[4]), sh(r[5])))
    for f, e in bad:
        print("NOT COMPILED", sh(f), e.splitlines()[0] if e else "")
    print("abicheck: %d TUs, %d definitions; %s" % (len(ents), len(defs), ", ".join("%s %d" % (k, cnt[k]) for k in ("RETNARROW", "RETVOID", "RETKIND", "ARGKIND", "ARGNARROW"))))
    return 1 if bad or any(cnt[k] for k in ("RETNARROW", "ARGKIND")) else 0


if __name__ == "__main__":
    sys.exit(main())
