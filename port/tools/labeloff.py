#!/usr/bin/env python3
"""labeloff: find C that reads a DOL label THROUGH AN OFFSET PAST ITS OWN END.

    port/tools/labeloff.py [--all] [paths...]      (default: src/game/**.c)
    port/tools/labeloff.py --verify <soa binary> [main.dol] [--leads]   (static: resolved host bytes == DOL bytes, per LBL_OFF site; --leads = pre-flight the open leads)
    port/tools/labeloff.py --gen-table [--check]   (regenerate / verify port/sdk/lbloff_tbl.inc from the LBL_OFF sites)

The decomp reaches a string / table that mwcc pooled next to a label with `lbl_A[0xAC]`
or `s = lbl_A; ... &s[0xAC]`: the byte at A+0xAC belongs to the NEXT label.  That is right on
the GC (the labels are adjacent in the DOL) and wrong on the PC, where every label is its own
C object and clang pads arrays >= 16 bytes to 16: the read lands on other bytes.
Fix: write the read as LBL_OFF(label, N) in a patch (port/include/hooks/lbl_off.h) and regenerate
the tables with --gen-table.  A port/override that packs the labels into one object with asm aliases
is recognised too.

Detects: `&lbl_X[N]`, `lbl_X[N]`, `lbl_X + N`, and `T* v = [(cast)] lbl_X;` followed in the same
file by `&v[N]` / `v[N]` / `v + N`.  Only labels declared as ARRAYS (`extern T lbl_X[..]`, in the file or
in include/) are checked; the element size comes from that declaration, the label size from
config/GEAE8P/symbols.txt.  A hit = offset*elem >= label size.  A hit that data2c's emission of the label
(port/data/types.tsv) or a span COVERS is hidden (--all lists it); a too narrow one is tagged DOES NOT COVER.

LIMITS.  Leads, not verdicts: a label carved out of a bigger C object, or a struct label declared with the
full size, is fine.  A local that is bound again later is not tracked, and its offset is scaled by the
LABEL's element size, so a u16 label read through a char* local shows doubled offsets.  Not seen: reads
through a pointer returned by a function or through a struct member, and a label whose neighbour is another
C definition (`.sdata`/`.bss`).
"""
import pathlib
import re
import sys

import soapaths  # noqa: E402
ROOT = soapaths.DECOMP
SYM = ROOT / "config" / "GEAE8P" / "symbols.txt"
ELEM = {"char": 1, "u8": 1, "s8": 1, "int8_t": 1, "u16": 2, "s16": 2, "u32": 4, "s32": 4,
        "f32": 4, "float": 4, "int": 4, "f64": 8, "double": 8, "u64": 8, "s64": 8}


_ADDR = {}


def label_addrs():
    """DOL data label -> address, from config/GEAE8P/symbols.txt (type:object).  By name, whatever its spelling."""
    if not _ADDR:
        pat = re.compile(r"^(\S+) = \.\w+:(0x[0-9A-Fa-f]+); // type:object")
        for line in SYM.read_text().splitlines():
            m = pat.match(line)
            if m:
                _ADDR[m.group(1)] = int(m.group(2), 16)
    return _ADDR


def label_sizes():
    out = {}
    pat = re.compile(r"^(\S+) = [^;]*; // type:object.*?size:(0x[0-9A-Fa-f]+|\d+)")
    for line in SYM.read_text().splitlines():
        m = pat.match(line)
        if m:
            out[m.group(1)] = int(m.group(2), 0)
    return out


def data2c_decl():
    """label -> C declaration type data2c emitted it with (port/data/types.tsv), e.g. char[96].  A label emitted with a
    size larger than its own is ONE bigger C object, so an offset inside that is not a neighbour read."""
    out = {}
    tsv = soapaths.PORT / "data" / "types.tsv"
    if tsv.exists():
        for line in tsv.read_text().splitlines():
            c = line.split("\t")
            if len(c) > 5 and c[0].startswith("0x"):
                out.setdefault(c[1], c[4])   # rows are "best first": the first one is what data2c emits
    return out


def span_cover():
    """label -> bytes from the label to the end of the data2c SPAN object that contains it (port/notes/data2c_spans.tsv):
    a span is ONE C object over several consecutive labels, so an offset inside it is not a neighbour read."""
    out = {}
    tsv = soapaths.PORT / "notes" / "data2c_spans.tsv"
    if tsv.exists():
        for line in tsv.read_text().splitlines():
            c = line.split("\t")
            if len(c) > 8 and c[2] in label_addrs() and not c[0].startswith("head"):
                try:
                    out[c[2]] = int(c[8], 0) - int(c[4], 0)
                except ValueError:
                    pass
    return out


