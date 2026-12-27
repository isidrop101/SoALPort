#ifndef DOLPHIN_HW_REGS_H
#define DOLPHIN_HW_REGS_H

/* PC-port shadow of include/dolphin/hw_regs.h.  mwcc's absolute-address
 * declarations (`type name : addr`) become plain host objects
 * (port/sdk/hw_dummy.c): reads return zero, writes are ignored.  Only the SDK
 * touches them on the GameCube, and region C is not compiled on PC. */

#include "types.h"

#define AT_ADDRESS(addr)

typedef volatile u32 vu32;
typedef volatile u16 vu16;

extern vu16 __VIRegs[59];
extern vu32 __PIRegs[12];
extern vu16 __MEMRegs[64];
extern vu16 __DSPRegs[32];
extern vu32 __DIRegs[16];
extern vu32 __SIRegs[64];
extern vu32 __EXIRegs[16];
extern vu32 __AIRegs[8];

#define VI_DISP_CONFIG 1
#define PI_INTRPT_SRC  0
#define PI_INTRPT_MASK 1
#define PI_RESETCODE   9
#define MEM_PROT_TYPE      8
#define MEM_INTRPT_MASK    14
#define MEM_INTRPT_SRC     15
#define MEM_INTRPT_FLAG    16
#define MEM_INTRPT_ADDR_LO 17
#define MEM_INTRPT_ADDR_HI 18
#define MEM_UNK_FLAG       20

#endif /* DOLPHIN_HW_REGS_H */
