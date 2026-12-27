#!/usr/bin/env python3
"""port/tools/overrides.py: --restamp refuses a twin that does not have the src edit; the PC lines do not count."""
import pathlib
import subprocess
import sys
import tempfile

sys.path.insert(0, str(pathlib.Path(__file__).resolve().parent))
import overrides as o  # noqa: E402
import soapaths  # noqa: E402

with tempfile.TemporaryDirectory() as d:
    d = pathlib.Path(d)
    o.ROOT, o.OV = d, d / "port/override"
    soapaths.REPO = soapaths.DECOMP = soapaths.ORIGINAL = d
    src, twin = d / "src/game/a.c", d / "port/override/game/a.c"
    src.parent.mkdir(parents=True), twin.parent.mkdir(parents=True)
    git = lambda *a: subprocess.run(["git", "-C", str(d), "-c", "user.name=t", "-c", "user.email=t@t", *a], check=True, capture_output=True)  # noqa: E731
    git("init", "-q")
    old = "int a;\nint unk04;\nint b;\nint z;\n"
    src.write_text(old)
    git("add", "."), git("commit", "-q", "--no-gpg-sign", "-m", "x")
    twin.write_text(f"/* override-of: src/game/a.c blob {o.blob(src)} */\n" + old.replace("int z;", "long z; /* PC */"))
    assert o.status(twin)[4] is None and o.not_carried(twin) == []
    before = o.snapshot()
    src.write_text(old.replace("unk04", "speed"))
    assert o.not_carried(twin) == ["- int unk04;", "+ int speed;"], o.not_carried(twin)
    assert o.restamp_if_clean(before) == ([], ["port/override/game/a.c"])
    twin.write_text(twin.read_text().replace("unk04", "speed"))
    assert o.not_carried(twin) == [] and o.restamp_if_clean(before)[0] and o.status(twin)[4] is None
print("OK overrides")