def d2c_width(ctype):
    """byte width of a data2c-emitted label type like `const char[760]` / `u32[66]` / a struct array (None when unknown)"""
    m = re.match(r"^(?:const\s+)?(\w+)((?:\[\d+\])+)$", ctype or "")
    if not m or m.group(1) not in ELEM:
        return None
    w = ELEM[m.group(1)]
    for n in re.findall(r"\[(\d+)\]", m.group(2)):
        w *= int(n)
    return w


def num(s):
    return int(s, 0)


_HDR = {}


def header_decls(text=None):
    """label -> element size from the array declarations in include/ headers.  With `text` (a source file's contents) only
    the headers that file includes, transitively: two headers may declare one label with DIFFERENT element types
    (njCnkSimpleMultiLightBuf: u8 in ninja/cnk_walk.h, s32 in ninja/scene.h), and the one the file sees counts."""
    if not _HDR:
        for h in sorted((ROOT / "include").rglob("*.h")):
            t = h.read_text(errors="replace")
            d = {m.group(2): ELEM.get(m.group(1), 1)
                 for m in re.finditer(r"extern\s+(?:const\s+)?(\w+)\s*\*?\s*([A-Za-z_]\w*)\s*\[", t)}
            inc = re.findall(r'^\s*#\s*include\s+"([^"]+)"', t, re.M)
            _HDR[str(h.relative_to(ROOT / "include"))] = (d, inc)
    if text is None:
        out = {}
        for d, _ in _HDR.values():
            out.update(d)
        return out
    out, seen = {}, set()
    todo = re.findall(r'^\s*#\s*include\s+"([^"]+)"', text, re.M)
    while todo:
        h = todo.pop()
        if h in seen or h not in _HDR:
            continue
        seen.add(h)
        out.update(_HDR[h][0])
        todo += _HDR[h][1]
    return out


def strip_comments(text):
    """blank out /* */ and // comments (keeping the newlines): a comment that quotes `&lbl_X[0xAC]` is not a read"""
    return re.sub(r"/\*.*?\*/|//[^\n]*", lambda m: re.sub(r"[^\n]", " ", m.group(0)), text, flags=re.S)


def packed_cover(sizes):
    """label -> bytes from the label to the end of its PACKED block: a file of the port (override or patch) that defines consecutive DOL labels
    as asm aliases into ONE object (`.set lbl_X, obj+off`) makes
    an offset between them a read inside one object."""
    out = {}
    patched = [f for f in (ROOT / "src").rglob("*.c") if not f.is_symlink()]
    for f in sorted((soapaths.PORT / "override").rglob("*.c")) + sorted(patched):
        text = f.read_text(errors="replace")
        al = set(re.findall(r"\.set\s+([A-Za-z_]\w*)\s*,", text)) | set(
            re.findall(r"_ALIAS\(\s*([A-Za-z_]\w*)\s*,", text))
        al &= set(sizes)
        if not al:
            continue
        addr = label_addrs()
        ends = max(addr[l] + sizes[l] for l in al)
        for l in al:
            out[l] = ends - addr[l]
    return out


