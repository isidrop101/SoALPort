"""Where everything is.  Every script of port/tools takes its paths from here.

  PORT     this repository's port/ folder
  ORIGINAL the decompilation (src/, include/, config/, configure.py, orig/, build/): $SOAL_DECOMP, else ../SoALDecomp
  DECOMP   the same with the patches of port/patches/ on it: .patched/ (port/tools/patches.py), brought up to date here
  WORK     builds, logs, screenshots of the run scripts: $SOA_WORK, else work/
  REPORTS  what the check tools write (.reports/): generated, may quote game data, never committed
  TOOLS    optional, $SOAL_TOOLS: a folder with decoders of the disc's files and the tables of the tracker.  It is not published;
           None without it, and only the tools that call need_tools() stop.

  VERSION  the version of the game: $SOA_VERSION = GEAE8P (America, the default), GEAJ8P (Japan) or GEAP8P (Europe)

The variables can also stand in local.env (local.env.example); the environment wins.

Paths in reports and tables are written `port/...` for a file of this repository and `src/...`, `include/...` for one of the
decomp: rel() makes them, locate() reads them back.
"""
import os
import pathlib
import sys

PORT = pathlib.Path(__file__).resolve().parents[1]
REPO = PORT.parent


def _local_env():
    """local.env: KEY=value lines, for what is not set in the environment."""
    path = REPO / "local.env"
    for line in path.read_text(encoding="utf-8").splitlines() if path.exists() else ():
        key, eq, value = line.partition("=")
        if eq and not key.startswith("#"):
            os.environ.setdefault(key.strip(), value.strip())


_local_env()
ORIGINAL = pathlib.Path(os.environ.get("SOAL_DECOMP") or REPO.parent / "SoALDecomp").resolve()
DECOMP = REPO / ".patched"
WORK = pathlib.Path(os.environ.get("SOA_WORK") or REPO / "work").resolve()
REPORTS = REPO / ".reports"
REPORTS.mkdir(exist_ok=True)
TOOLS = pathlib.Path(os.environ["SOAL_TOOLS"]).resolve() if os.environ.get("SOAL_TOOLS") else None

VERSION = os.environ.get("SOA_VERSION") or "GEAE8P"
if VERSION not in ("GEAE8P", "GEAJ8P", "GEAP8P"):
    sys.exit(f"SOA_VERSION={VERSION}: GEAE8P, GEAJ8P or GEAP8P")

if not (ORIGINAL / "configure.py").exists():
    sys.exit(f"no decomp at {ORIGINAL}: clone it next to this repository or set SOAL_DECOMP")
import patches  # noqa: E402
_bad = patches.sync(ORIGINAL)
if _bad:
    sys.exit("port/patches/:\n  " + "\n  ".join(_bad))
for _p in ((TOOLS / "tools" / "gamedata",) if TOOLS else ()) + (DECOMP / "tools", PORT / "tools"):
    if str(_p) not in sys.path:
        sys.path.append(str(_p))


def need_tools():
    """For a tool that cannot work without TOOLS."""
    if TOOLS is None or not TOOLS.exists():
        sys.exit(f"{pathlib.Path(sys.argv[0]).name} needs the disc decoders of $SOAL_TOOLS, which are not part of this repository")
    return TOOLS


def report(name):
    """The path of a generated report."""
    return REPORTS / name


def rel(path):
    """`port/...` or a path from the decomp's root; a path outside both comes back absolute."""
    p = pathlib.Path(os.path.abspath(path)) if os.path.isabs(path) else locate(path)
    for root in (DECOMP, REPO, ORIGINAL):
        if p.is_relative_to(root):
            return str(p.relative_to(root))
    return str(p)


def locate(name):
    """The file of a rel() name."""
    name = str(name)
    if os.path.isabs(name):
        return pathlib.Path(name)
    return (REPO if name == "port" or name.startswith("port/") else DECOMP) / name


def glob(pattern):
    """The files of a rel()-style pattern."""
    return (REPO if pattern.startswith("port/") else DECOMP).glob(pattern)
