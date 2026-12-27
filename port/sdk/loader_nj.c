/* PC loader: Ninja data from its big-endian disc layout to host order, in place,
 * BEFORE the game's relocation pass reads it (port/notes/port_loaders.md row 5).
 *
 * Entry points, reached through port/include/hooks/nj_load.h:
 *   soa_nj_block_to_host(b)  top of njRelocatePof0 (src/game/model/nj_file_reloc.c):
 *                            an NJ block {char magic[4]; u32 size; data[size]}
 *                            followed by its POF0 block {"POF0"; u32 size; stream}.
 *   soa_nj_ref_to_host(c)    top of njChunkRelocate (src/game/model/nj_chunk_reloc.c):
 *                            an MLD chunk ref {u32 njcm; s32 span; u32 njtl; u32}
 *                            (image-relative offsets) or a G chunk (GOBJ/GRND).
 *
 * The disc layout is KEPT.  Every word is
 * swapped at the width the GC walker reads it; pointer slots stay 32-bit and the
 * game's own njRelocatePof0 then turns them into handles (base + offset; MEM1 is
 * low, so the handle IS the pointer, see port/include/hooks/nj_ptr.h).  Consumers
 * read the slots through NJPTR/NJP.
 *
 * Idempotent: a block's magic word is swapped too, so a converted block carries
 * its magic as a host u32 (what the game's njChunkMagics / njChunkMagicTable
 * compare against) and a second call sees it and returns.  A raw chunk ref is
 * converted only while its span word is not the game's -1 "relocated" marker.
 *
 * Grammar (widths from the GC walkers):
 *   NJCM  tree from data+0: NJS_OBJECT 0x34 = 13 words (+1 word, the quaternion w
 *         at +0x34, when evalflags & 0x400); NJS_CNK_MODEL 0x18 = 6 words;
 *         vlist = u32 words (njCnkNormalVlistU4a: header size<<16|flags<<8|type,
 *         then {nb<<16|idx0}, floats, colours), chunk = 1 + size words, ends at
 *         type 255;  plist = u16 stream (njCnkNormalPlistU4a / njCnkSetMaterial
 *         read s16 only): type 255 end, <8 one u16, 8..15 two u16, >=16
 *         2 + size u16.
 *   NJTL  {u32 textures; u32 count} + count x {name; attr; texaddr} words.
 *   NMDM, NSSM, NCAM  all 32-bit (mdata / nbFrame / per-node {ptr[k]; nb[k]} / keys
 *         {frame; x; y; z}) except the {u16 type; u16 inp_fn} pair at +8.
 *   POF0  its size word; the stream is bytes.
 * A per-block bitmap records which words / halfwords were swapped, so shared
 * sub-trees and models are converted once; after the walk every POF0 slot must
 * be a word the walk swapped as a pointer slot (checked, reported loudly).
 * SOA_NJ_TRACE=1 logs every block. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

typedef uint32_t u32;
typedef uint16_t u16;
typedef uint8_t u8;

#define MAG(a, b, c, d) (((u32)(a) << 24) | ((u32)(b) << 16) | ((u32)(c) << 8) | (u32)(d))
#define M_NJCM MAG('N', 'J', 'C', 'M')
#define M_NJBM MAG('N', 'J', 'B', 'M')
#define M_NJTL MAG('N', 'J', 'T', 'L')
#define M_NMDM MAG('N', 'M', 'D', 'M')
#define M_NSSM MAG('N', 'S', 'S', 'M')
#define M_NCAM MAG('N', 'C', 'A', 'M')
#define M_POF0 MAG('P', 'O', 'F', '0')
#define M_GOBJ MAG('G', 'O', 'B', 'J')
#define M_GRND MAG('G', 'R', 'N', 'D')
#define M_gOBJ MAG('g', 'O', 'B', 'J')
#define M_gRND MAG('g', 'R', 'N', 'D')

#define NJ_MAX_SIZE (16u * 1024 * 1024)

static int s_trace = -1;
static int trace(void) {
    if (s_trace < 0) s_trace = getenv("SOA_NJ_TRACE") != NULL;
    return s_trace;
}

static u32 rd32(const u8* p) { u32 v; memcpy(&v, p, 4); return v; }
static void wr32(u8* p, u32 v) { memcpy(p, &v, 4); }
static u16 rd16(const u8* p) { u16 v; memcpy(&v, p, 2); return v; }
static void wr16(u8* p, u16 v) { memcpy(p, &v, 2); }

static int known_magic(u32 m) {
    switch (m) {
    case M_NJCM: case M_NJBM: case M_NJTL: case M_NMDM:
    case MAG('N', 'S', 'S', 'M'): case MAG('N', 'C', 'A', 'M'): case MAG('N', 'L', 'I', 'M'):
    case MAG('N', 'J', 'C', 'A'): case MAG('N', 'J', 'L', 'I'):
        return 1;
    }
    return 0;
}

static void magic_str(u32 m, char out[5]) {
    for (int i = 0; i < 4; i++) {
        u8 c = (u8)(m >> (24 - i * 8));
        out[i] = (c >= 0x20 && c < 0x7F) ? (char)c : '?';
    }
    out[4] = 0;
}

/* ---- one block being converted ------------------------------------------ */
typedef struct Conv {
    u8* d;        /* data base */
    u32 size;     /* data size */
    u8* wdone;    /* bit per word: swapped as u32 */
    u8* hdone;    /* bit per halfword: swapped as u16 */
    u8* ptrslot;  /* bit per word: a pointer slot the walk knows */
    int errors;
    const char* what;
} Conv;