def scan(path, sizes):
    text = strip_comments(path.read_text(errors="replace"))
    elem = header_decls(text)
    for m in re.finditer(r"extern\s+(?:const\s+)?(\w+)\s*\*?\s*([A-Za-z_]\w*)\s*\[", text):
        elem[m.group(2)] = ELEM.get(m.group(1), 1)
    hits = []

    lines = text.splitlines()
    decl = re.compile(r"^\s*(?:extern\s+|static\s+)?(?:const\s+|volatile\s+)*\w+\s*\*?\s*[A-Za-z_]\w*\s*\[")

    def check(label, n, line, how, scale=None):
        if label not in sizes or label not in elem or decl.match(lines[line - 1]):
            return  # unknown label, not declared as an array here (a pointer: `p + N` is fine), or the declaration itself
        e = elem.get(label, 1) if scale is None else scale
        if n * e >= sizes[label]:
            hits.append((line, label, n * e, sizes[label], how))

    for m in re.finditer(r"(?:&\s*)?(?<![\w.>])([A-Za-z_]\w*)\s*\[\s*(0x[0-9A-Fa-f]+|\d+)\s*\]", text):
        check(m.group(1), num(m.group(2)), text.count("\n", 0, m.start()) + 1, "direct index")
    for m in re.finditer(r"(?<![\w.>])([A-Za-z_]\w*)\s*\+\s*(0x[0-9A-Fa-f]+|\d+)", text):
        check(m.group(1), num(m.group(2)), text.count("\n", 0, m.start()) + 1, "direct +off")
    macros = [(m.start(), m.group(0)) for m in re.finditer(r"^[ \t]*#[ \t]*define(?:[^\n]*\\\n)*[^\n]*", text, re.M)]
    for m in re.finditer(r"\b(\w+)\s*=\s*(\([^)]*\)\s*)?([A-Za-z_]\w*)\s*;", text):
        v, label = m.group(1), m.group(3)
        bcast = 1 if m.group(2) and re.search(r"\b(char|u8|s8)\s*\*", m.group(2)) else None   # `(const char*)lbl_u16`: a byte pointer
        cast = r"(\(\s*(?:const\s+)?(?:char|u8|s8)\s*\*\s*\)\s*)?"
        use = re.compile(cast + r"&?\b%s\s*\[\s*(0x[0-9A-Fa-f]+|\d+)\s*\]|" % v +
                         cast + r"\b%s\s*\+\s*(0x[0-9A-Fa-f]+|\d+)" % v)
        # uses after the binding, plus uses inside #define bodies anywhere in the file (a macro may stand
        # above the function that binds the local)
        regions = [(m.end(), text[m.end():])] + macros
        for base, region in regions:
            for u in use.finditer(region):
                n = num(u.group(2) or u.group(4))
                scale = 1 if (u.group(1) or u.group(3)) else bcast   # a (char*) cast: BYTE offset, not label elements
                check(label, n, text.count("\n", 0, base + u.start()) + 1, "via local '%s'" % v, scale)
    return hits


# ---- LBL_OFF sites + the PC resolver table (port/sdk/lbloff_tbl.inc) ---------------------------------------
TBL = soapaths.PORT / "sdk" / "lbloff_tbl.inc"
BYTES_TSV = soapaths.PORT / "data" / "lbloff_bytes.tsv"
SITE_ELEM = {}   # (file, line, base label) -> element size of the base's declaration (filled by lbloff_sites)
SITE_WIDE = {}   # (file, line, base label, byte offset) -> True when the site's result is cast to a WIDER pointer type
BYTE_CASTS = {"char", "u8", "s8", "int8_t", "uint8_t", "signed", "unsigned"}
CAST_RE = re.compile(r"\(\s*(?:const\s+)?(?:unsigned\s+|signed\s+)?(\w+)\s*\*\s*\)\s*\(?\s*$")


def compiled_sources(files):
    """The port build compiles port/override/<path> INSTEAD of src/<path> (port/tools/overrides.py): scan that."""
    out = []
    for f in files:
        o = soapaths.PORT / "override" / f.relative_to(ROOT / "src")
        out.append(o if o.exists() else f)
    return out


def symbols_by_section():
    """section -> [(addr, name, size)] sorted, from config/GEAE8P/symbols.txt (objects only)."""
    out = {}
    pat = re.compile(r"^(\S+) = (\.\w+):(0x[0-9A-Fa-f]+); // type:object(?: size:(0x[0-9A-Fa-f]+|\d+))?")
    for line in SYM.read_text().splitlines():
        m = pat.match(line)
        if m:
            out.setdefault(m.group(2), []).append((int(m.group(3), 16), m.group(1), int(m.group(4) or "0", 0)))
    for v in out.values():
        v.sort()
    return out


