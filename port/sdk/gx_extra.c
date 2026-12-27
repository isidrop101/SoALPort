/* GX gaps (port/tools/api_gap.py) and the signature adapters the game's calls are
 * renamed to by port/include/prelude.h. */
#include <dolphin/gx.h>
#include <dolphin/card.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

/* ---- adapters ------------------------------------------------------------ */
/* The game's SDK revision: GXSetFog(type, color, startz, endz, nearz, farz). */
void soa_GXSetFog(GXFogType type, GXColor color, f32 startz, f32 endz, f32 nearz, f32 farz) {
    GXSetFog(type, startz, endz, nearz, farz, color);
}

/* The game's SDK: GXSetArray(attr, base, stride).  Aurora uploads `size` bytes from
 * `base`, which the GC call never states.  HEURISTIC: a number of vertices per kind of array
 * (below), clamped to the end of MEM1 when the array lives there.  Vertex data is host order
 * (le = true): every array on PC is written by game C code, emitted by data2c or converted at
 * load (port/notes/port_loaders.md). */
extern void* MEM1Start;
extern void* MEM1End;
void soa_GXSetArray(GXAttr attr, const void* base, u8 stride) {
    uintptr_t p = (uintptr_t)base;
    /* Aurora copies `size` bytes into an 8 MiB per-frame storage buffer at every
     * base change; the chunk strip drawers re-base the TEX0 array per strip, so
     * colour / texcoord arrays get 1 K vertices (strip-local indices), positions
     * and normals (the shared vertex pools) 16 K. */
    u32 size = (stride ? stride : 4) * (attr >= GX_VA_CLR0 ? 0x400u : 0x4000u);
    /* The Ninja strip drawers (src/ninja/drawer/) re-base TEX0 per strip:
     * GXSetArray(GX_VA_TEX0, idx + 1, 6) right after reading the strip length
     * n = idx[-1] (negative = reversed winding) and before GXBegin(.., |n|).  That
     * array holds exactly |n| entries of 6 bytes, so size it from the stream: a field
     * frame has thousands of strips, and 1 K entries for each would overflow Aurora's
     * storage buffer. */
    if (attr >= GX_VA_TEX0 && attr <= GX_VA_TEX7 && stride == 6 && p > 4) {
        s16 n = *(const s16*)(p - 4);
        if (n < 0) n = (s16)-n;
        if (n > 0) size = (u32)n * 6u;
    }
    if (p >= (uintptr_t)MEM1Start && p < (uintptr_t)MEM1End && p + size > (uintptr_t)MEM1End) {
        size = (u32)((uintptr_t)MEM1End - p);
    }
    GXSetArray(attr, base, size, stride, true);
}

/* Our SDK: CARDInit(void); Aurora needs the game/maker codes. */
void soa_CARDInit(void) { CARDInit(SOA_VERSION_CODE, "8P"); }

/* The SDK's CARDProbeEx takes NULL out-pointers; Aurora's does not. */
s32 soa_CARDProbeEx(s32 chan, s32* memSize, s32* sectorSize) {
    s32 m, s;
    s32 r = CARDProbeEx(chan, &m, &s);
    if (memSize != NULL) *memSize = m;
    if (sectorSize != NULL) *sectorSize = s;
    return r;
}

/* GX_BM_LOGIC with an op Aurora cannot express (it aborts the pipeline build, and
 * the bad config then sits in the persistent pipeline cache): approximate.
 * OR -> additive (ONE, ONE), AND -> multiply (ZERO, SRCCLR), the rest -> COPY. */
void soa_GXSetBlendMode(GXBlendMode type, GXBlendFactor src, GXBlendFactor dst, GXLogicOp op) {
    if (type == GX_BM_LOGIC && op != GX_LO_CLEAR && op != GX_LO_COPY && op != GX_LO_NOOP) {
        switch (op) {
        case GX_LO_OR:
            GXSetBlendMode(GX_BM_BLEND, GX_BL_ONE, GX_BL_ONE, GX_LO_COPY);
            return;
        case GX_LO_AND:
            GXSetBlendMode(GX_BM_BLEND, GX_BL_ZERO, GX_BL_SRCCLR, GX_LO_COPY);
            return;
        default:
            GXSetBlendMode(GX_BM_LOGIC, src, dst, GX_LO_COPY);
            return;
        }
    }
    GXSetBlendMode(type, src, dst, op);
}

