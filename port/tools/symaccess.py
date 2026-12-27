#!/usr/bin/env python3
"""Access-width census of a global object, straight from the DOL.

    port/tools/symaccess.py gCharaWork                # symbol from config/GEAE8P/symbols.txt
    port/tools/symaccess.py 0x8030B7F4 0x16A0 --stride 0x5C

For every load/store whose base register provably holds `&sym + const` (a
`lis/addi` pair, or `lis` + displacement), or `&sym + const + unknown` (an
`add`/`lwzx` with an index), print offset -> {width: n, kind}.  `idx` rows are
offset-from-sym of an indexed access (array element / record stride unknown).

Branch joins: the register state is carried along FORWARD branches and
intersected at the target (a register survives only when every incoming path agrees), and
dies after an unconditional `b` / `blr` / `bctr`.  Backward edges are NOT merged: a loop head that
follows an unconditional `b` (the `b cond; body:` shape) starts from the state at that `b`.
`--selftest` runs the two fixtures.

LIMITS.  It sees only code that addresses the object itself: not a callee that gets `&sym.field` as a
pointer parameter, nor string copies and memcpy/sysMemCopy of whole blocks.  A stale base can give a
false row; rows with n == 1 are leads, not facts.  It is the evidence for a byte-swap field map
(port/sdk/saveblob.c), not the map.
"""
import argparse, re, struct, sys
from collections import defaultdict
from pathlib import Path

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP


def load_dol():
    for p in ("orig/GEAE8P/sys/main.dol", "build/GEAE8P/main.dol"):
        f = soapaths.locate(p)
        if f.exists():
            raw = f.read_bytes()
            break
    else:
        sys.exit("no DOL")
    offs = struct.unpack(">7I", raw[0x00:0x1C])
    addrs = struct.unpack(">7I", raw[0x48:0x64])
    sizes = struct.unpack(">7I", raw[0x90:0xAC])
    return raw, [(a, s, o) for o, a, s in zip(offs, addrs, sizes) if s]


def sym_lookup(name):
    for line in open(ROOT / "config/GEAE8P/symbols.txt"):
        m = re.match(r"(\S+) = \S+?:0x([0-9A-Fa-f]+); // type:\S+ size:0x([0-9A-Fa-f]+)", line)
        if m and m.group(1) == name:
            return int(m.group(2), 16), int(m.group(3), 16)
    sys.exit("symbol not found")


# opcode -> (width, load?, float?)
MEM = {32: (4, 1), 33: (4, 1), 34: (1, 1), 35: (1, 1), 40: (2, 1), 41: (2, 1), 42: (2, 1), 43: (2, 1),
       36: (4, 0), 37: (4, 0), 38: (1, 0), 39: (1, 0), 44: (2, 0), 45: (2, 0),
       48: (4, 1), 49: (4, 1), 50: (8, 1), 51: (8, 1), 52: (4, 0), 53: (4, 0), 54: (8, 0), 55: (8, 0)}
FLOATOPS = {48, 49, 50, 51, 52, 53, 54, 55}
# opcode 31 indexed memory ops: xo -> (width, load)
XMEM = {23: (4, 1), 55: (4, 1), 87: (1, 1), 119: (1, 1), 279: (2, 1), 311: (2, 1), 343: (2, 1), 375: (2, 1),
        151: (4, 0), 183: (4, 0), 215: (1, 0), 247: (1, 0), 407: (2, 0), 439: (2, 0),
        535: (4, 1), 567: (4, 1), 599: (8, 1), 631: (8, 1), 663: (4, 0), 695: (4, 0), 727: (8, 0), 759: (8, 0)}


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