static int bit(u8* m, u32 i) { return (m[i >> 3] >> (i & 7)) & 1; }
static void setbit(u8* m, u32 i) { m[i >> 3] |= (u8)(1u << (i & 7)); }

static int in_range(Conv* c, u32 off, u32 len) {
    if (off > c->size || len > c->size - off || (off & 1)) {
        if (c->errors++ < 8)
            fprintf(stderr, "soa: nj %s %p: range +0x%X len 0x%X outside data (size 0x%X)\n", c->what,
                    (void*)c->d, off, len, c->size);
        return 0;
    }
    return 1;
}

/* swap one u32 at data offset `off` (4-aligned); returns the host value */
static u32 sw32(Conv* c, u32 off) {
    if ((off & 3) || !in_range(c, off, 4)) return 0;
    u32 w = off >> 2;
    if (bit(c->hdone, w * 2) || bit(c->hdone, w * 2 + 1)) {
        if (c->errors++ < 8)
            fprintf(stderr, "soa: nj %s: word +0x%X read as u32 AND u16\n", c->what, off);
        return rd32(c->d + off);
    }
    if (!bit(c->wdone, w)) {
        setbit(c->wdone, w);
        wr32(c->d + off, __builtin_bswap32(rd32(c->d + off)));
    }
    return rd32(c->d + off);
}

static u32 swptr(Conv* c, u32 off) {
    u32 v = sw32(c, off);
    if (!(off & 3) && off < c->size) setbit(c->ptrslot, off >> 2);
    return v;
}

static u16 sw16(Conv* c, u32 off) {
    if (!in_range(c, off, 2)) return 0;
    u32 h = off >> 1;
    if (bit(c->wdone, h >> 1)) {
        if (c->errors++ < 8)
            fprintf(stderr, "soa: nj %s: halfword +0x%X read as u16 AND u32\n", c->what, off);
        return rd16(c->d + off);
    }
    if (!bit(c->hdone, h)) {
        setbit(c->hdone, h);
        wr16(c->d + off, __builtin_bswap16(rd16(c->d + off)));
    }
    return rd16(c->d + off);
}

/* ---- NJCM ---------------------------------------------------------------- */
static void cnk_vlist(Conv* c, u32 off) {
    for (u32 guard = 0; guard < 0x100000; guard++) {
        if (!in_range(c, off, 4)) return;
        u32 head = sw32(c, off);
        u32 type = head & 0xFF;
        if (type == 0xFF) return;
        u32 size = head >> 16; /* words after the header */
        for (u32 i = 1; i <= size; i++) sw32(c, off + i * 4);
        off += 4 + size * 4;
    }
}