/* ---- no-ops: write-gather housekeeping, perf metrics, TMEM regions ------- */
void GXResetWriteGatherPipe(void) {}
void GXSetGPMetric(u32 perf0, u32 perf1) { (void)perf0; (void)perf1; }
void GXClearGPMetric(void) {}
void GXReadXfRasMetric(u32* a, u32* b, u32* c, u32* d) { *a = *b = *c = *d = 0; }
u32 GXGetOverflowCount(void) { return 0; }
void GXInitTlutRegion(void* region, u32 tmem_addr, u32 size) { (void)region; (void)tmem_addr; (void)size; }
void* GXSetTlutRegionCallback(void* cb) { (void)cb; return NULL; }
void GXInvalidateTexRegion(const GXTexRegion* region) { (void)region; }
void __GXSetViewportJitter(f32 l, f32 t, f32 w, f32 h, f32 n, f32 f, u32 field) {
    GXSetViewport(l, t, w, h, n, f);
    (void)field;
}
void GXSetMisc(GXMiscToken token, u32 val) { (void)token; (void)val; }
void GXAbortFrame(void) {}
void GXInitFifoLimits(GXFifoObj* fifo, u32 hi, u32 lo) { (void)fifo; (void)hi; (void)lo; }

/* ---- draw sync: tokens complete immediately ------------------------------ */
static u16 s_draw_token;
void GXSetDrawSync(u16 token) { s_draw_token = token; }
u16 GXReadDrawSync(void) { return s_draw_token; }

/* ---- EFB / scaling ------------------------------------------------------- */
f32 GXGetYScaleFactor(u16 efbHeight, u16 xfbHeight) {
    return efbHeight ? (f32)xfbHeight / (f32)efbHeight : 1.0f;
}
void GXPeekARGB(u16 x, u16 y, u32* color) {
    /* No EFB readback yet (fbfx reads it). */
    (void)x; (void)y;
    *color = 0;
}

/* GXGetTexObjLODAll: Aurora has it as a TODO.
 * Aurora's GXTexObj_ keeps the hardware mode0/mode1 words first, in the GC bit
 * layout, so the SDK's field decode applies unchanged (the framebuffer-copy
 * effect, fbfxInstall, reads the LOD state back before re-initialising it). */
void GXGetTexObjLODAll(const GXTexObj* obj, u32* min_filt, u32* mag_filt, f32* min_lod, f32* max_lod,
                 f32* lod_bias, u8* bias_clamp, u8* edge_lod, u32* max_aniso) {
    static const u8 hw2gx[8] = {GX_NEAR, GX_NEAR_MIP_NEAR, GX_LIN_MIP_NEAR, GX_NEAR,
                                GX_LINEAR, GX_NEAR_MIP_LIN, GX_LIN_MIP_LIN, GX_NEAR};
    const u32* w = (const u32*)obj;
    u32 mode0 = w[0], mode1 = w[1];
    *min_filt = hw2gx[(mode0 >> 5) & 7];
    *mag_filt = (mode0 >> 4) & 1;
    *min_lod = (f32)(mode1 & 0xFF) / 16.0f;
    *max_lod = (f32)((mode1 >> 8) & 0xFF) / 16.0f;
    *lod_bias = (f32)(s8)((mode0 >> 9) & 0xFF) / 32.0f;
    *bias_clamp = (u8)((mode0 >> 21) & 1);
    *edge_lod = (u8)!((mode0 >> 8) & 1);
    *max_aniso = (mode0 >> 19) & 3;
}

/* ---- EFB copy destinations vs. reused memory (SOA_COPY_LOG=1 logs them) -----------------
 * Aurora maps a GXCopyTex destination pointer to its render texture for good
 * (copyTextures[dest]); any later GXInitTexObj on that address samples the old
 * EFB copy.  On the GameCube the copy IS the memory: once the game loads other
 * data there (a freed render target reused by the res heap), the texture is
 * that data.  Track each copy's destination
 * and size; a texture object initialised on that address with a DIFFERENT
 * size is ordinary data, so the copy texture is destroyed first.  Same-size
 * reads (the fbfx and texcopy render targets sampling their own copy) keep it. */
#include <dolphin/gx/GXExtra.h>

typedef struct SoaCopyDst {
    const void* dest;
    u16 w, h;
    u32 fmt;
} SoaCopyDst;

