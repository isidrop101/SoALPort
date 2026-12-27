#!/usr/bin/env python3
"""port/tools/patches.py: a patch goes on, moves with its lines, and is refused when they changed or stand at two places."""
import pathlib
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import patches as p  # noqa: E402

OLD = "".join(f"line {i};\n" for i in range(20)).replace("line 10;", "x = a / b;")
NEW = OLD.replace("x = a / b;", "x = PPCDIV(a, b);")
P = p.make("src/a.c", OLD, NEW)
assert p.apply(OLD, P) == NEW
assert p.apply("new;\n" + OLD, P) == "new;\n" + NEW                       # moved
assert p.apply(OLD.replace("a / b", "a / c"), P) is None                  # the line itself changed
assert p.apply(OLD.replace("line 9;", "line 9; // y"), P) is None         # its neighbour changed
assert p.apply(OLD + OLD, P) is None                                      # two places: no guess
twice = "f();\n" * 9 + "g(1);\n" + "f();\n" * 9 + "g(1);\n"
assert p.apply(twice, p.make("b.c", twice, twice[:-6] + "g(2);\n")) == twice[:-6] + "g(2);\n"   # the same file: by its line number
assert p.apply("a\nb", p.make("c.c", "a\nb", "a\nc")) == "a\nc"           # no newline at the end

with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    dec, p.PATCHES, p.TREE = d / "dec", d / "patches", d / "tree"
    p.STATE = p.TREE / "state.json"
    (dec / "src").mkdir(parents=True), (dec / "include").mkdir()
    a = dec / "src/a.c"
    a.write_text(OLD), (dec / "src/b.c").write_text("b"), p.write(p.PATCHES / "src/a.c.patch", P)
    assert p.sync(dec) == [] and p.read(p.TREE / "src/a.c") == NEW and (p.TREE / "src/b.c").is_symlink()
    a.write_text("new;\n" + OLD)
    assert p.sync(dec) == [] and p.read(p.TREE / "src/a.c") == "new;\n" + NEW
    (p.TREE / "src/a.c").write_text("mine")
    a.write_text(OLD)
    assert "not saved" in p.sync(dec)[0] and p.read(p.TREE / "src/a.c") == "mine"      # an edit is never written over
    (p.TREE / "src/a.c").unlink()
    a.write_text(OLD.replace("a / b", "a / c"))
    assert "does not fit" in p.sync(dec)[0]
    a.write_text(OLD), (dec / "src/b.c").unlink()
    assert p.sync(dec) == [] and not (p.TREE / "src/b.c").is_symlink()
print("OK patches")