static void cnk_plist(Conv* c, u32 off) {
    for (u32 guard = 0; guard < 0x100000; guard++) {
        if (!in_range(c, off, 2)) return;
        u16 head = sw16(c, off);
        u32 type = head & 0xFF;
        if (type == 0xFF) return;
        if (type < 8) {
            off += 2;
        } else if (type < 16) {
            sw16(c, off + 2);
            off += 4;
        } else {
            u32 size = sw16(c, off + 2);
            for (u32 i = 0; i < size; i++) sw16(c, off + 4 + i * 2);
            off += 4 + size * 2;
        }
    }
}

static void cnk_model(Conv* c, u32 off) {
    if ((off & 3) || !in_range(c, off, 0x18)) return;
    if (bit(c->wdone, off >> 2)) return; /* shared model, done */
    u32 vlist = swptr(c, off + 0);
    u32 plist = swptr(c, off + 4);
    for (u32 i = 2; i < 6; i++) sw32(c, off + i * 4);
    if (vlist) cnk_vlist(c, vlist);
    if (plist) cnk_plist(c, plist);
}

static void cnk_object(Conv* c, u32 off, int depth) {
    for (u32 guard = 0; guard < 0x10000; guard++) {
        if ((off & 3) || !in_range(c, off, 0x34)) return;
        if (bit(c->wdone, off >> 2)) return; /* reached twice */
        u32 flags = sw32(c, off);
        u32 model = swptr(c, off + 4);
        for (u32 i = 2; i < 11; i++) sw32(c, off + i * 4);
        u32 child = swptr(c, off + 0x2C);
        u32 sib = swptr(c, off + 0x30);
        if ((flags & 0x400) && off + 0x38 <= c->size) sw32(c, off + 0x34); /* quaternion w */
        if (model) cnk_model(c, model);
        if (child && depth < 256) cnk_object(c, child, depth + 1);
        if (!sib) return;
        off = sib;
    }
}

/* ---- POF0 cross-check ----------------------------------------------------- */
static void pof0_check(Conv* c, u8* pof, u32 len) {
    u32 slot = 0, n = 0, bad = 0;
    u8* p = pof;
    u8* e = pof + len;
    while (p < e) {
        u8 b = *p;
        u32 off;
        switch (b & 0xC0) {
        case 0x00: p++; continue;
        case 0x40: off = (b & 0x3F) * 4; p += 1; break;
        case 0x80: off = (((b & 0x3F) << 8) | p[1]) * 4; p += 2; break;
        default: off = (((u32)(b & 0x3F) << 24) | (p[1] << 16) | (p[2] << 8) | p[3]) * 4; p += 4; break;
        }
        slot += off;
        n++;
        if (slot >= c->size || !bit(c->ptrslot, slot >> 2)) {
            if (bad++ < 4) fprintf(stderr, "soa: nj %s %p: POF0 slot +0x%X not a known pointer slot\n", c->what, (void*)c->d, slot);
        }
    }
    if (bad) {
        fprintf(stderr, "soa: nj %s %p: %u of %u POF0 slots unknown -- grammar incomplete\n", c->what, (void*)c->d, bad, n);
    } else if (trace()) {
        fprintf(stderr, "soa: nj %s %p: size 0x%X, %u POF0 slots all known\n", c->what, (void*)c->d, c->size, n);
    }
}

