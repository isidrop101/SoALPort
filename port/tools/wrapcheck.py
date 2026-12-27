#!/usr/bin/env python3
"""Which port `--wrap` hooks can NOT see some of their calls.

The PC build intercepts game functions with `-Wl,--wrap=SYM` (SOA_PORT_WRAPS and
SOA_QOL_WRAPS in port/CMakeLists.txt).  GNU ld and lld rewrite only UNDEFINED
references to SYM: a call from a function in the SAME object file (src/ TU) is
bound to the real definition and never reaches `__wrap_SYM` (checked with clang
-fPIE at -O0 and -O2).  So when the decomp has a wrapped function and
one of its callers in one `.c`, the hook is silently off for that call.

    python3 port/tools/wrapcheck.py            every wrapped symbol with same-TU callers
    python3 port/tools/wrapcheck.py --counts   only the number of such symbols
    python3 port/tools/wrapcheck.py --tu game/field/x.c   only wraps defined in that TU

Only TUs the PC build compiles count (portsrc.py, from configure.py).  Callers come from build/GEAE8P/xref.json
(`tools/xref.py --rebuild`), TUs from config/GEAE8P/splits.txt (.text ranges).  LIMITS: a listed call may not matter
(some wraps are deliberately caller-side only -- read the wrapper's comment).  Not checked: a data reference
(function pointer in a table) from the same TU, a symbol outside every split, an inlined call (never in xref).

A port file that routes the same-TU calls back through the wrapper itself (the
port/gameview/textwin.c trampoline) declares it with a `wrapcheck: routed SYM ...` comment;
those hooks are listed as `routed` and not counted.  The marker is a CLAIM by that file: the tool does not check it.
A twin (port/override/<TU>, or a file with a patch) is read instead of believed: it routes a call by naming `__wrap_SYM` there, with or
without a marker.  When it holds no plain call of SYM any more the hook is `routed`; one that is left makes it a hit, marker
or not.  Text only: a call hidden in a macro of a header is missed.
A function listed for its file in port/cmake/routes.txt is routed by the copy that wraproute.py generates.
"""
import argparse
import bisect
import json
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(ROOT / "tools"))
import repo  # noqa: E402
import wraproute  # noqa: E402


def wrapped_symbols():
    """The symbols of `set(SOA_PORT_WRAPS ...)` / `set(SOA_QOL_WRAPS ...)`.  Comments are stripped line by
    line BEFORE looking for the closing `)` (they hold parentheses of their own)."""
    lines = (soapaths.PORT / "CMakeLists.txt").read_text(errors="replace").splitlines()
    out = []
    for var in ("SOA_PORT_WRAPS", "SOA_QOL_WRAPS"):
        inside = False
        for line in lines:
            code = line.split("#", 1)[0]
            if not inside:
                m = re.match(r"\s*set\(\s*" + var + r"\b(.*)", code)
                if not m:
                    continue
                inside, code = True, m.group(1)
            end = ")" in code
            code = code.split(")", 1)[0]
            out += [w for w in code.split() if re.match(r"^[A-Za-z_]\w*$", w)]
            if end:
                break
    return out


def built_tus():
    """TU names (`game/field/x.c`, as in splits.txt) the PC build compiles, from configure.py via
    port/tools/portsrc.py; a whole-file override (port/override/<name>) still counts as <name>."""
    sys.path.insert(0, str(soapaths.PORT / "tools"))
    import portsrc  # noqa: E402
    out = []
    for p in portsrc.sources():
        for base in (ROOT / "src", soapaths.PORT / "override"):
            if p.is_relative_to(base):
                out.append(str(p.relative_to(base)))
                break
    return out


def routed_symbols():
    """{sym: port file} from `wrapcheck: routed SYM ...` markers in port/ C/C++ sources."""
    out = {}
    for f in (soapaths.PORT).rglob("*"):
        if f.suffix not in (".c", ".cpp", ".h") or not f.is_file():
            continue
        for m in re.finditer(r"wrapcheck:\s*routed\s+([A-Za-z_][\w ]*)", f.read_text(errors="replace")):
            for sym in m.group(1).split():
                out[sym] = str(soapaths.rel(f))
    return out


def twin_calls(tu, sym, root=None):
    """(plain calls of `sym`, calls of `__wrap_sym`) in the twin of `tu` (an override, or the file with its patch on it), or None
    without a twin.  Calls are the `sym(` inside
    a function body: a prototype and the definition stand at brace depth 0."""
    f = soapaths.PORT / "override" / tu
    if not f.is_file():
        f = ROOT / "src" / tu
        if f.is_symlink():              # a link into the decomp: no patch
            return None
    text = re.sub(r"/\*.*?\*/|//[^\n]*|\"(?:\\.|[^\"\\\n])*\"|'(?:\\.|[^'\\\n])*'", " ", f.read_text(errors="replace"), flags=re.S)
    depth = plain = wrapped = 0
    for m in re.finditer(r"[{}]|\b(__wrap_)?" + re.escape(sym) + r"\s*\(", text):
        if m[0] in "{}":
            depth += 1 if m[0] == "{" else -1
        elif depth > 0:
            plain, wrapped = plain + (m[1] is None), wrapped + (m[1] is not None)
    return plain, wrapped


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--counts", action="store_true")
    ap.add_argument("--tu", default=None)
    args = ap.parse_args()

    xref = json.loads((ROOT / "build/GEAE8P/xref.json").read_text())["fns"]
    addr = {name: a for a, name, _sz, _sec in repo.functions()}
    ranges = repo.split_ranges()
    los = [lo for lo, _hi, _tu in ranges]

    def tu_of(a):
        i = bisect.bisect_right(los, a) - 1
        if i >= 0 and ranges[i][0] <= a < ranges[i][1]:
            return ranges[i][2]
        return None

    # only TUs the PC build compiles (src/dolphin, src/metrowerks and src/musyx are replaced on PC).
    built = set(built_tus())

    routed, routes = routed_symbols(), wraproute.routes()
    hits, handled = [], []
    for sym in wrapped_symbols():
        if sym not in addr:
            continue  # SDK/Aurora/host symbol, or not a game function
        tu = tu_of(addr[sym])
        if tu is None or tu not in built or (args.tu and tu != args.tu.removeprefix("src/")):
            continue
        same = [c for c in xref.get(sym, {}).get("callers", [])
                if c in addr and tu_of(addr[c]) == tu]
        if same:
            twin = twin_calls(tu, sym)
            if sym in routes.get(tu, ()):
                ok, routed[sym] = True, "port/cmake/routes.txt"
            elif twin and twin[1]:        # the twin names the wrapper: true only when it does so at every call
                ok = twin[0] == 0
                routed[sym] = f"the port's {tu}"
            else:
                ok = sym in routed and routed[sym] != f"port/override/{tu}"
            (handled if ok else hits).append((sym, tu, sorted(set(same))))

    if args.counts:
        print(len(hits))
        return
    for sym, tu, callers in hits:
        print(f"{sym:28s} {tu:40s} same-TU callers (not wrapped on PC): {' '.join(callers)}")
    for sym, tu, callers in handled:
        print(f"{sym:28s} {tu:40s} routed by {routed[sym]} (same-TU callers: {' '.join(callers)})")
    if not hits:
        print("no wrapped symbol has an unrouted caller in its own TU")


if __name__ == "__main__":
    main()
