#!/usr/bin/env python3
"""The PC port's source list, derived from the decomp's configure.py.

  sources()  -> [Path]   every matching C file of src/game + src/ninja, link order.
  python3 port/tools/portsrc.py [--count]   prints them

Excluded on purpose: src/dolphin and src/metrowerks (region C, replaced by Aurora + port/sdk) and
src/musyx (replaced by AxioDL musyx).  A whole-file override in
port/override/<path under src> replaces the src/ file (port/README.md).

A NonMatching object is not listed: its functions show up as unresolved symbols at the
port link (port/tools/gen_stubs.py turns them into abort-on-call stubs).  This parses
configure.py textually (`Object(<status>, "<path>" ...)`); an Object line
written in another shape is missed.
"""
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
PORT = soapaths.PORT


# Flags shared by the CMake build (via port/tools/srclist.py -> sources.cmake)
# and port/tools/hostcheck.py, so the check and the build agree.
# mwcc's plain char is SIGNED here (GC/1.3.2 emits lbz+extsb for `*(char*)p`).
WARN_FLAGS = [
    "-Wint-conversion", "-Wpointer-to-int-cast", "-Wint-to-pointer-cast",
    "-Wvoid-pointer-to-int-cast", "-Wincompatible-pointer-types",
    "-Wincompatible-function-pointer-types", "-Wimplicit-function-declaration",
    "-Wimplicit-int", "-Wreturn-type", "-Wshorten-64-to-32",
    "-Wbad-function-cast", "-Wdeprecated-declarations",
    "-Wuninitialized", "-Wreturn-stack-address", "-Wsizeof-pointer-memaccess",
    "-Wtautological-constant-out-of-range-compare",
]
QUIET_FLAGS = ["-Wno-unknown-pragmas", "-Wno-pointer-sign", "-Wno-parentheses",
               "-Wno-unused-value", "-Wno-empty-body", "-Wno-dangling-else",
               "-Wno-shift-op-parentheses", "-Wno-logical-op-parentheses",
               "-Wno-bitwise-op-parentheses", "-Wno-invalid-source-encoding"]


_SLOT = re.compile(r'(?<=[|"])( *)[^|"\n]*?\* ?__ptr32(?: __uptr)?')


def slots_as_int(text):
    """clang's layout or AST dump with every 4-byte pointer slot (`T * __ptr32 __uptr`) written as `unsigned int`: the tools take a `*` in
    a type for a native pointer, which is 8 bytes on the host."""
    return _SLOT.sub(r"\1unsigned int", text)


def game_cflags(root=None, port=PORT):
    """Language/semantics flags for a game or Ninja TU on the host (no warnings)."""
    r = pathlib.Path(root) if root else ROOT
    # -ftrivial-auto-var-init=zero: the matching C reads some uninitialised locals (effQuadDraw3D passes an unset `texNo`);
    # clang -O2 takes that as proof that the path is unreachable and DELETES the guard in front of it.  Zero-init makes
    # every such read defined.
    # -fgnu89-inline: mwcc always inlines a plain `inline` in a .c file, but under C99 rules it emits NO out-of-line copy:
    # when clang declines to inline it, the call would end in a gen_stubs "MISSING" abort.  GNU89 rules emit the copy.
    # -fno-strict-float-cast-overflow: float -> int casts SATURATE, like the GC's fctiwz (2^31 and up -> 0x7FFFFFFF, below
    # -2^31 -> 0x80000000).  x86's cvttss2si returns 0x80000000 for every out-of-range value, and the scripts use
    # 0x7FFFFFFF as a "leave alone" value (scptArg: `(s32)scptAnarize()`).
    # -fms-extensions: `T* __ptr32`, the 4-byte pointer slots (port/include/hooks/nj_ptr.h).  No vectorizer: LLVM 23 stops with "Do not
    # know how to widen this operator's operand" on a loop over such slots (nj_chunk_reloc.c).
    return ["-std=gnu11", "-fms-extensions", "-fno-vectorize", "-fno-slp-vectorize",
            "-fgnu89-inline", "-fsigned-char", "-fwrapv", "-fno-strict-aliasing", "-ftrivial-auto-var-init=zero",
            "-fno-strict-float-cast-overflow",
            "-include", f"{port}/include/prelude.h",
            "-I", f"{port}/include", "-I", str(r / "include"),
            "-I", str(r / "build" / soapaths.VERSION / "include"),   # <tu>_text.inc: in-game text, generated from your main.dol
            "-DTARGET_PC=1", "-DNDEBUG=1", "-DBUILD_VERSION=0",
            f"-DVERSION_{soapaths.VERSION}"]


def objects():
    """[(name, completed)] for every Object(...) in configure.py, file order."""
    txt = (ROOT / "configure.py").read_text()
    out = []
    for m in re.finditer(r'Object\((Matching|NonMatching|Equivalent|MatchingFor\([^)]*\)),\s*"([^"]+)"', txt):
        out.append((m.group(2), m.group(1) == "Matching"))
    return out


def absent():
    """The files whose code does not exist in this version (`_absent` of configure.py)."""
    m = re.search(r"^_europe_only = .*?^}$", (ROOT / "configure.py").read_text(), re.S | re.M)
    if not m:
        sys.exit("portsrc: configure.py has no `_europe_only` / `_absent` block any more")
    env = {}
    exec(m.group(0), env)
    return env["_absent"].get(soapaths.VERSION, set())


def wanted(name):
    return (name.startswith(("game/", "ninja/"))) and name.endswith(".c")


def sources(with_status=False):
    out, gone = [], absent()
    for name, done in objects():
        if not wanted(name) or name in gone:
            continue
        if not done:
            continue
        ov = PORT / "override" / name
        p = ov if ov.exists() else ROOT / "src" / name
        out.append((p, "matching") if with_status else p)
    return out


if __name__ == "__main__":
    s = sources(with_status=True)
    if "--count" in sys.argv:
        import collections
        c = collections.Counter((str(soapaths.rel(p)).split("/")[1 if "override" not in str(p) else 2], st) for p, st in s)
        for k, v in sorted(c.items()):
            print(f"{k[0]}\t{k[1]}\t{v}")
        print(f"total\t{len(s)}")
    else:
        for p, st in s:
            print(soapaths.rel(p))
