#!/usr/bin/env python3
"""Every SDK entry point that the game and its engine use, joined with what an Aurora checkout implements.
Writes .reports/port_api_gap.tsv.

    python3 port/tools/api_gap.py --aurora <aurora>
    python3 port/tools/api_gap.py --aurora ... --sigs     # also print signature diffs

HOW THE CALLS ARE FOUND.  From the main.dol, not from the C: every `bl`/`b` whose source lies in a non-SDK split (`game/*`,
`ninja/*`, `musyx/*`) and whose target lies in an `sdk/*` split is one call site.  A `lis`+`addi`/`ori` pair (<= 8 insns apart)
and any aligned .data/.sdata/.rodata word equal to an SDK function START is one "ptr" reference (a callback or table entry).
Owners come from config/GEAE8P/splits.txt, names from symbols.txt.

HOW AURORA STATUS IS DECIDED (per function name):
  implemented  - a body `name(...) {` exists in lib/**/*.{c,cpp} or a `static inline` body in include/**, and it is not a stub
  noop         - the body is empty `{}` (often CORRECT on PC: cache flushes, FIFO setup, VIInit; not for timing functions
                 like VIWaitForRetrace)
  stub         - the body only logs "stub"/`UNIMPLEMENTED`/`CARD_STUB`/TODO, or only returns a constant
  macro        - `#define name ...` in Aurora's include/ (e.g. PSMTX* -> C_MTX*)
  declared     - a prototype in include/dolphin/** but no body anywhere
  missing      - Aurora never mentions the name
  host         - MSL / compiler runtime (libc / libgcc on the host)
  drop         - TRK / DB / OdemuExi debugger plumbing: not needed on PC

LIMITS.
  * A call through a function pointer loaded from a struct at run time is invisible (only literal addresses are seen).  Data
    words count only in a `game/` or engine split.  SDK-internal calls are left out on purpose.
  * `implemented` is textual: it says nothing about the body being complete or faithful.  `stub` is a guess from the body text.
  * The signature column compares prototypes as text without parameter names and whitespace; `differs` is a lead to read, not a
    proven ABI break (typedef aliases such as `f32` vs `float` are normalised only for the common cases).
  * Ninja and MusyX functions are not in this table: they are ported as C, not replaced like the SDK.
"""
import argparse
import collections
import pathlib
import re
import struct
import sys

import soapaths  # noqa: E402
import repo  # noqa: E402

ROOT = repo.ROOT
OUT = soapaths.report("port_api_gap.tsv")

HOST_LIBS = {"msl", "runtime"}
DROP_LIBS = {"trk", "db", "odemuexi2"}


# ---------------------------------------------------------------- DOL / splits
def dol_sections(raw):
    offs = struct.unpack(">18I", raw[0x00:0x48])
    addrs = struct.unpack(">18I", raw[0x48:0x90])
    sizes = struct.unpack(">18I", raw[0x90:0xD8])
    text = [(a, s, o) for o, a, s in zip(offs[:7], addrs[:7], sizes[:7]) if s]
    data = [(a, s, o) for o, a, s in zip(offs[7:], addrs[7:], sizes[7:]) if s]
    return text, data


class Owner:
    """addr -> split TU name (bisect over splits.txt ranges)."""

    def __init__(self):
        import bisect
        self.bisect = bisect
        self.r = repo.split_ranges(("text", "init", "data", "sdata", "rodata", "sdata2", "ctors", "dtors"))
        self.los = [lo for lo, _, _ in self.r]

    def __call__(self, a):
        i = self.bisect.bisect_right(self.los, a) - 1
        if i >= 0 and self.r[i][0] <= a < self.r[i][1]:
            return self.r[i][2]
        return None


def lib_of(tu):
    if tu is None:
        return None
    p = tu.split("/")
    if p[0] in ("dolphin", "metrowerks"):
        return "sdk/" + p[1]
    if p[0] in ("ninja", "musyx"):
        return p[0]
    return "game"


