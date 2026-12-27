#!/usr/bin/env python3
"""PC compile check: every game + Ninja C file the port builds, through host clang.

  python3 port/tools/hostcheck.py              run all, write .reports/hostcheck.tsv, print summary
  python3 port/tools/hostcheck.py --summary    print the summary of the LAST run (reads the tsv)
  python3 port/tools/hostcheck.py --file X...  check only these files, print their diagnostics
  python3 port/tools/hostcheck.py --counts     run all, print `E W failing total` on one line, write nothing
  python3 port/tools/hostcheck.py --failing OUT  run all, list the TUs with errors (the CMake build skips them)
  options: -j N (default: all cores), --clang PATH, --kind K (with --summary: list rows of kind K)

The file list is port/tools/portsrc.py's (src/game and src/ninja; src/dolphin, src/metrowerks and src/musyx are
replaced on PC).  Each file is compiled with `clang -fsyntax-only --target=x86_64-linux-gnu` plus the port build's own
game flags (portsrc.game_cflags()).  64-bit-relevant warnings are enabled (WARN_FLAGS below).  Each diagnostic becomes
one row of .reports/hostcheck.tsv:

  file  line  severity  kind  message  function  tus

`kind` is clang's -W flag when it has one, else a class from the message
(asm, undeclared, conflicting-types, redefinition, syntax, ...).  A diagnostic
in a header is recorded once, `tus` = how many TUs hit it.  `function` is the
enclosing function by a column-0 heuristic (blank when unsure).
`port-wgfifo` = a raw GXWGFifo store: silently LOST on PC (see
port/include/dolphin/gx/GXWGFifo.h) -- route it through GXVert/GXRaw helpers.

LIMITS.  Syntax and semantics only: nothing is linked or run, and the warning set is a chosen subset.  Pointer-width
bugs without an explicit cast (struct layouts sized for 4-byte pointers, `(u8*)p + 0x10` offsets into loaded data,
big-endian file formats) produce NO diagnostic.  A TU clang gives up on early (fatal error) under-reports.
"""
import argparse
import collections
import concurrent.futures as cf
import os
import pathlib
import re
import subprocess
import sys

HERE = pathlib.Path(__file__).resolve().parent
import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
PORT = soapaths.PORT
TSV = soapaths.report("hostcheck.tsv")
sys.path.insert(0, str(HERE))
import portsrc  # noqa: E402

WARN_FLAGS = portsrc.WARN_FLAGS
QUIET_FLAGS = portsrc.QUIET_FLAGS


def clang_args(clang):
    return [clang, "-fsyntax-only", "--target=x86_64-linux-gnu",
            "-ferror-limit=0", "-fno-color-diagnostics",
            "-fno-caret-diagnostics", "-fdiagnostics-show-option",
            *portsrc.game_cflags(), *WARN_FLAGS, *QUIET_FLAGS]


DIAG = re.compile(r"^(.*?):(\d+):(\d+): (fatal error|error|warning): (.*?)(?: \[(-W[^\],]+)[^\]]*\])?$")
CLASSES = [
    ("port-wgfifo", r"GXWGFifo"),
    ("asm", r"\basm\b|nofralloc|expected 'volatile', 'inline', 'goto'|inline assembly|invalid instruction|unknown register|invalid operand|unrecognized instruction"),
    ("undeclared", r"undeclared identifier|use of undeclared"),
    ("unknown-type", r"unknown type name"),
    ("conflicting-types", r"conflicting types|redeclaration of .* with a different type|redeclared as different kind|non-static declaration.*follows static|static declaration.*follows non-static"),
    ("redefinition", r"redefinition of|duplicate member"),
    ("incomplete-type", r"incomplete type|incomplete definition"),
    ("too-many-args", r"too (many|few) arguments"),
    ("bad-operand", r"invalid operands|is not assignable|cannot (take|increment|decrement)|lvalue"),
    ("member", r"no member named|member reference"),
    ("initializer", r"initializer element|initializer"),
    ("include", r"file not found"),
    ("syntax", r"^expected |extraneous|unterminated|stray|invalid token|misplaced"),
    ("type", r"type|cast"),
]
FUNC = re.compile(r"^[A-Za-z_][\w\s\*]*?\b(\w+)\s*\([^;]*$")


def classify(msg, flag, sev):
    if flag:
        k = flag[2:]
        if k == "deprecated-declarations" and "GXWGFifo" in msg:
            return "port-wgfifo"
        return k
    for k, rx in CLASSES:
        if re.search(rx, msg):
            return k
    return "other"


_func_cache = {}


def enclosing_function(path, line):
    lines = _func_cache.get(path)
    if lines is None:
        try:
            lines = pathlib.Path(path).read_text(errors="replace").split("\n")
        except OSError:
            lines = []
        _func_cache[path] = lines
    for i in range(min(line, len(lines)) - 1, -1, -1):
        l = lines[i]
        if l.startswith("}") and i < line - 1:
            return ""
        m = FUNC.match(l)
        if m and not l.lstrip().startswith(("#", "typedef", "extern", "return")):
            return m.group(1)
    return ""


def relpath(p):
    try:
        return str(soapaths.rel(pathlib.Path(os.path.normpath(p)).resolve()))
    except ValueError:
        return p


