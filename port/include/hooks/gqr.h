#ifndef GAME_GFX_GQR_H
#define GAME_GFX_GQR_H

#include "types.h"

/* Portable C for the paired-single stores to u8, u16, s8 and s16 that the game does in inline asm (GQR2 to GQR5): the value is
 * cut towards zero and clamped to the range of the type. The loads need no helper, a cast does the same. */
/* The guard has the name of the header of the decompilation that this was: where that one still exists, only the first counts. */

static inline u8 gqrStU8(f32 x) {
    if (!(x > 0.0f)) return 0; /* also NaN */
    if (x >= 255.0f) return 255;
    return (u8)x;
}

static inline s8 gqrStS8(f32 x) {
    if (x <= -128.0f) return -128;
    if (x >= 127.0f) return 127;
    if (x != x) return 0;
    return (s8)x;
}

static inline u16 gqrStU16(f32 x) {
    if (!(x > 0.0f)) return 0;
    if (x >= 65535.0f) return 65535;
    return (u16)x;
}

static inline s16 gqrStS16(f32 x) {
    if (x <= -32768.0f) return -32768;
    if (x >= 32767.0f) return 32767;
    if (x != x) return 0;
    return (s16)x;
}

#endif
