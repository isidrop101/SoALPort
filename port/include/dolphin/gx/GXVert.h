#ifndef DOLPHIN_GX_GXVERT_H
#define DOLPHIN_GX_GXVERT_H

/* PC-port shadow of include/dolphin/gx/GXVert.h: Aurora implements every
 * immediate-mode vertex function as a real function under TARGET_PC
 * (aurora include/dolphin/gx/GXVert.h), so here they are prototypes only. */

#include "types.h"
#include "dolphin/gx/GXWGFifo.h"

void GXEnd(void);
void GXPosition3f32(f32 x, f32 y, f32 z);
void GXPosition3u16(u16 x, u16 y, u16 z);
void GXPosition3s16(s16 x, s16 y, s16 z);
void GXPosition3u8(u8 x, u8 y, u8 z);
void GXPosition3s8(s8 x, s8 y, s8 z);
void GXPosition2f32(f32 x, f32 y);
void GXPosition2u16(u16 x, u16 y);
void GXPosition2s16(s16 x, s16 y);
void GXPosition2u8(u8 x, u8 y);
void GXPosition2s8(s8 x, s8 y);
void GXPosition1x16(u16 index);
void GXPosition1x8(u8 index);
void GXNormal3f32(f32 x, f32 y, f32 z);
void GXNormal3s16(s16 x, s16 y, s16 z);
void GXNormal3s8(s8 x, s8 y, s8 z);
void GXNormal1x16(u16 index);
void GXNormal1x8(u8 index);
void GXColor4u8(u8 r, u8 g, u8 b, u8 a);
void GXColor3u8(u8 r, u8 g, u8 b);
void GXColor1u32(u32 clr);
void GXColor1u16(u16 clr);
void GXColor1x16(u16 index);
void GXColor1x8(u8 index);
void GXTexCoord2f32(f32 s, f32 t);
void GXTexCoord1f32(f32 s);
void GXTexCoord2u16(u16 s, u16 t);
void GXTexCoord1u16(u16 s);
void GXTexCoord2s16(s16 s, s16 t);
void GXTexCoord1s16(s16 s);
void GXTexCoord2u8(u8 s, u8 t);
void GXTexCoord1u8(u8 s);
void GXTexCoord2s8(s8 s, s8 t);
void GXTexCoord1s8(s8 s);
void GXTexCoord1x16(u16 index);
void GXTexCoord1x8(u8 index);

#endif /* DOLPHIN_GX_GXVERT_H */
