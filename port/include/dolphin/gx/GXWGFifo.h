#ifndef DOLPHIN_GX_GXWGFIFO_H
#define DOLPHIN_GX_GXWGFIFO_H

/* PC-port shadow of include/dolphin/gx/GXWGFifo.h.
 *
 * On the GameCube GXWGFifo is the write-gather pipe at 0xCC008000 (mwcc
 * absolute-address declaration).  On the host there is no such address, and a
 * plain C store cannot be intercepted, so here it is an ordinary host object
 * (port/sdk/hw_dummy.c) whose stores go NOWHERE.  It is marked deprecated so
 * every direct `GXWGFifo.x = v` left in src/ shows up as a hostcheck warning
 * ("port-wgfifo"): those sites must go through the GXVert.h / GXRaw.h helpers
 * (GXPosition3f32, GXCmd1u8, GXParam1u32 ...), which the port maps onto
 * Aurora's FIFO encoder. */

#include "types.h"

typedef volatile u8 vu8;
typedef volatile u16 vu16;
typedef volatile u32 vu32;
typedef volatile f32 vf32;
typedef volatile s8 vs8;
typedef volatile s16 vs16;
typedef volatile s32 vs32;

typedef union {
    vu8 u8;
    vs8 s8;
    vu16 u16;
    vs16 s16;
    vu32 u32;
    vs32 s32;
    vf32 f32;
} WGFifo;

extern WGFifo GXWGFifo __attribute__((deprecated(
    "port-wgfifo: raw write-gather store is lost on PC; use GXVert.h/GXRaw.h helpers")));

/* Aurora's FIFO entry points (lib/gx/fifo.cpp under TARGET_PC). */
void GXCmd1u8(const u8 x);
void GXCmd1u16(const u16 x);
void GXCmd1u32(const u32 x);
void GXParam1u8(const u8 x);
void GXParam1u16(const u16 x);
void GXParam1u32(const u32 x);
void GXParam1s8(const s8 x);
void GXParam1s16(const s16 x);
void GXParam1s32(const s32 x);
void GXParam1f32(const f32 x);

#endif /* DOLPHIN_GX_GXWGFIFO_H */