def lbloff_sites(files):
    """(path, line, label, byte_offset) of every LBL_OFF(v, N) / LBL_OFF(lbl_X, N): v resolves to the label(s) it is
    bound to in the same file (`v = [(cast)] [&]lbl_X;`); N counts elements of the label's declaration.  Also returns
    the sites it could not resolve (at run time the port would see an unknown base there)."""
    sites, bad = [], []
    for f in files:
        text = f.read_text(errors="replace")
        if "LBL_OFF" not in text or f.name == "hooks/lbl_off.h":
            continue
        elem = header_decls(text)
        for m in re.finditer(r"extern\s+(?:const\s+)?(\w+)\s*\*?\s*([A-Za-z_]\w*)\s*\[", text):
            elem[m.group(2)] = ELEM.get(m.group(1), 1)
        bound = {}
        for m in re.finditer(r"\b(\w+)\s*=\s*(?:\([^)]*\)\s*)?&?\s*([A-Za-z_]\w*)\s*;", text):
            bound.setdefault(m.group(1), set()).add(m.group(2))
        for m in re.finditer(r"\bLBL_OFF\(\s*(\w+)\s*,\s*(0x[0-9A-Fa-f]+|\d+)\s*\)", text):
            v, n = m.group(1), num(m.group(2))
            line = text.count("\n", 0, m.start()) + 1
            labels = {v} if v in label_addrs() else bound.get(v, set()) & label_addrs().keys()
            if not labels:
                bad.append((f, line, v))
            for lb in labels:
                sites.append((f, line, lb, n * elem.get(lb, 1)))
                SITE_ELEM[(f, line, lb)] = elem.get(lb, 1)
                # how is the result READ?  `(Vec2f*)LBL_OFF(tab, 0x2434)` / `(s32*)LBL_OFF(...)` is a wide
                # read of a table of f32 / s32: not byte evidence
                cm = CAST_RE.search(text[max(0, m.start() - 60):m.start()])
                SITE_WIDE[(f, line, lb, n * elem.get(lb, 1))] = bool(cm and cm.group(1) not in BYTE_CASTS)
        for m in re.finditer(r"\bLBL_OFF\(", text):   # anything the regex above did not take: a non-literal offset / base expression
            if not re.match(r"LBL_OFF\(\s*\w+\s*,\s*(0x[0-9A-Fa-f]+|\d+)\s*\)", text[m.start():]):
                bad.append((f, text.count("\n", 0, m.start()) + 1, "non-literal LBL_OFF(...) argument"))
    return sites, bad


def render_table(sites):
    syms = symbols_by_section()
    byname = {n: (sec, a, sz) for sec, v in syms.items() for a, n, sz in v}
    groups = {}
    for f, line, lb, off in sites:
        groups[lb] = max(groups.get(lb, 0), off)
    names = []
    body = []
    for lb in sorted(groups, key=lambda x: byname[x][1]):
        sec, base, size = byname[lb]
        lim = base + groups[lb]
        pieces = [(a, n) for a, n, sz in syms[sec] if base <= a <= lim]
        for _, n in pieces:
            if n not in names:
                names.append(n)
        body.append("    /* %s: byte offsets up to +0x%X */\n    { soa_lo_%s, %d, soa_lo_pieces_%s },\n" % (lb, groups[lb], lb, len(pieces), lb))
        pieces_c = "static const struct soa_lo_piece soa_lo_pieces_%s[] = {\n" % lb + "".join(
            "    { 0x%X, soa_lo_%s },\n" % (a - base, n) for a, n in pieces) + "};\n"
        body[-1] = (pieces_c, body[-1])
    out = ["/* GENERATED by `port/tools/labeloff.py --gen-table` from the LBL_OFF sites in src/ and config/GEAE8P/symbols.txt.",
           " * Do not edit.  Included by port/sdk/lbloff.c.  One group per base label: the labels that follow it in the DOL,",
           " * up to the largest offset a site uses; soa_lbl_off() picks the last piece at or below the offset. */",
           ""]
    out += ["extern char soa_lo_%s[] __asm__(\"%s\");" % (n, n) for n in names]
    out.append("")
    out += [p for p, _ in body]
    out.append("")
    out.append("static const struct soa_lo_group soa_lo_groups[] = {")
    out += [g.rstrip("\n") for _, g in body]
    out.append("};")
    return "\n".join(out) + "\n", groups


def byte_pieces(sites, wide):
    """{(addr, label, base)} for the sites with wide == (result cast to a wider pointer): the label that CONTAINS
    base + offset only (the last label starting at or below it), never the whole [base, base + max offset] range."""
    syms = symbols_by_section()
    byname = {n: (sec, a, sz) for sec, v in syms.items() for a, n, sz in v}
    rows = set()
    for f, line, lb, off in sites:
        if SITE_ELEM.get((f, line, lb), 1) != 1 or SITE_WIDE.get((f, line, lb, off), False) != wide:
            continue
        sec, base, size = byname[lb]
        hit = [(a, n) for a, n, sz in syms[sec] if a <= base + off]
        a, n = hit[-1]
        rows.add((a, n, lb))
    return rows