#define SOA_COPY_DSTS 64
static SoaCopyDst s_copy_dst[SOA_COPY_DSTS];
static u16 s_copy_w, s_copy_h;
static u32 s_copy_fmt;

void soa_GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap) {
    s_copy_w = wd;
    s_copy_h = ht;
    s_copy_fmt = (u32)fmt;
    GXSetTexCopyDst(wd, ht, fmt, mipmap);
}

void soa_GXCopyTex(void* dest, GXBool clear) {
    int free_i = -1;
    for (int i = 0; i < SOA_COPY_DSTS; i++) {
        if (s_copy_dst[i].dest == dest) {
            free_i = i;
            break;
        }
        if (free_i < 0 && s_copy_dst[i].dest == NULL) free_i = i;
    }
    if (free_i < 0) free_i = (int)(((uintptr_t)dest >> 5) % SOA_COPY_DSTS); /* table full: replace one */
    s_copy_dst[free_i].dest = dest;
    s_copy_dst[free_i].w = s_copy_w;
    s_copy_dst[free_i].h = s_copy_h;
    s_copy_dst[free_i].fmt = s_copy_fmt;
    GXCopyTex(dest, clear);
}

static void soa_copy_dst_check(const void* data, u16 w, u16 h) {
    if (data == NULL) return;
    for (int i = 0; i < SOA_COPY_DSTS; i++) {
        if (s_copy_dst[i].dest != data) continue;
        if (s_copy_dst[i].w != w || s_copy_dst[i].h != h) {
            static int log = -1;
            if (log < 0) log = getenv("SOA_COPY_LOG") != NULL;
            if (log) fprintf(stderr, "soa: copy tex %p (%ux%u) reused as %ux%u: dropped\n", data,
                             s_copy_dst[i].w, s_copy_dst[i].h, w, h);
            GXDestroyCopyTex((void*)data);
            s_copy_dst[i].dest = NULL;
        }
        return;
    }
}

void soa_GXInitTexObj(GXTexObj* obj, const void* data, u16 width, u16 height, GXTexFmt format,
                      GXTexWrapMode wrapS, GXTexWrapMode wrapT, GXBool mipmap) {
    soa_copy_dst_check(data, width, height);
    GXInitTexObj(obj, data, width, height, format, wrapS, wrapT, mipmap);
}

void soa_GXInitTexObjCI(GXTexObj* obj, const void* data, u16 width, u16 height, GXCITexFmt format,
                        GXTexWrapMode wrapS, GXTexWrapMode wrapT, GXBool mipmap, u32 tlut) {
    soa_copy_dst_check(data, width, height);
    GXInitTexObjCI(obj, data, width, height, format, wrapS, wrapT, mipmap, tlut);
}

/* ---- CPU writes into an EFB copy destination -----------------
 * The scratch screen texture (resCtx, 0x1869E, 1024x512) is general texture memory: the
 * battle end copies the frozen frame into it (screenCaptureCopy), and the results screen then
 * loads its sprite atlas into the SAME buffer through the resource manager
 * (resTexUpload / resUploadLod copy the texels, then DCFlushRange the range).  On the GameCube the
 * memory is simply overwritten; Aurora keeps mapping the buffer to the copy texture
 * (copyTextures[dest]), and the sprites would sample the frozen frame.  A flush that overlaps a
 * copy destination means the CPU rewrote it: destroy the copy so the texture is the memory again.
 * soa_GXCopyTex re-registers the buffer on the next EFB copy. */
void soa_DCFlushRange(void* addr, u32 nBytes) {
    DCFlushRange(addr, nBytes);
    uintptr_t a0 = (uintptr_t)addr, a1 = a0 + nBytes;
    for (int i = 0; i < SOA_COPY_DSTS; i++) {
        SoaCopyDst* c = &s_copy_dst[i];
        if (c->dest == NULL) continue;
        uintptr_t d0 = (uintptr_t)c->dest;
        uintptr_t d1 = d0 + GXGetTexBufferSize(c->w, c->h, c->fmt, GX_FALSE, 0);
        if (a0 < d1 && d0 < a1) {
            static int log = -1;
            if (log < 0) log = getenv("SOA_COPY_LOG") != NULL;
            if (log) fprintf(stderr, "soa: copy tex %p (%ux%u) overwritten by a CPU flush %p+%x: dropped\n",
                             c->dest, c->w, c->h, addr, nBytes);
            GXDestroyCopyTex((void*)c->dest);
            c->dest = NULL;
        }
    }
}
