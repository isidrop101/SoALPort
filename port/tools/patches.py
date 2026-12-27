#!/usr/bin/env python3
"""What the port changes in the decomp's source: one patch per file in port/patches/, put on copies in .patched/.

The decomp is plain C for the GameCube.  The port needs some lines to be different: a pointer slot in data from the disc stays 4 bytes
(NJPTR), numbers from the disc are swapped (BE32, ...), a division by zero gives what the PowerPC gives (PPCDIV).  The macros are in
port/include/hooks/.  .patched/ looks like the decomp: links to its files, and a patched copy where port/patches/ has a patch.
port/tools/soapaths.py brings it up to date whenever a tool or CMake starts, and stops when a patch no longer fits.

  python3 port/tools/patches.py check          does every patch fit?
  python3 port/tools/patches.py save           you edited a file in .patched/src or .patched/include: write its patch again
  python3 port/tools/patches.py edit FILE      make a file without a patch editable (src/... or include/...); then `save`
  python3 port/tools/patches.py merge [FILE]   the decomp changed the lines of a patch: 3-way merge into .patched/; then `save`

A file with a whole-file override (port/override/) needs no patch.
"""
import difflib
import fcntl
import hashlib
import json
import os
import pathlib
import re
import subprocess
import sys

PORT = pathlib.Path(__file__).resolve().parents[1]
PATCHES = PORT / "patches"
TREE = PORT.parent / ".patched"
STATE = TREE / "state.json"
PARTS = ("src", "include")
HEAD = re.compile(r"^index ([0-9a-f]{40})$", re.M)


def read(p):
    return p.read_text(encoding="utf-8", errors="surrogateescape")


def write(p, t):
    """Whole or not at all: a build may read the tree meanwhile."""
    p.parent.mkdir(parents=True, exist_ok=True)
    tmp = p.with_name(p.name + ".new")
    tmp.write_text(t, encoding="utf-8", errors="surrogateescape")
    os.replace(tmp, p)


def sha(t):
    return hashlib.sha1(t.encode("utf-8", "surrogateescape")).hexdigest()


def blob(t):
    b = t.encode("utf-8", "surrogateescape")
    return hashlib.sha1(b"blob %d\0" % len(b) + b).hexdigest()


def patches():
    """{file of the decomp: its patch}"""
    return {str(p.relative_to(PATCHES))[:-6]: p for p in sorted(PATCHES.rglob("*.patch"))}


def make(name, old, new):
    d = "".join(l if l.endswith("\n") else l + "\n\\ No newline at end of file\n" for l in difflib.unified_diff(
        old.splitlines(True), new.splitlines(True), "a/" + name, "b/" + name, n=2))
    return f"index {blob(old)}\n{d}" if d else ""


def apply(old, patch):
    """The patched text, or None.  Every old line of a hunk has to be there, the same.  In the file the patch was made for, a hunk
    goes to its line number; in a changed one its lines must stand at one place only."""
    lines, out, at, shift = old.split("\n"), [], 0, 0
    same = HEAD.search(patch).group(1) == blob(old)
    for h in re.split(r"(?m)^(?=@@ )", patch)[1:]:
        head, _, body = h.partition("\n")
        n = int(re.match(r"@@ -(\d+)", head).group(1))
        rows = [r for r in body.split("\n")[:-1] if not r.startswith("\\")]
        src = [r[1:] for r in rows if r[0] in " -"]
        want = n - 1 + shift
        hits = [i for i in range(at, len(lines) - len(src) + 1) if lines[i:i + len(src)] == src]
        if not hits or len(hits) > 1 and not same:
            return None
        i = min(hits, key=lambda k: abs(k - want))
        shift += i - want
        out += lines[at:i] + [r[1:] for r in rows if r[0] in " +"]
        at = i + len(src)
    return "\n".join(out + lines[at:])


def sync(decomp):
    """Bring .patched/ up to date -> [what is wrong]"""
    TREE.mkdir(exist_ok=True)
    with open(TREE / ".lock", "w") as lock:
        fcntl.flock(lock, fcntl.LOCK_EX)
        return _sync(decomp)