/* ---- blocks ------------------------------------------------------------------ */
void soa_nj_block_to_host(void* block) {
    u8* b = block;
    if (b == NULL) return;
    u32 m = rd32(b);
    if (known_magic(m) || m == 0) return; /* converted already (magic is host order) */
    u32 bm = __builtin_bswap32(m);
    char ms[5];
    magic_str(bm, ms);
    if (!known_magic(bm)) {
        fprintf(stderr, "soa: nj block %p: unknown magic %08X ('%s') -- not converted\n", block, m, ms);
        return;
    }
    u32 size = __builtin_bswap32(rd32(b + 4));
    if (size > NJ_MAX_SIZE || (size & 1)) {
        fprintf(stderr, "soa: nj block %p '%s': size 0x%X -- not converted\n", block, ms, size);
        return;
    }
    wr32(b, bm);
    wr32(b + 4, size);

    u32 words = (size + 3) / 4;
    u32 mb = (words * 2 + 7) / 8 + 1;
    u8* maps = calloc(3, mb);
    Conv c = { b + 8, size, maps, maps + mb, maps + 2 * mb, 0, ms };

    switch (bm) {
    case M_NJCM:
        cnk_object(&c, 0, 0);
        break;
    case M_NJTL: {
        u32 tex = swptr(&c, 0);
        u32 n = sw32(&c, 4);
        if (tex && n < 0x10000)
            for (u32 i = 0; i < n; i++) {
                swptr(&c, tex + i * 12);
                sw32(&c, tex + i * 12 + 4);
                sw32(&c, tex + i * 12 + 8);
            }
        break;
    }
    case M_NMDM:
    case M_NSSM:
    case M_NCAM: {
        /* all 32-bit but the {type, inp_fn} u16 pair at +8.  NSSM is the same NJS_MOTION shell: {mdata; nbFrame;
         * u16 type; u16 inp_fn}, keys {frame; handle}, per-node {p[2]; nb[2]} records at mdata; its POF0
         * slots are the pointers of all of those, and every other word is a u32 or an f32.
         * NCAM (the position track of a battle camera motion) has the same shape: one {p; nb} record + keys {x; y; z; frame}. */
        for (u32 off = 0; off + 4 <= size; off += 4) {
            if (off == 8) continue;
            sw32(&c, off);
            setbit(c.ptrslot, off >> 2); /* pointer-ness unknown: accept any POF0 slot */
        }
        if (size >= 12) {
            sw16(&c, 8);
            sw16(&c, 10);
        }
        break;
    }
    default:
        fprintf(stderr, "soa: nj block %p '%s': no grammar yet (port_loaders.md row 5) -- header only\n", block, ms);
        break;
    }

    /* the POF0 block that follows */
    u8* pof = b + 8 + size;
    u32 pm = rd32(pof);
    /* some NJTL names are 8 chars + NUL and the exporter's NUL landed on the 'P' of "POF0";
     * the GC walker never reads the magic, only the size and the
     * stream, so accept 'xOF0' and convert the size -- else it stays big-endian.  The NUL belongs
     * to the name string (a texture name lookup reads it): do not write the magic over it. */
    int nulp = 0;
    if ((__builtin_bswap32(pm) & 0xFFFFFFu) == (M_POF0 & 0xFFFFFFu) && __builtin_bswap32(pm) != M_POF0) { pm = __builtin_bswap32(M_POF0); nulp = 1; }
    if (__builtin_bswap32(pm) == M_POF0) {
        u32 plen = __builtin_bswap32(rd32(pof + 4));
        if (!nulp) wr32(pof, M_POF0);
        wr32(pof + 4, plen);
        if (plen < NJ_MAX_SIZE && bm != M_NMDM && bm != M_NSSM && bm != M_NCAM) pof0_check(&c, pof + 8, plen);
    } else if (pm != M_POF0) {
        char ps[5];
        magic_str(__builtin_bswap32(pm), ps);
        fprintf(stderr, "soa: nj block %p '%s': no POF0 after it ('%s')\n", block, ms, ps);
    }
    if (c.errors) fprintf(stderr, "soa: nj block %p '%s': %d conversion errors\n", block, ms, c.errors);
    free(maps);
}


