#!/usr/bin/env python3
"""Whole-file PC overrides: port/override/<path under src> is compiled INSTEAD of
src/<path> by the port build (port/tools/portsrc.py, hostcheck.py, srclist.py).

  python3 port/tools/overrides.py --new src/game/x/y.c   copy the src file, stamp its blob
  python3 port/tools/overrides.py --restamp src/x/y.c    re-stamp the override of src/x/y.c AFTER you mirrored a src edit into it
                                                         (refused while lines of that edit are missing in it; --force)
  python3 port/tools/overrides.py --check                list overrides, flag DRIFT (exit 1)
  python3 port/tools/overrides.py --diff [path]          unified diff override vs its src
  python3 port/tools/overrides.py --counts               one line `N drifted changed_lines`

Each override's FIRST line is the stamp, written by --new and never edited by hand:
    /* override-of: src/game/x/y.c blob <git hash-object of the original> */
DRIFT = the src original's current `git hash-object` differs from the stamp: the
matching tree changed the file after the override was copied, so the override
must be re-made (--new again, then re-apply the PC delta from --diff output).

The rule (port/README.md): a file that keeps lines of the original is a patch
(port/tools/patches.py); an override is for one that is written anew.

Limits: it does not say whether the delta is correct, or whether the override is still needed (a later src/ fix can make it
superfluous: delete it then).  The delta count ignores the stamp line.
"""
import argparse
import collections
import difflib
import pathlib
import re
import subprocess
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
OV = soapaths.PORT / "override"
STAMP = re.compile(r"^/\* override-of: (src/\S+) blob ([0-9a-f]{40}) \*/$")


def blob(path):
    return subprocess.run(["git", "-C", str(ROOT), "hash-object", str(path)],
                          capture_output=True, text=True, check=True).stdout.strip()


def overrides():
    return sorted(p for p in OV.rglob("*") if p.is_file() and p.suffix in (".c", ".h"))


def read(p):
    return p.read_text(errors="surrogateescape")


def status(p):
    """-> (src_rel, recorded, current or None, delta_lines, problem)"""
    lines = read(p).split("\n")
    m = STAMP.match(lines[0]) if lines else None
    exp = "src/" + str(p.relative_to(OV))
    if not m:
        return exp, None, None, 0, "no stamp line"
    rel, rec = m.group(1), m.group(2)
    if rel != exp:
        return rel, rec, None, 0, f"stamp names {rel}, path says {exp}"
    src = soapaths.locate(rel)
    if not src.exists():
        return rel, rec, None, 0, "src original is gone"
    cur = blob(src)
    orig = read(src).split("\n")
    delta = sum(1 for l in difflib.unified_diff(orig, lines[1:], lineterm="", n=0)
                if l[:1] in "+-" and not l.startswith(("+++", "---")))
    return rel, rec, cur, delta, None if cur == rec else "DRIFT"


def not_carried(p):
    """Lines of the src edit since the stamp that the override does not follow: old src lines it still has, new ones it lacks.
    A PC line in the middle of the edit is listed too.  The old src is the stamped blob, or HEAD's when git does not hold it."""
    rel, rec, _cur, _delta, _prob = status(p)
    if not rec or not (soapaths.locate(rel)).exists():
        return []
    for what in (["cat-file", "blob", rec], ["show", f"HEAD:{rel}"]):
        r = subprocess.run(["git", "-C", str(soapaths.ORIGINAL), *what], capture_output=True)
        if r.returncode == 0:
            break
    else:
        return [f"? neither the stamped blob nor HEAD:{rel} is in git"]
    old = collections.Counter(l.strip() for l in r.stdout.decode(errors="surrogateescape").split("\n"))
    new = collections.Counter(l.strip() for l in read(soapaths.locate(rel)).split("\n"))
    pc = collections.Counter(l.strip() for l in read(p).split("\n")[1:])
    stale = (old - new) & (pc - new)
    missing = (new - old) & (new - pc)
    return [f"- {l}" for l in stale if len(l) > 1] + [f"+ {l}" for l in missing if len(l) > 1]


def snapshot():
    """{override path: stamp current?} -- take it BEFORE a mechanical src/ rewrite."""
    return {p: status(p)[4] is None for p in overrides()}


