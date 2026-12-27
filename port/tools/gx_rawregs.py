#!/usr/bin/env python3
"""Inventory every raw GX hardware access outside src/dolphin (PC-port blockers).

Aurora implements the Dolphin GX API, so anything that pokes the write-gather
FIFO (0xCC008000), a CP/PE/VI register or the GXData shadow directly cannot run
on PC.  This scans src/game, src/ninja and src/musyx for:

  vertex   GXWGFifo.<t> = ...   inside a GXBegin stream that should be a GXVert
                                call (dolphin/gx/GXVert.h) -- every such run is
                                a conversion still owed
  bp/xf/cp register loads: GX_BP_LOAD_REG / GX_XF_LOAD_REG(S) / GX_CP_LOAD_REG,
                                or the hand-written 0x61 / 0x10 / 0x08 opcode
                                store sequences
  mmio     a 0xCC00xxxx literal, __peReg / __cpReg / __piReg
  gxdata   gx->field in a file that includes gx_hw.h (GXData shadow state,
           SDK-internal; files with a local `gx` variable are not matched)

and writes .reports/port_gx_rawregs.tsv (file, function, line, kind, register,
detail, pc_replacement, fence).  It does NOT prove a site is unreachable on PC
(a debug-only watchdog may simply be dropped): `pc_replacement` is the GX API
call that supersedes it, or "drop" when Aurora has no GP-level equivalent.  It
does not scan src/dolphin (replaced wholesale by Aurora).

    python3 port/tools/gx_rawregs.py            # rewrite .reports/port_gx_rawregs.tsv
    python3 port/tools/gx_rawregs.py --check    # exit 1 if the TSV is stale
"""
import os, re, sys

import soapaths  # noqa: E402
ROOT = str(soapaths.DECOMP)
OUT = str(soapaths.report("port_gx_rawregs.tsv"))

STORE = re.compile(r"^\s*GXWGFifo\.(f32|u32|u16|u8|s16|s8|s32)\s*=\s*(.*?);")
MACRO = re.compile(r"\b(GX_BP_LOAD_REG|GX_XF_LOAD_REGS?|GX_CP_LOAD_REG)\((.*)\)")
MMIO = re.compile(r"0x[cC][cC]0[0-9a-fA-F]{5}\b|\b__(?:pe|cp|pi|vi)Reg\b")
GXDATA = re.compile(r"\bgx->(\w+)")
FUNC = re.compile(r"^[A-Za-z_][\w \*]*?\b([A-Za-z_]\w*)\s*\([^;]*$")

# BP register id -> (name, pc replacement).  Only the ones the repo touches.
BP = {
    0x23: ("RAS perf select 0", "GXSetGPMetric (drop: GP perf counters do not exist on PC)"),
    0x24: ("RAS perf select 1", "GXSetGPMetric (drop)"),
    0x67: ("PE perf select",    "GXSetGPMetric (drop)"),
}
XF = {0x1006: ("XF perf select", "GXSetGPMetric (drop)")}

# Files that port/include/dolphin/gx covers (for the `fence` column).
def in_fence(rel):
    r = rel.replace("\\", "/")
    return (r.startswith("src/ninja/") and r not in (
        "src/ninja/cnk/njCnkSetMaterial.c", "src/ninja/gfx/gfxInit.c")) or r in (
        "src/game/gfx/gp_check.c", "src/game/gfx/gfx_text.c", "src/game/model/nj_storm.c")


def num(s):
    try:
        return int(s.strip().rstrip("uUlL"), 0)
    except ValueError:
        return None


def enclosing(lines, i):
    for j in range(i, -1, -1):
        l = lines[j]
        if l and not l[0].isspace() and l.rstrip().endswith("{"):
            m = FUNC.match(l.rstrip()[:-1].rstrip())
            if m:
                return m.group(1)
    return "-"


