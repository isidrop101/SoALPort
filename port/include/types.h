#ifndef TYPES_H
#define TYPES_H

/* PC-port shadow of include/types.h (port/include is FIRST on the host include
 * path, so every `#include "types.h"` from src/ lands here).  Same names as
 * include/types.h, but fixed-width: on LP64 Linux `long` is 64-bit, so the
 * SDK's `u32 = unsigned long` would silently widen every u32 to 8 bytes.
 * Keep in step with include/types.h (names only; the widths are the point). */

#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;

typedef int8_t s8;
typedef s8 sbyte; /* include/types.h: `char` in the European version; the host's char is signed too (-fsigned-char) */
typedef int16_t s16;
typedef int32_t s32;
typedef int64_t s64;

/* pointer-sized unsigned integer for address arithmetic (include/types.h:
 * `unsigned long`, 32-bit on the GC; here the host's uintptr_t). */
typedef uintptr_t uptr;
typedef intptr_t sptr; /* include/types.h: signed long (= s32 on the GC) */

typedef float f32;
typedef double f64;

typedef int BOOL;

#ifndef NULL
#define NULL ((void*)0)
#endif

#define FALSE 0
#define TRUE 1

#include "hooks/gqr.h" /* the clamped float-to-integer stores, for the patches */

#endif /* TYPES_H */