def restamp_if_clean(before, dry_run=False):
    """After a mechanical rewrite applied to src/ AND port/ alike (tools/rename.py): re-stamp every override that was clean
    in `before` and now reads DRIFT -- the rewrite moved the original's blob, not the PC delta.  An override already
    drifted before, or one that lacks a line of the rewrite, is returned in `left`, never re-stamped.
    -> (restamped, left) as repo-relative paths."""
    restamped, left = [], []
    for p, clean in before.items():
        rel, rec, cur, delta, prob = status(p)
        if prob != "DRIFT":
            continue
        if not clean or not_carried(p):
            left.append(str(soapaths.rel(p)))
            continue
        restamped.append(str(soapaths.rel(p)))
        if not dry_run:
            lines = read(p).split("\n")
            lines[0] = f"/* override-of: {rel} blob {cur} */"
            p.write_text("\n".join(lines), errors="surrogateescape")
    return restamped, left


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("--new", metavar="SRC")
    ap.add_argument("--restamp", metavar="SRC")
    ap.add_argument("--force", action="store_true", help="--restamp although lines of the src edit differ")
    ap.add_argument("--check", action="store_true")
    ap.add_argument("--counts", action="store_true")
    ap.add_argument("--diff", nargs="?", const="", metavar="PATH")
    a = ap.parse_args()

    if a.restamp:
        # for a src/ edit that is NOT a PC delta (a macro conversion applied to both copies): the override keeps its
        # own PC lines, only the stamp moves.  Review `--diff` first: restamping a real drift hides it.
        src = (soapaths.locate(a.restamp)).resolve()
        rel = str(soapaths.rel(src))
        dst = OV / rel[4:]
        lines = read(dst).split("\n")
        if not STAMP.match(lines[0]):
            sys.exit(f"{soapaths.rel(dst)}: no stamp line")
        open_lines = not_carried(dst)
        if open_lines and not a.force:
            sys.exit(f"{soapaths.rel(dst)}: not stamped, {len(open_lines)} line(s) of the src edit are not carried over "
                     "(-: old line still there, +: new line missing).  When they are PC lines: --force\n  "
                     + "\n  ".join(open_lines[:20]))
        lines[0] = f"/* override-of: {rel} blob {blob(src)} */"
        dst.write_text("\n".join(lines), errors="surrogateescape")
        print(f"restamped {soapaths.rel(dst)}")
        return
    if a.new:
        src = (soapaths.locate(a.new)).resolve()
        rel = str(soapaths.rel(src))
        if not rel.startswith("src/"):
            sys.exit("--new takes a path under src/")
        dst = OV / rel[4:]
        if dst.exists():
            sys.exit(f"{soapaths.rel(dst)} exists (delete it first to re-copy)")
        dst.parent.mkdir(parents=True, exist_ok=True)
        dst.write_text(f"/* override-of: {rel} blob {blob(src)} */\n" + read(src), errors="surrogateescape")
        print(f"wrote {soapaths.rel(dst)}; now change only the PC lines, then "
              f"python3 port/tools/overrides.py --check")
        return
    if a.diff is not None:
        for p in overrides():
            if a.diff and a.diff not in str(p):
                continue
            rel = status(p)[0]
            orig = read(soapaths.locate(rel)).split("\n") if (soapaths.locate(rel)).exists() else []
            sys.stdout.writelines(l + "\n" for l in difflib.unified_diff(
                orig, read(p).split("\n")[1:], rel, str(soapaths.rel(p)), lineterm=""))
        return
    rows = [(p, *status(p)) for p in overrides()]
    bad = [r for r in rows if r[5]]
    if a.counts:
        print(f"{len(rows)} {len(bad)} {sum(r[4] for r in rows)}")
        return
    for p, rel, rec, cur, delta, prob in rows:
        print(f"{'OK   ' if not prob else prob + ' ':6} {soapaths.rel(p)}  ({delta} changed lines)")
    print(f"overrides: {len(rows)}, problems: {len(bad)}")
    sys.exit(1 if bad else 0)


if __name__ == "__main__":
    main()