/* ---- G chunks: GOBJ / GRND collision data (port_loaders.md row 6) -------------
 *
 * Chunk {u32 magic; u32 size; s32 node (self-relative, 0 = none); u32; data[size]}.
 * Every pointer inside is SELF-RELATIVE (relative to the address of the word that
 * holds it): njObjectRelocate / njGroundRelocate / njGroundNodeRelocate add the
 * slot's own address.  The converter swaps each field at the width the readers use
 * (src/game/collision/gp_pick.c, include/game/collision/gp_pick.h) and leaves the slots as
 * 32-bit offsets for the game's relocators.  The magic becomes a host u32 and the
 * relocators' 'g' marker is written by NJ_MARK_G (port/include/hooks/nj_load.h).
 *
 * GOBJ data: a GpNode tree from data+0.
 *   node 0x34: {model; u16 unk04; s16 id; f32 pos[3]; s32 ang[3]; f32 scl[3]; child; sibling}
 *   model:     {f32 center[3]; f32 r2; points; s32 nbStrip; u8 unk18[0x40] (runtime matrix)}
 *              + strips at +0x58: nbStrip x ({u16 n; u16 pad} + n x {u16 idx; s16 flags})
 *   points:    an NJCM-style vlist (u32 header words, then floats); a strip index is a
 *              FLOAT index into it, the vertex is points[idx..idx+2].  Swapped as u32 words
 *              from +0 up to the highest index + 3.
 * GRND data: a GpGrid at data+0.
 *   {meshes; cells; f32 ox, oz; s16 nx, nz, cw, ch; s16 nMesh (+0x18), nCell (+0x1A)}
 *   mesh 0x18: {f32 pos[3]; points; strips; u32 unk14}
 *   cell 8:    {s32 count; list}, list = count x {s16 mesh; s16 tri}
 *   a triangle is strips[tri..tri+2] ({u16 idx; s16 flags}); points as for GOBJ.
 * The node tree at chunk+8 (njGroundNodeRelocate: {u32; sub; ... child +0x2C; sibling
 * +0x30}, sub = {slot; slot}) has no known reader: its words are swapped as u32 and a
 * warning names the chunk. */
static u32 g_target(Conv* c, u32 off, u32 v) {
    /* a self-relative slot at data offset `off` holding host value `v`: the data
     * offset it points at (or 0xFFFFFFFF when null / outside) */
    if (v == 0) return 0xFFFFFFFFu;
    u32 t = off + v; /* mod 2^32: backward offsets wrap */
    if (t >= c->size) {
        if (c->errors++ < 8)
            fprintf(stderr, "soa: nj %s %p: slot +0x%X -> +0x%X outside data (size 0x%X)\n", c->what, (void*)c->d,
                    off, t, c->size);
        return 0xFFFFFFFFu;
    }
    return t;
}

static void g_points(Conv* c, u32 pts, u32 maxidx) {
    for (u32 i = 0; i < maxidx + 3; i++) sw32(c, pts + i * 4);
}

static void g_model(Conv* c, u32 off) {
    if ((off & 3) || !in_range(c, off, 0x58)) return;
    if (bit(c->wdone, off >> 2)) return; /* shared model */
    for (u32 i = 0; i < 4; i++) sw32(c, off + i * 4);
    u32 pts = g_target(c, off + 0x10, swptr(c, off + 0x10));
    u32 nb = sw32(c, off + 0x14);
    for (u32 i = 0; i < 16; i++) sw32(c, off + 0x18 + i * 4);
    u32 s = off + 0x58, maxidx = 0;
    for (u32 k = 0; k < nb && k < 0x10000; k++) {
        u32 n = sw16(c, s);
        sw16(c, s + 2);
        s += 4;
        for (u32 j = 0; j < n && j < 0x10000; j++) {
            u32 idx = sw16(c, s);
            sw16(c, s + 2);
            if (idx > maxidx) maxidx = idx;
            s += 4;
        }
    }
    if (pts != 0xFFFFFFFFu && nb) g_points(c, pts, maxidx);
}