def scan(raw):
    text, data = dol_sections(raw)
    owner = Owner()
    fns = repo.functions()
    starts = {a: n for a, n, _, _ in fns}
    import bisect
    fstarts = [a for a, _, _, _ in fns]

    def fn_at(a):
        i = bisect.bisect_right(fstarts, a) - 1
        return fns[i][1] if i >= 0 else f"?{a:08X}"

    sdk_start = {a: n for a, n in starts.items() if (lib_of(owner(a)) or "").startswith("sdk/")}
    calls = collections.defaultdict(collections.Counter)  # name -> Counter(caller lib)
    ptrs = collections.Counter()
    callee_lib = {}

    for base, size, off in text:
        words = struct.unpack(f">{size // 4}I", raw[off:off + size])
        for i, w in enumerate(words):
            pc = base + i * 4
            src = lib_of(owner(pc))
            if src is None or src.startswith("sdk/"):
                continue
            op = w >> 26
            if op == 18 and not (w & 2):                  # b / bl, relative
                li = w & 0x03FFFFFC
                if li & 0x02000000:
                    li -= 0x04000000
                tgt = (pc + li) & 0xFFFFFFFF
                tl = lib_of(owner(tgt))
                if tl and tl.startswith("sdk/"):
                    name = fn_at(tgt)
                    # a plain `b` inside the same function is a loop, not a call
                    if not (w & 1) and fn_at(pc) == name:
                        continue
                    calls[name][src] += 1
                    callee_lib[name] = tl[4:]
            elif op == 15 and ((w >> 16) & 0x1F) == 0:    # lis rD, hi
                rd = (w >> 21) & 0x1F
                hi = (w & 0xFFFF) << 16
                for j in range(i + 1, min(i + 9, len(words))):
                    w2 = words[j]
                    o2 = w2 >> 26
                    if o2 in (14, 24) and ((w2 >> 16) & 0x1F) == rd:   # addi / ori rX, rD, lo
                        lo = w2 & 0xFFFF
                        if o2 == 14 and lo & 0x8000:
                            lo -= 0x10000
                        a = (hi + lo) & 0xFFFFFFFF
                        if a in sdk_start:
                            ptrs[sdk_start[a]] += 1
                            callee_lib[sdk_start[a]] = lib_of(owner(a))[4:]
                        break
    for base, size, off in data:
        for i in range(0, size - 3, 4):
            a = struct.unpack(">I", raw[off + i:off + i + 4])[0]
            if a in sdk_start:
                src = lib_of(owner(base + i))
                if src is None or src.startswith("sdk/"):
                    continue                              # the SDK's own tables
                ptrs[sdk_start[a]] += 1
                callee_lib[sdk_start[a]] = lib_of(owner(a))[4:]
    return calls, ptrs, callee_lib


# ---------------------------------------------------------------- Aurora side
STUB_RX = re.compile(r"stub|UNIMPLEMENTED|CARD_STUB|TODO", re.I)


def strip_comments(s):
    s = re.sub(r"/\*.*?\*/", "", s, flags=re.S)
    return re.sub(r"//[^\n]*", "", s)


def find_body(text, start):
    """text[start] == '{' -> body text without the outer braces."""
    depth = 0
    for k in range(start, len(text)):
        c = text[k]
        if c == "{":
            depth += 1
        elif c == "}":
            depth -= 1
            if depth == 0:
                return text[start + 1:k]
    return text[start + 1:]


class Aurora:
    def __init__(self, root):
        self.root = pathlib.Path(root)
        self.srcs = {}
        for p in list(self.root.glob("lib/**/*.c")) + list(self.root.glob("lib/**/*.cpp")) + \
                list(self.root.glob("lib/**/*.hpp")) + list(self.root.glob("include/**/*.h")):
            try:
                raw = p.read_text(errors="ignore")
            except OSError:
                continue
            self.srcs[p] = (raw, strip_comments(raw))
        self.headers = {p: t for p, t in self.srcs.items() if "include" in p.relative_to(self.root).parts[:1]}

    def status(self, name):
        rx_def = re.compile(r"(?<![\w.>])" + re.escape(name) + r"\s*\(([^;{}]*)\)\s*(?:noexcept\s*)?\{")
        rx_macro = re.compile(r"#\s*define\s+" + re.escape(name) + r"\b")
        rx_decl = re.compile(r"(?<![\w.>])" + re.escape(name) + r"\s*\([^;{}]*\)\s*;")
        rx_any = re.compile(r"\b" + re.escape(name) + r"\b")
        best = None
        for p, (raw, t) in self.srcs.items():
            for m in rx_def.finditer(t):
                # reject call sites: the char before the name must end a type
                pre = t[max(0, m.start() - 80):m.start()].rstrip()
                if not pre or pre[-1] in "=,(!&|+-?:" or pre.endswith("return"):
                    continue
                body = strip_comments(find_body(t, m.end() - 1)).strip()
                rel = str(p.relative_to(self.root))
                if not body:
                    kind = "noop"
                elif (STUB_RX.search(raw_body(raw, name)) and len(body) < 200) \
                        or re.fullmatch(r"return\s+[\w\-]+\s*;", body):
                    kind = "stub"
                else:
                    kind = "implemented"
                rank = {"implemented": 3, "stub": 2, "noop": 1}
                if best is None or rank[kind] > rank[best[0]]:
                    best = (kind, rel)
        if best:
            return best
        for p, (raw, t) in self.headers.items():
            if rx_macro.search(t):
                return ("macro", str(p.relative_to(self.root)))
        for p, (raw, t) in self.headers.items():
            if rx_decl.search(t):
                return ("declared", str(p.relative_to(self.root)))
        for p, (raw, t) in self.srcs.items():
            if rx_any.search(t):
                return ("mentioned", str(p.relative_to(self.root)))
        return ("missing", "")

    def prototype(self, name):
        rx = re.compile(r"([\w\s\*]+?)\b" + re.escape(name) + r"\s*\(([^;{}]*)\)\s*;")
        for p, t in self.headers.items():
            m = rx.search(t[1])
            if m:
                return norm_proto(m.group(1), m.group(2))
        return None


