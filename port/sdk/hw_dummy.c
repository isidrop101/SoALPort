/* Host objects behind the shadowed hardware declarations
 * (port/include/dolphin/gx/GXWGFifo.h, dolphin/hw_regs.h).  Stores to them go
 * nowhere; see those headers for why and what replaces them. */
#include <stdint.h>

typedef union {
    volatile uint8_t u8;
    volatile int8_t s8;
    volatile uint16_t u16;
    volatile int16_t s16;
    volatile uint32_t u32;
    volatile int32_t s32;
    volatile float f32;
} WGFifo;

WGFifo GXWGFifo;
volatile uint16_t __VIRegs[59];
volatile uint32_t __PIRegs[12];
volatile uint16_t __MEMRegs[64];
volatile uint16_t __DSPRegs[32];
volatile uint32_t __DIRegs[16];
volatile uint32_t __SIRegs[64];
volatile uint32_t __EXIRegs[16];
volatile uint32_t __AIRegs[8];