def _sync(decomp):
    state = json.loads(STATE.read_text()) if STATE.exists() else {}
    have, bad, new = patches(), [], {}
    files = {}
    for part in PARTS:
        for d, _, fs in os.walk(decomp / part):
            for f in fs:
                p = pathlib.Path(d, f)
                files[str(p.relative_to(decomp))] = p
    for name, pf in have.items():
        if name not in files:
            bad.append(f"{name}: the decomp has no such file any more")
            continue
        dst, src = TREE / name, files[name]
        key = [str(src), src.stat().st_mtime_ns, pf.stat().st_mtime_ns]
        old = state.get(name)
        if old and dst.is_file() and not dst.is_symlink():
            mt = dst.stat().st_mtime_ns
            if old["key"] == key and old["out"] == mt:
                new[name] = old
                continue
            if old["out"] != mt and sha(read(dst)) != old["sha"]:
                bad.append(f"{name}: .patched/ holds an edit that is not saved (patches.py save)")
                new[name] = old
                continue
        text = apply(read(src), read(pf))
        if text is None:
            bad.append(f"{name}: the patch does not fit any more (patches.py merge {name})")
            continue
        if dst.is_symlink():
            dst.unlink()
        if not dst.exists() or read(dst) != text:
            write(dst, text)
        new[name] = {"key": key, "out": dst.stat().st_mtime_ns, "sha": sha(text)}
    for name, src in files.items():
        dst = TREE / name
        if name in new or any(b.startswith(name + ":") for b in bad):
            continue
        if dst.is_symlink() and os.readlink(dst) == str(src):
            continue
        if dst.exists() and not dst.is_symlink() and name not in state:
            bad.append(f"{name}: .patched/ has a copy without a patch (patches.py save)")
            continue
        dst.parent.mkdir(parents=True, exist_ok=True)
        if dst.is_symlink() or dst.exists():
            dst.unlink()
        dst.symlink_to(src)
    for part in PARTS:                                   # links to files that are gone
        for d, _, fs in os.walk(TREE / part):
            for f in fs:
                p = pathlib.Path(d, f)
                if p.is_symlink() and not p.exists():
                    p.unlink()
    for p in decomp.iterdir():                           # config/, build/, orig/, tools/, configure.py ...
        dst = TREE / p.name
        if p.name in PARTS or p.name == ".git" or dst.is_symlink() and os.readlink(dst) == str(p):
            continue
        if dst.is_symlink():
            dst.unlink()
        if not dst.exists():
            dst.symlink_to(p)
    if new != state:
        write(STATE, json.dumps(new, indent=0))
    return bad


def real_files():
    for part in PARTS:
        for p in sorted((TREE / part).rglob("*.[ch]")):
            if not p.is_symlink():
                yield str(p.relative_to(TREE)), p


def save(decomp):
    for name, p in real_files():
        old, new, pf = read(decomp / name), read(p), PATCHES / (name + ".patch")
        if "<<<<<<< " in new:
            sys.exit(f"{name}: there is still a conflict in it")
        t = make(name, old, new)
        if t and (not pf.exists() or read(pf) != t):
            assert apply(old, t) == new, name
            write(pf, t)
            print("wrote", pf.relative_to(PORT.parent))
        elif not t:
            if pf.exists():
                pf.unlink()
                print("no difference left:", name)
            p.unlink()
    STATE.unlink(missing_ok=True)


def merge(decomp, only):
    for name, pf in patches().items():
        src = decomp / name
        if only and name not in only or not src.exists() or apply(read(src), read(pf)) is not None:
            continue
        old = subprocess.run(["git", "-C", str(decomp), "cat-file", "blob", HEAD.search(read(pf)).group(1)], capture_output=True)
        if old.returncode:
            print(f"{name}: git no longer has the version the patch was made for; put the patch in by hand (patches.py edit {name})")
            continue
        old = old.stdout.decode("utf-8", "surrogateescape")
        a, b = TREE / "merge.old", TREE / "merge.ours"
        write(a, old)
        write(b, apply(old, read(pf)))
        r = subprocess.run(["git", "merge-file", "-p", "-L", "port", "-L", "before", "-L", "decomp", str(b), str(a), str(src)], capture_output=True)
        dst = TREE / name
        if dst.is_symlink():
            dst.unlink()
        write(dst, r.stdout.decode("utf-8", "surrogateescape"))
        a.unlink(), b.unlink()
        print(f".patched/{name}: " + (f"{r.returncode} conflicts, edit it" if r.returncode else "merged, look at it") + ", then patches.py save")


def main():
    env = PORT.parent / "local.env"   # not soapaths: it imports this file and stops at the first bad patch
    for line in env.read_text(encoding="utf-8").splitlines() if env.exists() else ():
        if line.startswith("SOAL_DECOMP="):
            os.environ.setdefault("SOAL_DECOMP", line.partition("=")[2].strip())
    decomp = pathlib.Path(os.environ.get("SOAL_DECOMP") or PORT.parent.parent / "SoALDecomp").resolve()
    cmd, rest = (sys.argv[1:2] or [""])[0], sys.argv[2:]
    if cmd == "check":
        bad = sync(decomp)
        print("\n".join(bad + [f"patches: {len(patches())} patches, {len(bad)} problems"]))
        sys.exit(bool(bad))
    elif cmd == "save":
        save(decomp)
        sys.exit("\n".join(sync(decomp)) or None)
    elif cmd == "edit" and rest:
        for name in rest:
            t = read(decomp / name)
            if (TREE / name).is_symlink():
                (TREE / name).unlink()
                write(TREE / name, t)
            print(f"edit .patched/{name}, then patches.py save")
    elif cmd == "merge":
        merge(decomp, rest)
    else:
        sys.exit(__doc__)


if __name__ == "__main__":
    main()