def raw_body(raw, name):
    """The un-stripped body text of `name` in `raw` (comments kept: a stub
    marker is often a comment)."""
    m = re.search(r"(?<![\w.>])" + re.escape(name) + r"\s*\([^;{}]*\)\s*(?:noexcept\s*)?\{", raw)
    return find_body(raw, m.end() - 1) if m else ""


# ---------------------------------------------------------------- prototypes
TYPE_ALIASES = {"float": "f32", "double": "f64", "unsigned long": "u32", "unsigned int": "u32",
                "int": "s32", "unsigned short": "u16", "short": "s16", "unsigned char": "u8",
                "char": "char", "BOOL": "s32", "GXBool": "u8", "u8*": "u8*"}


def norm_type(t):
    t = re.sub(r"\b(const|volatile|extern|static|inline|struct|enum|_GX\w*)\b", " ", t)
    t = re.sub(r"\s+", " ", t).strip()
    t = t.replace(" *", "*").replace("* ", "*")
    for k, v in TYPE_ALIASES.items():
        t = re.sub(r"^" + re.escape(k) + r"(?=\*|$)", v, t)
    return t


def norm_params(params):
    params = params.strip()
    if params == "":
        return None                                # K&R `f()`: parameters unspecified
    if params == "void":
        return ()
    out = []
    for p in params.split(","):
        p = p.strip()
        if p == "...":
            out.append("...")
            continue
        p = re.sub(r"\[[^\]]*\]", "*", p)          # arrays decay
        m = re.match(r"(.*?[\w\*\)])\s*\b([A-Za-z_]\w*)$", p)
        if m and m.group(1).strip() not in ("", "unsigned", "signed") and \
                not re.fullmatch(r"(unsigned|signed)?\s*(int|char|short|long)", p):
            p = m.group(1)
        out.append(norm_type(p))
    return tuple(out)


def norm_proto(ret, params):
    ret = ret.strip().split("\n")[-1]
    return (norm_type(ret), norm_params(params))


def our_prototypes(names):
    """name -> Counter(normalised prototype) over include/ and src/{game,ninja,musyx}."""
    want = set(names)
    rx = re.compile(r"^[ \t]*(?:extern\s+)?([\w\s\*]+?)\b([A-Za-z_]\w*)\s*\(([^;{}()]*)\)\s*;", re.M)
    found = collections.defaultdict(collections.Counter)
    for base in ("include", "src/game", "src/ninja", "src/musyx"):
        for p in (ROOT / base).rglob("*.[ch]"):
            t = strip_comments(p.read_text(errors="ignore"))
            for m in rx.finditer(t):
                ret = m.group(1).strip()
                if m.group(2) in want and ret and not re.search(r"\b(return|else|if|while|case|goto)\b", ret) \
                        and re.search(r"[A-Za-z_]", ret) and not re.search(r"->|\.|\"|\b\d", m.group(3)):
                    found[m.group(2)][norm_proto(m.group(1), m.group(3))] += 1
    return found


INT_W = {"u8": 1, "s8": 1, "char": 1, "u16": 2, "s16": 2, "u32": 4, "s32": 4, "u64": 8, "s64": 8,
         "uintptr_t": 8, "size_t": 8}