static void g_node(Conv* c, u32 off, int depth) {
    for (u32 guard = 0; guard < 0x10000; guard++) {
        if ((off & 3) || !in_range(c, off, 0x34)) return;
        if (bit(c->wdone, off >> 2)) return;
        u32 model = g_target(c, off, swptr(c, off));
        sw16(c, off + 4);
        sw16(c, off + 6);
        for (u32 i = 2; i < 11; i++) sw32(c, off + i * 4);
        u32 child = g_target(c, off + 0x2C, swptr(c, off + 0x2C));
        u32 sib = g_target(c, off + 0x30, swptr(c, off + 0x30));
        if (model != 0xFFFFFFFFu) g_model(c, model);
        if (child != 0xFFFFFFFFu && depth < 256) g_node(c, child, depth + 1);
        if (sib == 0xFFFFFFFFu) return;
        off = sib;
    }
}

static void g_grid(Conv* c) {
    if (!in_range(c, 0, 0x1C)) return;
    u32 meshes = g_target(c, 0, swptr(c, 0));
    u32 cells = g_target(c, 4, swptr(c, 4));
    sw32(c, 8);
    sw32(c, 12);
    for (u32 i = 0; i < 6; i++) sw16(c, 0x10 + i * 2);
    u32 nMesh = (u16)sw16(c, 0x18);
    u32 nCell = (u16)sw16(c, 0x1A);
    u32* maxtri = calloc(nMesh + 1, sizeof(u32));
    u32* maxidx = calloc(nMesh + 1, sizeof(u32));
    u32* strips = calloc(nMesh + 1, sizeof(u32));
    u32* points = calloc(nMesh + 1, sizeof(u32));
    if (meshes != 0xFFFFFFFFu)
        for (u32 m = 0; m < nMesh; m++) {
            u32 o = meshes + m * 0x18;
            for (u32 i = 0; i < 3; i++) sw32(c, o + i * 4);
            points[m] = g_target(c, o + 12, swptr(c, o + 12));
            strips[m] = g_target(c, o + 16, swptr(c, o + 16));
            sw32(c, o + 20);
        }
    if (cells != 0xFFFFFFFFu)
        for (u32 k = 0; k < nCell; k++) {
            u32 o = cells + k * 8;
            u32 n = sw32(c, o);
            u32 list = g_target(c, o + 4, swptr(c, o + 4));
            if (list == 0xFFFFFFFFu) continue;
            for (u32 j = 0; j < n && j < 0x10000; j++) {
                u32 mesh = (u16)sw16(c, list + j * 4);
                u32 tri = (u16)sw16(c, list + j * 4 + 2);
                if (mesh < nMesh && tri + 3 > maxtri[mesh]) maxtri[mesh] = tri + 3;
            }
        }
    for (u32 m = 0; m < nMesh; m++) {
        if (strips[m] == 0xFFFFFFFFu) continue;
        for (u32 e = 0; e < maxtri[m]; e++) {
            u32 idx = sw16(c, strips[m] + e * 4);
            sw16(c, strips[m] + e * 4 + 2);
            if (idx > maxidx[m]) maxidx[m] = idx;
        }
        if (points[m] != 0xFFFFFFFFu && maxtri[m]) g_points(c, points[m], maxidx[m]);
    }
    free(maxtri);
    free(maxidx);
    free(strips);
    free(points);
}

static void g_gndnode(Conv* c, u32 off, int depth) {
    for (u32 guard = 0; guard < 0x10000; guard++) {
        if ((off & 3) || !in_range(c, off, 0x34)) return;
        if (bit(c->wdone, off >> 2)) return;
        sw32(c, off);
        u32 sub = g_target(c, off + 4, swptr(c, off + 4));
        for (u32 i = 2; i < 11; i++) sw32(c, off + i * 4);
        u32 child = g_target(c, off + 0x2C, swptr(c, off + 0x2C));
        u32 sib = g_target(c, off + 0x30, swptr(c, off + 0x30));
        if (sub != 0xFFFFFFFFu && in_range(c, sub, 8)) {
            swptr(c, sub);
            swptr(c, sub + 4);
        }
        if (child != 0xFFFFFFFFu && depth < 256) g_gndnode(c, child, depth + 1);
        if (sib == 0xFFFFFFFFu) return;
        off = sib;
    }
}