def render_bytes(sites):
    """The labels a BYTE-READ LBL_OFF site can land in: for each site on a `char` / `u8` / `s8` base (elem 1) whose
    result is NOT cast to a wider pointer, the ONE label containing base + offset.  data2c reads this file: a piece
    the C reads through a char pointer must be emitted as bytes (a `.4byte` width guess reverses it on a
    little-endian host).  It does NOT prove that the piece is text or that no other C reads it wider (in data2c a
    multi-byte C declaration of the piece wins).  gen_table fails when a label is reached by both a byte and a
    wide-cast site (conflict_check)."""
    rows = byte_pieces(sites, False)
    return ("# GENERATED by `port/tools/labeloff.py --gen-table`: labels a byte-read LBL_OFF site lands in (see render_bytes).\n"
            "# address\tlabel\tbase\n" +
            "".join("0x%08X\t%s\t%s\n" % r for r in sorted(rows)))


def conflict_check(sites):
    """Labels reached by a byte-read site AND by a wide-cast site: data2c cannot emit both views, so the tool
    refuses."""
    b = {n for _, n, _ in byte_pieces(sites, False)}
    w = {n for _, n, _ in byte_pieces(sites, True)}
    return sorted(b & w)


def gen_table(check):
    files = compiled_sources(sorted((ROOT / "src").rglob("*.c")))
    sites, bad = lbloff_sites(files)
    for f, line, v in bad:
        print("%s:%d  LBL_OFF base `%s` is not a DOL data label nor a local bound to one" % (soapaths.rel(f), line, v))
    text, groups = render_table(sites)
    btext = render_bytes(sites)
    if bad:
        return 1
    clash = conflict_check(sites)
    if clash:
        print("lbloff: label(s) read both as bytes and through a wider-pointer cast: %s -- decide the type by hand "
              "(port/data/types.tsv) before the byte table can be trusted" % ", ".join(clash))
        return 1
    if check:
        cur = TBL.read_text() if TBL.exists() else ""
        if cur != text:
            print("lbloff: %s is STALE (run port/tools/labeloff.py --gen-table)" % soapaths.rel(TBL))
            return 1
        if (BYTES_TSV.read_text() if BYTES_TSV.exists() else "") != btext:
            print("lbloff: %s is STALE (run port/tools/labeloff.py --gen-table)" % soapaths.rel(BYTES_TSV))
            return 1
        print("lbloff: table up to date (%d site(s), %d group(s))" % (len(sites), len(groups)))
        return 0
    TBL.write_text(text)
    BYTES_TSV.write_text(btext)
    print("lbloff: wrote %s: %d site(s), %d group(s): %s" % (soapaths.rel(TBL), len(sites), len(groups),
          ", ".join("%s+0x%X" % (k, v) for k, v in sorted(groups.items()))))
    return 0