PTR_NAMED = {"Mtx", "Mtx44", "MtxPtr", "Mtx23", "ROMtx", "Mtx33"}


def tclass(t):
    t = t.replace("DECL_WEAK", "").strip()
    if t.endswith("*") or t in PTR_NAMED or t.endswith("Callback") or "(*" in t:
        return "ptr"
    if t in INT_W:
        return "int"
    if t in ("f32", "f64", "void"):
        return t
    return "named"


def compat(a, b):
    """0 = identical, 1 = loose (void* vs T*, enum vs int, int sign/width,
    callback typedef vs void*), 2 = different."""
    if a == b:
        return 0
    ca, cb = tclass(a), tclass(b)
    if ca == cb == "ptr":
        return 1
    if {ca, cb} <= {"int", "named"} and not {a, b} & {"GXColor", "GXColorS10"}:
        return 1
    return 2


def compare(mine, theirs):
    if mine[1] is None or theirs[1] is None:
        return "unspecified"
    if len(mine[1]) != len(theirs[1]):
        return "ARITY"
    worst = compat(mine[0], theirs[0])
    for x, y in zip(mine[1], theirs[1]):
        worst = max(worst, compat(x, y))
    return ("same", "loose", "differs")[worst]


def fmt_proto(pr):
    if pr[1] is None:
        return f"{pr[0]}()"
    return f"{pr[0]}({', '.join(pr[1]) or 'void'})"


# ---------------------------------------------------------------- main
def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--aurora", required=True, help="path to an encounter/aurora checkout")
    ap.add_argument("--sigs", action="store_true", help="print the signature mismatches")
    ap.add_argument("--out", default=str(OUT))
    args = ap.parse_args()

    calls, ptrs, callee_lib = scan(repo.target_dol())
    names = sorted(set(calls) | set(ptrs), key=lambda n: (callee_lib.get(n, ""), n))
    au = Aurora(args.aurora)
    ours = our_prototypes(names)

    rows, summary, mism = [], collections.Counter(), []
    for n in names:
        lib = callee_lib.get(n, "?")
        c = calls.get(n, collections.Counter())
        g, nj, mx = c.get("game", 0), c.get("ninja", 0), c.get("musyx", 0)
        if lib in HOST_LIBS:
            st, where = "host", ""
        elif lib in DROP_LIBS:
            st, where = "drop", ""
        else:
            st, where = au.status(n)
        sig = ""
        if st in ("implemented", "stub", "noop", "declared", "macro"):
            theirs = au.prototype(n)
            mine = ours.get(n)
            if theirs is None or not mine:
                sig = "n/a"
            else:
                spec = [pr for pr, _ in mine.most_common() if pr[1] is not None]
                top = spec[0] if spec else mine.most_common(1)[0][0]
                sig = compare(top, theirs)
                if sig in ("ARITY", "differs"):
                    mism.append((n, fmt_proto(top), fmt_proto(theirs), sig))
                if len(mine) > 1:
                    sig += f";ours-x{len(mine)}"
        note = ""
        if n.startswith("fn_") or n.startswith("lbl_"):
            note = "unnamed in symbols.txt"
        rows.append((n, lib, g + nj + mx, g, nj, mx, ptrs.get(n, 0), st, where, sig, note))
        summary[st] += 1

    with open(args.out, "w") as f:
        f.write("# generated by port/tools/api_gap.py -- do not hand-edit (see its docstring for what it does NOT prove)\n")
        f.write("function\tsdk_lib\tcalls\tcalls_game\tcalls_ninja\tcalls_musyx\tptr_refs\taurora\taurora_file\tsignature\tnote\n")
        for r in rows:
            f.write("\t".join(str(x) for x in r) + "\n")
    print(f"{len(rows)} SDK functions referenced from game+engine -> {args.out}")
    for k, v in summary.most_common():
        print(f"  {k:12s} {v}")
    bylib = collections.defaultdict(collections.Counter)
    for r in rows:
        bylib[r[1]][r[7]] += 1
    for lib in sorted(bylib):
        print(f"  {lib:10s} " + " ".join(f"{k}={v}" for k, v in sorted(bylib[lib].items())))
    sc = collections.Counter(r[9].split(";")[0] for r in rows if r[9])
    print("  signatures: " + " ".join(f"{k}={v}" for k, v in sc.most_common()))
    if args.sigs:
        for n, a, b, k in mism:
            print(f"  {k:7s} {n}\n        ours:   {a}\n        aurora: {b}")


if __name__ == "__main__":
    main()
