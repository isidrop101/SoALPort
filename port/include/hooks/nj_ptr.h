#ifndef HOOKS_NJ_PTR_H
#define HOOKS_NJ_PTR_H

/* the PC side of the patches (port/patches/): a pointer slot in data from the disc stays 4 bytes.  Clang's `T* __ptr32` is such a pointer: it
 * widens to a real pointer by itself when it is read and narrows when it is written.  __uptr: without a sign, so it never widens to
 * a negative address.  Everything a slot points at has to be below 2 GB, as the game also keeps addresses in s32 (port/sdk/main.c). */

#include <stdint.h>

#define NJPTR(T) T* __ptr32 __uptr
/* NJP widens a slot by hand.  Clang needs that at two kinds of places, else it stops with "error in backend": a copy of a large struct
 * through a slot, and a call through a slot that holds a function. */
#define NJP(T, x) ((T*)(x))
#define NJH(p) (p)
#define NJALLOCCLR(lv, size, pool) \
    do { void* nj_alloc_; memAllocClear(&nj_alloc_, (size), (pool)); (lv) = (__typeof__(lv))(uintptr_t)nj_alloc_; } while (0)
#define NJGETMOTION(src, lv, idx, n) \
    do { void* nj_mot_ = 0; btlResGetMotion(src, (void*)&nj_mot_, idx, n); (lv) = NJH(nj_mot_); } while (0)
#define NJOBJCLONE(src, lv) \
    do { void* nj_clone_ = 0; njObjectClone(src, (void*)&nj_clone_); (lv) = NJH(nj_clone_); } while (0)
#define NJD(pp) ((__typeof__(*(pp)))(uintptr_t)*(const unsigned int*)(pp))

#define NJMOTMATCREATE(obj, n, lv) \
    do { void* nj_mm_ = 0; btlEffMotMatCreate(obj, n, (void*)&nj_mm_); (lv) = NJH(nj_mm_); } while (0)
#define NJMOTMATRELEASE(obj, n, lv) \
    do { void* nj_mm_ = NJP(void, lv); btlEffMotMatRelease(obj, n, (void*)&nj_mm_); (lv) = NJH(nj_mm_); } while (0)

#define NJFINDMA(lv) \
    ({ void* nj_ma_ = 0; int nj_mar_ = (int)btlFindMaNamedActor((void*)&nj_ma_); (lv) = NJH(nj_ma_); nj_mar_; })

#define NJROOTMODEL(node, lv) \
    do { void* nj_root_ = 0; btlNodeGetRootModel(node, (void*)&nj_root_); (lv) = NJH(nj_root_); } while (0)

#define NJGETMOTIONR(src, lv, idx, n) \
    ({ void* nj_motr_ = 0; int nj_r_ = (int)btlResGetMotion(src, (void*)&nj_motr_, idx, n); (lv) = NJH(nj_motr_); nj_r_; })

#define NJSWAPMESH(a, b, kind, lv) \
    do { void* nj_mesh_ = NJP(void, lv); btlNodeSwapMesh(a, b, kind, (void*)&nj_mesh_); (lv) = NJH(nj_mesh_); } while (0)

/* HOSTSZ(gc, T): the size of a block that a native-pointer record T views.  The GC
 * allocates `gc` bytes (T has 4-byte pointers there); on the 64-bit host sizeof(T) is larger and a
 * GC-literal block is overrun (heap cell header smashed).  Same constant on GC. */
#define HOSTSZ(gc, T) (sizeof(void*) == 4 ? (gc) : sizeof(T))

/* PPCDIV(a, b): b == 0 gives the PowerPC result instead of a SIGFPE. */
#define PPCDIV(a, b) ((b) == 0 ? ((a) < 0 ? -1 : 0) : (a) / (b))

/* PPCMOD(a, b): b == 0 leaves a (PowerPC divw/mullw/subf), instead of a SIGFPE. */
#define PPCMOD(a, b) ((b) == 0 ? (a) : (a) % (b))
/* PPCF2B(x): through s32, so the store keeps the low byte as the PowerPC's fctiwz + stb does. */
#define PPCF2B(x) ((s32)(x))

/* NJVL16(p): the halfword at BE byte address p of a Ninja VERTEX-chunk list.  The PC loader swaps vlists as u32 words
 * (loader_nj.c: header size<<16|flags<<8|type, nb<<16|idx0), so a BE halfword read at p is the OTHER half of the host word:
 * p ^ 2.  Chunk headers/counts of njCnkVtx* (njCnkVtxCount/First/Copy/CopyUnique) go through it. */
#define NJVL16(p) (*(unsigned short*)((uintptr_t)(p) ^ 2))

/* HITKEY_GET(h) / HITKEY_SET(h, v): mask = high half, id = low half, as on the GC. */
#define HITKEY_GET(h) ((((unsigned)(h)->mask) << 16) | (unsigned)(h)->id)
#define HITKEY_SET(h, v) \
    do { unsigned hk_ = (v); (h)->mask = (unsigned short)(hk_ >> 16); (h)->id = (unsigned short)hk_; } while (0)

/* NJVL16S(p): NJVL16 for a signed halfword; `p` is evaluated once, an lvalue. */
#define NJVL16S(p) (*(short*)((uintptr_t)(p) ^ 2))

/* PACK4: no padding between members, 4-aligned. */
#define PACK4 __attribute__((packed, aligned(4)))

#endif
