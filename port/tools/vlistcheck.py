#!/usr/bin/env python3
"""vlistcheck.py -- halfword reads of a Ninja VERTEX-chunk list that the PC loader breaks.

    python3 port/tools/vlistcheck.py [-v] [FILE.c ...]   default: every PC game/engine TU
    exit 1 when a file with an UNCLASSIFIED halfword access in a vertex-list context is found

WHY.  port/sdk/loader_nj.c swaps a chunk VERTEX list (NJS_CNK_MODEL.vlist) as u32 WORDS
(header `size<<16|flags<<8|type`, then `nb<<16|idx0`, then float/colour words), and a
POLYGON list (plist) as u16 halfwords.  The game's walkers read a vlist header as BE
halfwords ({size, head, nb, idx0} at +0/+2/+4/+6), which on the host are the OTHER half of
each word.  A halfword read of a vlist must go through NJVL16(p) / NJVL16S(p) (port/include/hooks/nj_ptr.h:
`p ^ 2` on the host); a write of a header field too.  The u32 readers (njCnkNormalVlistU4a,
njCnkStormVertexList, the shape-blend functions) are right as they are.

WHAT IT FLAGS.  A file is in a "vertex-list context" when it names the vlist machinery
(`->vlist`, njCnkFind*, njCnkGetVertexList, njCnkVtx*, VtxHdr/VList/CnkVtx views, the vertex
word-size tables).  In such a file every 16-bit access that is not already an NJVL16 line is
listed: `*(s16*)x` / `*(u16*)x`, and a dereference / index / post-increment of a variable declared
`s16*` / `u16*`.  A file with such a line and no entry in VERDICT below fails the run: classify it
(it reads a plist: fine; it reads a vlist: convert; it is a GC quirk: say so) and add the verdict.

LIMITS.  It is a text heuristic over files, not functions: a file in VERDICT is trusted for all its lines, so
compare the line list of -v when you touch one.  Not seen: a vlist reached through a `void*` or `u32*` that is
cast late, a view STRUCT with s16 members laid over a vlist header, a raw byte offset.  It says nothing about
the polygon lists (halfwords on both builds).
"""
import argparse
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
sys.path.insert(0, str(soapaths.PORT / "tools"))
import portsrc  # noqa: E402

CONTEXT = re.compile(
    r"->vlist\b|\bvlist\b|njCnkFind(Nth|Range)?\b|njCnkGetVertex(List|Pos)|njCnkCacheVertex|njCnkVtx[A-Z]\w*\("
    r"|VtxHdr|VList\b|CnkVtx(Chunk|Info)|BtlVtxInfo|VertexWordSize|VertexSize|njCnkVertexList")
PTR16 = re.compile(r"\b(?:u16|s16|short|unsigned short)\s*\*\s*(\w+)")
CAST16 = re.compile(r"\*\s*\(\s*(?:u16|s16|short|unsigned short)\s*\*\s*\)")