def scan(raw, secs, lo, hi):
    rows = defaultdict(lambda: defaultdict(int))  # (kind, off) -> {(w,ld,fl): n}
    funcs = defaultdict(set)
    for a, size, off in secs:
        regs = {}
        pending = {}  # forward-branch target pc -> [register states at the branches]
        dead = True   # the previous instruction cannot fall through
        last_dead = {}  # the register state at the last unconditional `b` (a loop body entered after `b cond`)
        heads = set()  # targets of backward branches (loop heads)
        for pc in range(a, a + size, 4):
            w = struct.unpack(">I", raw[off + pc - a:off + pc - a + 4])[0]
            if (w >> 26) in (16, 18) and not (w & 3):
                if (w >> 26) == 18:
                    d = w & 0x03FFFFFC
                    d = d - 0x4000000 if d & 0x2000000 else d
                else:
                    d = w & 0xFFFC
                    d = d - 0x10000 if d & 0x8000 else d
                if d < 0:
                    heads.add(pc + d)
        for pc in range(a, a + size, 4):
            w = struct.unpack(">I", raw[off + pc - a:off + pc - a + 4])[0]
            if pc in pending:
                states = pending.pop(pc)
                if not dead:
                    states.append(regs)
                regs = {k: v for k, v in states[0].items() if all(st.get(k) == v for st in states[1:])}
            elif dead:
                regs = dict(last_dead) if pc in heads else {}
            dead = False
            br_op = w >> 26
            if br_op in (16, 18) and not (w & 2):  # b / bc, relative
                if br_op == 18:
                    li = w & 0x03FFFFFC
                    tgt = pc + (li - 0x4000000 if li & 0x2000000 else li)
                    uncond = True
                else:
                    bd = w & 0xFFFC
                    tgt = pc + (bd - 0x10000 if bd & 0x8000 else bd)
                    uncond = ((w >> 21) & 0x14) == 0x14
                if not (w & 1):
                    if tgt > pc:
                        pending.setdefault(tgt, []).append(dict(regs))
                    if uncond:
                        dead = True
                        last_dead = dict(regs)
            elif br_op == 19 and not (w & 1) and ((w >> 1) & 0x3FF) in (16, 528) and ((w >> 21) & 0x14) == 0x14:
                dead = True  # blr / bctr
            op = w >> 26
            rD = (w >> 21) & 31
            rA = (w >> 16) & 31
            rB = (w >> 11) & 31
            imm = s16(w & 0xFFFF)

            def rec(kind, o, width, ld, fl):
                rows[(kind, o)][(width, ld, fl)] += 1
                funcs[(kind, o)].add(pc)

            if w == 0x4E800020:  # blr
                regs = {}
                dead = True
                continue
            if (w & 0xFC000001) == 0x48000001:  # bl
                for r in range(0, 13):
                    regs.pop(r, None)
                continue
            if op == 15:  # addis
                if rA == 0:
                    regs[rD] = ("abs", (w & 0xFFFF) << 16)
                else:
                    regs.pop(rD, None)
                continue
            if op == 14:  # addi
                v = regs.get(rA) if rA else None
                if rA == 0:
                    regs[rD] = ("abs", imm & 0xFFFFFFFF)
                elif v and v[0] == "abs":
                    ad = (v[1] + imm) & 0xFFFFFFFF
                    regs[rD] = ("base", ad - lo) if lo <= ad < hi else ("abs", ad)
                elif v and v[0] in ("base", "idx"):
                    regs[rD] = (v[0], v[1] + imm)
                else:
                    regs.pop(rD, None)
                continue
            if op in MEM:
                width, ld = MEM[op]
                fl = op in FLOATOPS
                v = regs.get(rA) if rA else None
                if v:
                    if v[0] == "abs":
                        ad = (v[1] + imm) & 0xFFFFFFFF
                        if lo <= ad < hi:
                            rec("base", ad - lo, width, ld, fl)
                    elif v[0] in ("base", "idx"):
                        rec(v[0], v[1] + imm, width, ld, fl)
                if ld:
                    regs.pop(rD, None)
                if op in (33, 35, 41, 43, 49, 51, 37, 39, 45, 53, 55):  # update forms write rA
                    regs.pop(rA, None)
                continue
            if op == 31:
                xo = (w >> 1) & 0x3FF
                if xo == 266:  # add
                    va, vb = regs.get(rA), regs.get(rB)
                    if va and va[0] in ("base", "idx") and not (vb and vb[0] in ("base", "idx")):
                        regs[rD] = ("idx", va[1])
                    elif vb and vb[0] in ("base", "idx") and not (va and va[0] in ("base", "idx")):
                        regs[rD] = ("idx", vb[1])
                    else:
                        regs.pop(rD, None)
                    continue
                if xo == 444 and rD == rB:  # or rA,rS,rS = mr rA,rS
                    if regs.get(rD):
                        regs[rA] = regs[rD]
                    else:
                        regs.pop(rA, None)
                    continue
                if xo in XMEM:
                    width, ld = XMEM[xo]
                    fl = xo >= 535
                    v = regs.get(rA) if rA else None
                    if v and v[0] in ("base", "idx"):
                        rec("idx", v[1], width, ld, fl)
                    if ld:
                        regs.pop(rD, None)
                    continue
                regs.pop(rD, None)
                regs.pop(rA, None)
                continue
            if op in (24, 25, 26, 27, 28, 29, 20, 21, 23):  # ori.. rlw*: dest rA
                regs.pop(rA, None)
                continue
            if op in (7, 8, 12, 13, 10, 11, 9):
                regs.pop(rD, None)
                continue
    return rows, funcs