def check_one(args_path):
    args, path = args_path
    r = subprocess.run(args + [str(path)], capture_output=True, text=True, errors="replace")
    out = []
    for l in r.stderr.splitlines():
        m = DIAG.match(l)
        if not m:
            continue
        f, ln, col, sev, msg, flag = m.groups()
        sev = "error" if sev in ("error", "fatal error") else "warning"
        out.append((relpath(f), int(ln), sev, classify(msg, flag, sev), msg))
    return relpath(str(path)), r.returncode, out


def run(files, jobs, clang):
    args = clang_args(clang)
    rows = {}          # (file, line, sev, kind, msg) -> set(tu)
    failed = set()
    with cf.ThreadPoolExecutor(max_workers=jobs) as ex:
        for tu, rc, diags in ex.map(check_one, [(args, f) for f in files]):
            if rc != 0:
                failed.add(tu)
            for d in diags:
                rows.setdefault(d, set()).add(tu)
    table = []
    for (f, ln, sev, kind, msg), tus in rows.items():
        fn = enclosing_function(soapaths.locate(f), ln) if f.endswith(".c") else ""
        table.append((f, ln, sev, kind, msg, fn, len(tus)))
    table.sort(key=lambda r: (r[0], r[1], r[3]))
    return table, failed


def write_tsv(table, failed, nfiles):
    with open(TSV, "w") as o:
        o.write("# generated by port/tools/hostcheck.py -- do not hand-edit (see its docstring for what it does NOT prove)\n")
        o.write(f"# files {nfiles}  failing {len(failed)}\n")
        o.write("file\tline\tseverity\tkind\tmessage\tfunction\ttus\n")
        for r in table:
            o.write("\t".join(str(x).replace("\t", " ") for x in r) + "\n")


def read_tsv():
    table, nfiles, nfail = [], 0, 0
    for l in open(TSV):
        if l.startswith("# files"):
            p = l.split()
            nfiles, nfail = int(p[2]), int(p[4])
            continue
        if l.startswith("#") or l.startswith("file\t"):
            continue
        p = l.rstrip("\n").split("\t")
        table.append((p[0], int(p[1]), p[2], p[3], p[4], p[5], int(p[6])))
    return table, nfiles, nfail


def folder(f):
    p = f.split("/")
    if p[0] == "src" and len(p) > 3:
        return "/".join(p[:3]) if p[1] == "game" else "/".join(p[:4]) if len(p) > 4 else "/".join(p[:3])
    if p[0] == "include" and len(p) > 2:
        return "/".join(p[:2])
    return p[0]


def summary(table, nfiles, nfail, top=12):
    E = sum(1 for r in table if r[2] == "error")
    W = len(table) - E
    print(f"hostcheck: {nfiles} files, {nfiles - nfail} compile clean of errors, {nfail} with errors; "
          f"{E} error / {W} warning sites (header sites counted once)")
    for sev in ("error", "warning"):
        c = collections.Counter(r[3] for r in table if r[2] == sev)
        if not c:
            continue
        print(f"\n{sev}s by kind:")
        for k, v in c.most_common():
            print(f"  {v:6d}  {k}")
    print("\nby folder (errors / warnings):")
    c = collections.defaultdict(lambda: [0, 0])
    for r in table:
        c[folder(r[0])][0 if r[2] == "error" else 1] += 1
    for k, (e, w) in sorted(c.items(), key=lambda kv: -sum(kv[1]))[:40]:
        print(f"  {e:6d} {w:6d}  {k}")
    return E, W


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--summary", action="store_true")
    ap.add_argument("--counts", action="store_true")
    ap.add_argument("--file", nargs="+")
    ap.add_argument("--failing", metavar="OUT", help="run all, write the TUs with errors (one per line) to OUT; no tsv")
    ap.add_argument("--kind")
    ap.add_argument("-j", type=int, default=int(os.environ.get("SOA_JOBS", "4")))
    ap.add_argument("--clang", default=os.environ.get("CLANG", "clang"))
    a = ap.parse_args()

    if a.summary:
        table, nfiles, nfail = read_tsv()
        if a.kind:
            for r in table:
                if r[3] == a.kind:
                    print("\t".join(map(str, r)))
            return
        summary(table, nfiles, nfail)
        return
    if a.file:
        files = [pathlib.Path(f).resolve() for f in a.file]
        table, failed = run(files, a.j, a.clang)
        for r in table:
            print(f"{r[0]}:{r[1]}: {r[2]} [{r[3]}] {r[4]}" + (f"  (in {r[5]})" if r[5] else ""))
        print(f"-- {len(files)} files, {len(failed)} with errors")
        return
    files = portsrc.sources()
    table, failed = run(files, a.j, a.clang)
    if a.failing:
        pathlib.Path(a.failing).write_text("".join(f + "\n" for f in sorted(failed)))
        print(f"hostcheck: {len(failed)} of {len(files)} TUs fail -> {a.failing}")
        return
    if a.counts:   # read-only: leaves the tsv of the last full run alone
        E = sum(1 for r in table if r[2] == "error")
        print(f"{E} {len(table) - E} {len(failed)} {len(files)}")
        return
    write_tsv(table, failed, len(files))
    summary(table, len(files), len(failed))
    print(f"\nwrote {soapaths.rel(TSV)}")


if __name__ == "__main__":
    main()
