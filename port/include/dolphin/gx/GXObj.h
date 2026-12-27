#ifndef DOLPHIN_GX_GXOBJ_H
#define DOLPHIN_GX_GXOBJ_H

/* PC-port shadow of include/dolphin/gx/GXObj.h: the opaque GX objects at
 * AURORA's TARGET_PC sizes (aurora include/dolphin/gx/GXStruct.h, GXFifo.h).
 * Game code only allocates them and passes pointers; Aurora writes the
 * larger host layout, so the game-side storage must be at least this big. */

#include "types.h"

typedef struct GXTexObj { u32 dummy[16]; } GXTexObj;
typedef struct GXTlutObj { u32 dummy[10]; } GXTlutObj;
typedef struct GXLightObj { u32 dummy[16]; } GXLightObj;
typedef struct GXFifoObj { u8 dummy[0x80]; } GXFifoObj;

#endif /* DOLPHIN_GX_GXOBJ_H */
