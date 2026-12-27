#ifndef DOLPHIN_GX_GXRAW_H
#define DOLPHIN_GX_GXRAW_H

/* PC-port shadow of include/dolphin/gx/GXRaw.h: the same macros, routed
 * through Aurora's GXCmd / GXParam encoder instead of raw GXWGFifo stores. */

#include "dolphin/gx/GXWGFifo.h"

#define GX_BP_LOAD_REG(x)  (GXCmd1u8(0x61), GXParam1u32((u32)(x)))
#define GX_XF_LOAD_REG(addr, x) \
    (GXCmd1u8(0x10), GXParam1u32((u32)(addr)), GXParam1u32((u32)(x)))
#define GX_XF_LOAD_REGS(n, addr) \
    (GXCmd1u8(0x10), GXParam1u32((u32)((((n) - 1) << 16) | (addr))))
#define GX_CP_LOAD_REG(addr, x) \
    (GXCmd1u8(0x08), GXParam1u8((u8)(addr)), GXParam1u32((u32)(x)))
#define GX_GET_REG(reg, st, end) \
    (((u32)(reg) >> (31 - (end))) & ((1u << ((end) - (st) + 1)) - 1))

#endif /* DOLPHIN_GX_GXRAW_H */