def decode_seq(stores):
    """stores: [(type, expr)] starting at an opcode byte -> list of (kind, reg, detail, repl)"""
    out, i = [], 0
    while i < len(stores):
        t, e = stores[i]
        op = num(e) if t == "u8" else None
        if op == 0x61 and i + 1 < len(stores):
            w = num(stores[i + 1][1])
            reg = (w >> 24) & 0xFF if w is not None else None
            nm, rp = BP.get(reg, ("BP 0x%02X" % reg if reg is not None else "BP ?", "?"))
            out.append(("bp", "0x%02X" % reg if reg is not None else "?",
                        "%s = %s" % (nm, stores[i + 1][1]), rp))
            i += 2
        elif op == 0x10:
            # 0x10, then count/address as u32 or as two u16, then payload word(s)
            if i + 1 < len(stores) and stores[i + 1][0] == "u32":
                hdr = num(stores[i + 1][1]); j = i + 2
            elif i + 2 < len(stores) and stores[i + 1][0] == "u16" and stores[i + 2][0] == "u16":
                hdr = ((num(stores[i + 1][1]) or 0) << 16) | (num(stores[i + 2][1]) or 0); j = i + 3
            else:
                hdr = None; j = i + 1
            addr = hdr & 0xFFFF if hdr is not None else None
            cnt = (hdr >> 16) + 1 if hdr is not None else 1
            nm, rp = XF.get(addr, ("XF 0x%04X" % addr if addr is not None else "XF ?", "?"))
            pay = stores[j:j + cnt]
            out.append(("xf", "0x%04X" % addr if addr is not None else "?",
                        "%s x%d = %s" % (nm, cnt, ",".join(p[1] for p in pay)), rp))
            i = j + cnt
        elif op == 0x08 and i + 2 < len(stores):
            a = stores[i + 1][1]
            out.append(("cp", a, "CP %s = %s" % (a, stores[i + 2][1]), "?"))
            i += 3
        else:
            return out, stores[i:]
    return out, []


def scan():
    rows = []
    for base in ("src/ninja", "src/musyx", "src/game"):
        for dp, _, fs in os.walk(os.path.join(ROOT, base)):
            for fn in sorted(fs):
                if not fn.endswith(".c"):
                    continue
                p = os.path.join(dp, fn)
                rel = soapaths.rel(p)
                src = open(p, errors="replace").read()
                lines = src.split("\n")
                fence = "y" if in_fence(rel) else "n"
                i = 0
                while i < len(lines):
                    l = lines[i]
                    code = l.split("//")[0]
                    if re.match(r"^\s*(/?\*)", code):   # comment line
                        i += 1
                        continue
                    if STORE.match(code):
                        j, st = i, []
                        while j < len(lines) and STORE.match(lines[j]):
                            m = STORE.match(lines[j]); st.append((m.group(1), m.group(2))); j += 1
                        fnn = enclosing(lines, i)
                        seq, rest = decode_seq(st)
                        for k, r, d, rp in seq:
                            rows.append((rel, fnn, i + 1, k, r, d, rp, fence))
                        if rest:
                            rows.append((rel, fnn, i + 1, "vertex", "-",
                                         "%d raw stores (%s)" % (len(rest), " ".join(t for t, _ in rest)),
                                         "GXVert calls (GXPosition*/GXColor*/GXTexCoord*/GXNormal*)", fence))
                        i = j
                        continue
                    m = MACRO.search(code)
                    if m and not code.lstrip().startswith("#define"):
                        st = []
                        rows.append((rel, enclosing(lines, i), i + 1,
                                     {"GX_BP_LOAD_REG": "bp", "GX_CP_LOAD_REG": "cp"}.get(m.group(1), "xf"),
                                     m.group(2)[:24], m.group(0)[:60], "?", fence))
                    elif MMIO.search(code):
                        rows.append((rel, enclosing(lines, i), i + 1, "mmio", MMIO.search(code).group(0),
                                     l.strip()[:70], "OS/VI/PAD API or drop", fence))
                    else:
                        m = GXDATA.search(code)
                        if m and "dolphin/gx_hw.h" in src:
                            rows.append((rel, enclosing(lines, i), i + 1, "gxdata", m.group(1),
                                         l.strip()[:70], "public GX setter", fence))
                    i += 1
    return rows


def main():
    rows = scan()
    hdr = "file\tfunction\tline\tkind\tregister\tdetail\tpc_replacement\tfence\n"
    text = hdr + "".join("\t".join(str(c) for c in r) + "\n" for r in rows)
    if "--check" in sys.argv:
        cur = open(OUT).read() if os.path.exists(OUT) else ""
        sys.exit(0 if cur == text else 1)
    with open(OUT, "w") as f:
        f.write(text)
    from collections import Counter
    c = Counter(r[3] for r in rows)
    print("wrote %s: %d sites %s" % (soapaths.rel(OUT), len(rows), dict(c)))


main()
