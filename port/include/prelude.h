/* port/include/prelude.h -- force-included (-include) into every game/Ninja TU
 * of the PC build (and of port/tools/hostcheck.py).  Never seen by mwcc.
 *
 *  1. asserts the host model the port assumes (little-endian, 8-bit signed
 *     char like mwcc's default, 4-byte int, IEEE float);
 *  2. neutralises CodeWarrior-only spellings;
 *  3. declares the mwcc intrinsics the game uses (__fabs, __frsqrte, __rlwinm,
 *     __rlwimi, __stwbrx, __sthbrx, __abs ...) with external linkage, so the
 *     sources that redeclare them (`extern double __fabs(double);`) stay
 *     compatible; the bodies are in port/sdk/mwcc_intrinsics.c;
 *  4. renames the SDK entry points whose signature in the game's SDK differs from
 *     Aurora's, so the game's calls land on an adapter in port/sdk/ instead of
 *     on Aurora's symbol with the wrong ABI. */
#ifndef SOA_PORT_PRELUDE_H
#define SOA_PORT_PRELUDE_H

#if !defined(__BYTE_ORDER__) || __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "the SoA port assumes a little-endian host"
#endif
#if defined(__CHAR_UNSIGNED__)
#error "mwcc's plain char is signed (lbz+extsb); build with -fsigned-char"
#endif
_Static_assert(sizeof(int) == 4, "int must be 32-bit");
_Static_assert(sizeof(float) == 4 && sizeof(double) == 8, "IEEE float/double");

/* ---- CodeWarrior-only spellings ---------------------------------------- */
#define __declspec(x)
#define __option(x) 0
#ifndef __MWERKS__
#define __sync()  __atomic_thread_fence(__ATOMIC_SEQ_CST)
#define __isync() ((void)0)
#endif

/* The game's `void main(void)` (src/game/sys/main.c) is entered from the
 * port's own main (port/sdk/main.c) after Aurora is up. */
#define main soa_game_main

/* Low memory: include/dolphin/os.h addresses the OS globals page (bus clock at
 * +0xF8 ...) off OS_BASE_CACHED.  Aurora emulates MEM1 at OSBaseAddress and
 * keeps the same globals there (OSTime.cpp writes __OSBusClock). */
extern unsigned long OSBaseAddress; /* uintptr_t in Aurora */
#define OS_BASE_CACHED OSBaseAddress

/* ---- mwcc intrinsics (port/sdk/mwcc_intrinsics.c) ----------------------- */
double __fabs(double x);
float __fabsf(float x);
double __fnabs(double x);
double __frsqrte(double x);
float __fres(float x);
double __fsel(double a, double b, double c);
int __abs(int x);
int __labs(int x);
int __cntlzw(unsigned int x);
int __rlwinm(int rs, int sh, int mb, int me);
int __rlwnm(int rs, int rb, int mb, int me);
int __rlwimi(int ra, int rs, int sh, int mb, int me);
void __stwbrx(unsigned int v, void* base, int off);
void __sthbrx(unsigned short v, void* base, int off);
unsigned int __lwbrx(void* base, int off);
unsigned short __lhbrx(void* base, int off);
void* __memcpy(void* dst, const void* src, unsigned long n);

/* ---- SDK signature adapters (port/sdk/gx_extra.c) ----------------------- */
/* Our SDK revision: GXSetFog(type, color, startz, endz, nearz, farz);
 * Aurora (later SDK): GXSetFog(type, startz, endz, nearz, farz, color). */
#define GXSetFog soa_GXSetFog
/* Our SDK: GXSetArray(attr, base, stride); Aurora wants (attr, base, size,
 * stride, le).  The adapter passes an unknown size and big-endian data. */
#define GXSetArray soa_GXSetArray
/* Our SDK: CARDInit(void); Aurora: CARDInit(const char* game, const char* maker). */
#define CARDInit soa_CARDInit
/* The SDK's CARDProbeEx accepts NULL memSize/sectorSize (memdrvPollFrame passes
 * both NULL); Aurora's dereferences them. */
#define CARDProbeEx soa_CARDProbeEx
/* Aurora's WebGPU backend has no logic ops beyond CLEAR/COPY/NOOP and aborts on
 * the rest; the fbfx screen effects use OR/AND (port/sdk/gx_extra.c maps them). */
#define GXSetBlendMode soa_GXSetBlendMode
/* Disc timing (port/sdk/dvd_timing.c): async reads complete after a modelled
 * drive delay; the game's scripts rely on a load taking some frames. */
#define DVDReadAsyncPrio soa_DVDReadAsyncPrio
/* MSL rand (0..0x7FFF, the game divides by 32767): port/sdk/msl_extra.c. */
#define rand soa_rand
#define srand soa_srand
/* EFB copy destinations reused as ordinary texture memory (port/sdk/gx_extra.c). */
#define GXSetTexCopyDst soa_GXSetTexCopyDst
#define GXCopyTex soa_GXCopyTex
#define GXInitTexObj soa_GXInitTexObj
#define DCFlushRange soa_DCFlushRange
#define GXInitTexObjCI soa_GXInitTexObjCI
#define DVDGetCommandBlockStatus soa_DVDGetCommandBlockStatus
#define DVDCancel soa_DVDCancel

/* ---- paired-single matrix library -> Aurora's C versions --------------- */
/* The game calls the PS* (paired-single asm) entry points by symbol; Aurora
 * implements the C_* versions (and only maps PS* by macro in its own mtx.h). */
#define PSMTXConcat C_MTXConcat
#define PSMTXCopy C_MTXCopy
#define PSMTXIdentity C_MTXIdentity
#define PSMTXInverse C_MTXInverse
#define PSMTXMultVec C_MTXMultVec
#define PSMTXMultVecArray C_MTXMultVecArray
#define PSMTXMultVecArraySR C_MTXMultVecArraySR
#define PSMTXMultVecSR C_MTXMultVecSR
#define PSMTXQuat C_MTXQuat
#define PSMTXRotAxisRad C_MTXRotAxisRad
#define PSMTXRotRad C_MTXRotRad
#define PSMTXRotTrig C_MTXRotTrig
#define PSMTXScale C_MTXScale
#define PSMTXTrans C_MTXTrans
#define PSMTXTranspose C_MTXTranspose
#define PSVECCrossProduct C_VECCrossProduct
#define PSVECDotProduct C_VECDotProduct
#define PSVECMag C_VECMag
#define PSVECNormalize C_VECNormalize
#define PSVECSquareMag C_VECSquareMag
#define PSVECSubtract C_VECSubtract
#define QUATSlerp C_QUATSlerp

/* ---- the macros of port/patches/: the decomp does not know them ---------- */
#include "hooks/be.h"
#include "hooks/btl_load.h"
#include "hooks/lbl_off.h"
#include "hooks/mem_foreign.h"
#include "hooks/nj_load.h"
#include "hooks/nj_ptr.h"
#include "hooks/save_blob.h"
#include "hooks/sct_load.h"
#include "hooks/spr_load.h"
#include "hooks/tpl_load.h"

#endif /* SOA_PORT_PRELUDE_H */
