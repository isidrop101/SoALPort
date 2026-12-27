/* PC-only: the byte order of the ship battles' AI tables (.tec): big-endian s16, in records of
 * 4 x {cond, param, then[4], else[4]}, then the u32 terminator FFFE FFFE.
 * --wrap=sbAiLoadScript swaps a table in place once it is loaded (the records end at the terminator; at most 64). */
#include "types.h"
#include <stdint.h>

void __real_sbAiLoadScript(void);
extern void* sbAiScript;

static void tec_to_host(u8* p) {
    s32 k, i;
    if (p == NULL) return;
    for (k = 0; k < 64 && !(p[k * 0x50] == 0xFF && p[k * 0x50 + 1] == 0xFE); k++) {}
    if (k >= 64) return;
    for (i = 0; i < k * 0x50 + 4; i += 2) {
        u8 t = p[i];
        p[i] = p[i + 1], p[i + 1] = t;
    }
}

void __wrap_sbAiLoadScript(void) {
    __real_sbAiLoadScript();
    tec_to_host((u8*)sbAiScript);
}