static void soa_nj_gchunk_to_host(u8* r, u32 bm) {
    char ms[5];
    magic_str(bm, ms);
    u32 size = __builtin_bswap32(rd32(r + 4));
    if (size > NJ_MAX_SIZE || (size & 1)) {
        fprintf(stderr, "soa: nj G chunk %p '%s': size 0x%X -- not converted\n", (void*)r, ms, size);
        return;
    }
    u32 node = __builtin_bswap32(rd32(r + 8));
    wr32(r, bm);
    wr32(r + 4, size);
    wr32(r + 8, node);
    wr32(r + 12, __builtin_bswap32(rd32(r + 12)));
    /* the node tree hangs off chunk+8, self-relative from that word: give the walk
     * the whole span from the header so its offsets are data offsets + 8 */
    u32 span = size + 16;
    u32 words = (span + 3) / 4;
    u32 mb = (words * 2 + 7) / 8 + 1;
    u8* maps = calloc(3, mb);
    Conv c = { r + 16, size, maps, maps + mb, maps + 2 * mb, 0, ms };
    if (bm == M_GOBJ || bm == M_gOBJ)
        g_node(&c, 0, 0);
    else
        g_grid(&c);
    if (node) {
        /* node tree: offsets relative to chunk+8 -> data offset = 8 + node - 16 */
        u32 t = node - 8; /* (8 + node) - 16 */
        if (t < size) {
            fprintf(stderr, "soa: nj G chunk %p '%s': ground-node tree at +0x%X (no known reader; words swapped)\n",
                    (void*)r, ms, t);
            g_gndnode(&c, t, 0);
        } else {
            fprintf(stderr, "soa: nj G chunk %p '%s': ground-node tree offset 0x%X outside\n", (void*)r, ms, node);
        }
    }
    if (c.errors) fprintf(stderr, "soa: nj G chunk %p '%s': %d conversion errors\n", (void*)r, ms, c.errors);
    if (trace()) fprintf(stderr, "soa: nj G chunk %p '%s': size 0x%X converted\n", (void*)r, ms, size);
    free(maps);
}

/* ---- MLD chunk refs ------------------------------------------------------- */
void soa_nj_ref_to_host(void* ref) {
    u8* r = ref;
    if (r == NULL) return;
    u32 m = rd32(r);
    u32 bm = __builtin_bswap32(m);
    if (m == M_GOBJ || m == M_GRND || m == M_gOBJ || m == M_gRND) return; /* converted G chunk */
    if (bm == M_GOBJ || bm == M_GRND || bm == M_gOBJ || bm == M_gRND) {
        soa_nj_gchunk_to_host(r, bm);
        return;
    }
    if (known_magic(bm)) { /* an NJ block handed straight to njChunkRelocate */
        soa_nj_block_to_host(r);
        return;
    }
    if (known_magic(m)) return; /* converted NJ block */
    /* raw ref {njcm off; span; njtl off; u32}: the game sets span = -1 once relocated */
    if (rd32(r + 4) == 0xFFFFFFFFu) return;
    for (int i = 0; i < 4; i++) wr32(r + i * 4, __builtin_bswap32(rd32(r + i * 4)));
    if (rd32(r + 4) & 0x80000000u)
        fprintf(stderr, "soa: nj ref %p: span %08X has bit 31 (the game skips it; a second visit would re-swap)\n", ref,
                rd32(r + 4));
    if (trace())
        fprintf(stderr, "soa: nj ref %p: njcm +0x%X span 0x%X njtl +0x%X\n", ref, rd32(r), rd32(r + 4), rd32(r + 8));
}

/* NJ_MAGIC_NCMP (port/include/hooks/nj_load.h): the game compares a block's magic with
 * strncmp(p, "NJCM", 4); a converted block carries it as a host u32, i.e. reversed bytes.
 * 0 when the 4 bytes match m in either order (strncmp's result otherwise). */
int soa_nj_magic_ncmp(const void* p, const void* m) {
    const u8* a = p;
    const u8* b = m;
    if (a[0] == b[3] && a[1] == b[2] && a[2] == b[1] && a[3] == b[0]) return 0;
    return strncmp((const char*)p, (const char*)m, 4);
}