def selftest():
    """Two hand-assembled fixtures: (1) a label reached only by a jump must not inherit the base register of
    the code above it; (2) a forward conditional branch that rejoins with the same register state keeps the base."""
    A = 0x80000000
    LO = 0x80310A1C
    lis = lambda r: (15 << 26) | (r << 21) | (0x8031)
    addi = lambda rd, ra, imm: (14 << 26) | (rd << 21) | (ra << 16) | (imm & 0xFFFF)
    lfs = lambda fd, ra, imm: (48 << 26) | (fd << 21) | (ra << 16) | (imm & 0xFFFF)
    lbz = lambda rd, ra, imm: (34 << 26) | (rd << 21) | (ra << 16) | (imm & 0xFFFF)
    mr = lambda ra, rs: (31 << 26) | (rs << 21) | (ra << 16) | (rs << 11) | (444 << 1)
    b = lambda off: (18 << 26) | (off & 0x03FFFFFC)
    beq = lambda off: (16 << 26) | (12 << 21) | (2 << 16) | (off & 0xFFFC)
    blr = 0x4E800020
    nop = 0x60000000
    fx1 = [lis(3), addi(3, 3, 0x0A1C), b(16), mr(8, 3), lfs(3, 8, 0x38), blr, nop, blr]
    fx2 = [lis(3), addi(3, 3, 0x0A1C), beq(8), nop, lbz(4, 3, 0x40), blr]
    bad = 0
    for name, fx, off, want in (("dead-after-b", fx1, 0x38, False), ("forward-join", fx2, 0x40, True)):
        raw = b"".join(struct.pack(">I", x) for x in fx)
        rows, _ = scan(raw, [(A, len(raw), 0)], LO, LO + 0x120)
        got = ("base", off) in rows
        print("selftest %-14s %s" % (name, "ok" if got == want else "FAIL (row %s, want %s)" % (got, want)))
        bad += got != want
    return bad


def main():
    if "--selftest" in sys.argv:
        sys.exit(1 if selftest() else 0)
    ap = argparse.ArgumentParser()
    ap.add_argument("sym")
    ap.add_argument("size", nargs="?")
    ap.add_argument("--stride", default=None)
    ap.add_argument("--min", type=int, default=1)
    a = ap.parse_args()
    if a.sym.startswith("0x"):
        lo, size = int(a.sym, 16), int(a.size, 16)
    else:
        lo, size = sym_lookup(a.sym)
    raw, secs = load_dol()
    rows, funcs = scan(raw, secs, lo, lo + size)
    for (kind, o) in sorted(rows, key=lambda k: (k[1], k[0])):
        ws = rows[(kind, o)]
        desc = " ".join("%s%d%s x%d" % ("f" if fl else "", w, "r" if ld else "w", n) for (w, ld, fl), n in sorted(ws.items()))
        tot = sum(ws.values())
        if tot >= a.min:
            print("%-4s +0x%04X  %-40s fn=%d" % (kind, o, desc, len(funcs[(kind, o)])))


if __name__ == "__main__":
    main()