def verify(binary, dolpath, n=16):
    """For every LBL_OFF site: the n bytes the PC binary holds at the RESOLVED address (the owner label + remainder,
    exactly what soa_lbl_off returns) against the DOL bytes at label+offset.  Static (gdb reads the ELF's data
    sections, nothing runs).  A mismatch = the owner is emitted with a host layout (a pointer table, a word-typed
    string block) and the GC offset does not map onto it: that site must NOT use LBL_OFF."""
    import importlib.util
    import subprocess
    import tempfile
    spec = importlib.util.spec_from_file_location("data2c", soapaths.PORT / "tools" / "data2c.py")
    d2c = importlib.util.module_from_spec(spec)
    spec.loader.exec_module(d2c)
    dol = d2c.Dol(dolpath)
    syms = symbols_by_section()
    byname = {nm: (sec, a, sz) for sec, v in syms.items() for a, nm, sz in v}
    files = compiled_sources(sorted((ROOT / "src").rglob("*.c")))
    sites, bad = lbloff_sites(files)
    if "--leads" in sys.argv:   # PRE-FLIGHT for a conversion not done yet: treat every open lead as a site
        sizes = label_sizes()
        for f in files:
            for line, label, off, size, how in scan(f, sizes):
                if label in byname:
                    sites.append((f, line, label, off))
    cmds, rows = [], []
    for f, line, lb, off in sorted(set(sites)):
        sec, base, size = byname[lb]
        pieces = [(a, nm) for a, nm, sz in syms[sec] if base <= a <= base + off]
        a, owner = [p for p in pieces if p[0] - base <= off][-1]
        rem = base + off - a
        cmds.append("echo @@%d\\n" % len(rows))
        cmds.append("x/%dxb (char*)&%s + %d" % (n, owner, rem))
        rows.append((f, line, lb, off, owner, rem, dol.read(base + off, n)))
    with tempfile.NamedTemporaryFile("w", suffix=".gdb", delete=False) as t:
        t.write("\n".join(cmds) + "\n")
    out = subprocess.run(["gdb", "-batch", "-x", t.name, str(binary)], capture_output=True, text=True).stdout
    pathlib.Path(t.name).unlink()
    got = {}
    cur = None
    for l in out.splitlines():
        if l.startswith("@@"):
            cur = int(l[2:])
            got[cur] = b""
        elif cur is not None and ":" in l:
            got[cur] += bytes(int(x, 16) for x in re.findall(r"0x([0-9a-f]{2})", l.split(":", 1)[1]))
    nbad = nswap = nbss = 0
    for i, (f, line, lb, off, owner, rem, want) in enumerate(rows):
        have = got.get(i)
        m = n
        if want is not None and 0 in want[1:]:
            m = want.index(0, 1) + 1          # a string: compare up to its NUL (the bytes after it belong to a neighbour)
        ok = have is not None and want is not None and have[:m] == want[:m]
        def swap(k):
            return (bool(have) and bool(want) and len(have) >= n and len(want) >= n and
                    b"".join(have[i:i + k][::-1] for i in range(0, n - n % k, k)) == want[:n - n % k])
        if want is None:
            nbss += 1                     # .bss / .sbss: no DOL bytes to compare (the label is zero-filled storage)
        elif not ok and (swap(4) or swap(2)):
            nswap += 1
            print("%s:%d  %s+0x%X -> %s+0x%X  %d-byte-swapped: the owner is an int/short-typed host-order table (intended: the reader casts to the same width)" %
                  (soapaths.rel(f), line, lb, off, owner, rem, 4 if swap(4) else 2))
        elif not ok:
            nbad += 1
            print("%s:%d  %s+0x%X -> %s+0x%X  HOST %s  DOL %s   <- mixed-width / pointer-bearing host layout: the GC offset does not map, review the reader" % (
                soapaths.rel(f), line, lb, off, owner, rem, have.hex() if have else "?", want.hex() if want else "?"))
    print("labeloff --verify: %d site(s): %d equal text/bytes, %d int-swapped (host-order tables), %d bss, %d MISMATCH" % (
        len(rows), len(rows) - nbad - nswap - nbss, nswap, nbss, nbad))
    return 1 if nbad else 0


def main(argv):
    if "--verify" in argv:
        i = argv.index("--verify")
        return verify(argv[i + 1], argv[i + 2] if len(argv) > i + 2 else ROOT / "build" / "GEAE8P" / "main.dol")
    if "--gen-table" in argv:
        return gen_table("--check" in argv)
    args = [a for a in argv[1:] if not a.startswith("--")]
    files = []
    for a in args or ["src/game"]:
        p = soapaths.locate(a)
        files += sorted(p.rglob("*.c")) if p.is_dir() else [p]
    files = compiled_sources(files) if all(f.is_relative_to(ROOT / "src") for f in files) else files
    sizes = label_sizes()
    d2c = data2c_decl()
    spans = span_cover()
    packed = packed_cover(sizes)
    n = 0
    covered = 0
    for f in files:
        for line, label, off, size, how in scan(f, sizes):
            tag = ""
            if off < packed.get(label, 0):
                tag = "  [packed into one object by a port/override: covers the offset]"
                covered += 1
                if "--all" not in sys.argv:
                    continue
            if label in d2c:
                w = d2c_width(d2c[label])
                # only a width that covers the offset is fine: past it lies whatever the linker put there
                w = max(w or 0, spans.get(label, 0)) or None
                if w is not None and off < w:
                    tag = "  [data2c emits it as %s (width 0x%X): covers the offset]" % (d2c[label], w)
                    covered += 1
                    if "--all" not in sys.argv:
                        continue
                else:
                    tag = "  [data2c emits it as %s: DOES NOT COVER the offset]" % d2c[label]
            print("%s:%d  %s +0x%X past a 0x%X-byte label (%s)%s" % (soapaths.rel(f), line, label, off, size, how, tag))
            n += 1
    print("labeloff: %d lead(s) in %d file(s) (%d more covered by a wider data2c emission, --all lists them)" % (n, len(files), covered))
    return 0


if __name__ == "__main__":
    sys.exit(main(sys.argv))