# path (under src/) -> verdict.  'ok:' = not a vlist halfword read (plist / text / other), 'fixed:' = converted
# to NJVL16*, 'quirk:' = reads the vlist as halfwords on purpose and is left as is (see the reason).
VERDICT = {
    # not a vlist halfword read, or converted already
    "game/model/nj_chunk_edit.c": "mixed: njCnkFind / FindNth: vertex branch converted, polygon branch halfwords; njCnkFindRange(8): tiny texture (polygon) chunks",
    "game/field/weather/fld_sky_cloud_wipe.c": "mixed: vlist header read (FldCloudVList.n) and writes (FldVtxHdr n/nv, the strip builder) converted; strip-index (plist) halfwords as is",
    "ninja/cnk/njCnkDrawModelU3a.c": "ok: u32 vlist walker; plist halfwords (U3a)",
    "ninja/cnk/njCnkDrawModelU3b.c": "ok: u32 vlist walker; plist halfwords (U3b)",
    "ninja/cnk/njCnkDrawModelU4a.c": "ok: u32 vlist walker; plist halfwords (U4a)",
    "ninja/cnk/njCnkDrawModelU4b.c": "ok: u32 vlist walker; plist halfwords (U4b)",
    "ninja/cnk/njCnkDrawModelU15d.c": "ok: plist halfwords (material, strips)",
    "ninja/cnk/njCnkDrawModelU15e.c": "ok: plist halfwords (material, strips)",
    "ninja/cnk/njCnkDrawModelU15f.c": "ok: plist halfwords (material, strips)",
    "game/effect/eff_core.c": "ok: false positive (local s16 uv[8])",
    "game/battle/effect/btl_effect_cmd_model.c": "ok: strips and texture chunks of the polygon list",
    "ninja/cnk/njCnkDrawModelU13.c": "ok: u32 vlist walker; plist halfwords",
    "game/battle/model/btl_node_mesh_swap.c": "ok: swaps the vlist/plist SLOTS (handles), reads no header",
    "game/battle/btl_unit_misc.c": "ok: false positive (s16* out parameters)",
    "game/collision/hit_sort_box.c": "ok: attr of njChunkFind(0x11..0x17), a polygon chunk",
    "game/model/nj_vertex_copy.c": "ok: njChunkFind/FindNext walk the POLYGON list (halfwords on both builds)",
    "game/gfx/gfx_screen_fade.c": "ok: polygon-list walker",
    "game/effect/eff_model_table.c": "ok: plist (material chunks)",
    "game/model/nj_storm.c": "ok: u32 vlist walker; plist halfwords",
    "game/battle/stage/btl_stage_model.c": "quirk: btlVtxAlphaApply reads p[0]=type,p[1]=size of the vlist head: on the GC that is size/type"
                                  " (BE {size, head}); the host's p[0..1] are the real head/size, so the host does what was meant;"
                                  " do not convert (it would copy the GC garbage / a divide by zero)",
    "ninja/cnk/njObjScan.c": "ok: u32 vlist walker; plist halfwords",
    "ninja/fbfx/fbfx.c": "ok: u32 vlist walker; plist halfwords",
}


def strip(src):
    src = re.sub(r"/\*.*?\*/", lambda m: "\n" * m.group(0).count("\n"), src, flags=re.S)
    return re.sub(r"//[^\n]*", "", src)


def scan(path):
    """-> (in_context, [(line_no, text)]) of unconverted 16-bit accesses"""
    raw = path.read_text(errors="replace")
    src = strip(raw)
    ctx = bool(CONTEXT.search(src))
    names = set(PTR16.findall(src))
    pats = [CAST16]
    for n in names:
        pats.append(re.compile(r"(?<![\w.>])\*\s*%s\b|(?<![\w.>])%s\s*\[|\*\s*\+\+\s*%s\b" % (n, n, n)))
    hits = []
    for i, ln in enumerate(src.splitlines(), 1):
        if "NJVL16" in ln or "NJ_VL16" in ln:
            continue
        if any(p.search(ln) for p in pats):
            hits.append((i, ln.strip()))
    return ctx, hits


def main():
    ap = argparse.ArgumentParser(description=__doc__.split("\n")[0])
    ap.add_argument("files", nargs="*")
    ap.add_argument("-v", action="store_true", help="list the lines of classified files too")
    a = ap.parse_args()
    src_root = ROOT / "src"
    files = [pathlib.Path(f).resolve() for f in a.files] if a.files else portsrc.sources()
    new = 0
    seen = set()
    for f in files:
        try:
            rel = str(f.relative_to(src_root))
        except ValueError:
            continue
        ctx, hits = scan(f)
        if not (ctx and hits):
            continue
        seen.add(rel)
        v = VERDICT.get(rel)
        if v is None:
            new += 1
            print("UNCLASSIFIED %s" % rel)
            for n, t in hits[:12]:
                print("    %d: %s" % (n, t[:110]))
        elif a.v:
            print("%-12s %s -- %s" % (v.split(":")[0], rel, v.split(":", 1)[1].strip()))
            for n, t in hits[:12]:
                print("    %d: %s" % (n, t[:110]))
    if not a.files:
        stale = sorted(k for k in VERDICT if k not in seen)
        if stale and a.v:
            print("note: VERDICT entries with no remaining hit (tool or file changed, review): " + ", ".join(stale))
    print("vlistcheck: %d unclassified file(s)" % new)
    return 1 if new else 0


if __name__ == "__main__":
    sys.exit(main())
