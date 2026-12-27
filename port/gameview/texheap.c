/* PC-only: texture memory past the GameCube's 6 MB.  The resource manager's image buffers come from one fixed OS heap
 * (memArenaAlt, 0x600000 bytes of MEM1), which a field plus a ship-battle arena nearly fill.  When it runs out,
 * resHeapAllocClear fails, recRegisterGvr drops the texture, and the next texlist bind looks for a loose file on the disc and
 * crashes.
 * --wrap=resHeapAllocClear: when the heap is full, a 32-byte aligned block from the C heap instead (below 4 GB like MEM1:
 * glibc's brk heap follows the non-PIE executable, port/sdk/main.c), recorded so --wrap=resDescFree hands it back to
 * free().  The game's own allocations are untouched while the heap has room. */
#include "types.h"
#include "ninja/texture.h"
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

s32 __real_resHeapAllocClear(s32 arg0, u32 size, void** out);
s32 __real_resDescFree(ResDesc* d);

static void** s_blk;
static s32 s_n, s_cap;
static u32 s_bytes;

s32 __wrap_resHeapAllocClear(s32 arg0, u32 size, void** out) {
    s32 r = __real_resHeapAllocClear(arg0, size, out);
    void* p;
    u32 n;
    if (r != 3) return r;
    n = (size + 31u) & ~31u;
    p = aligned_alloc(32, n != 0 ? n : 32);
    if (p == NULL || (uintptr_t)p + n > 0xFFFFFFFFull) {
        free(p);
        fprintf(stderr, "soa: texheap: no low memory for %u bytes\n", (unsigned)size);
        return 3;
    }
    memset(p, 0, n);
    if (s_n == s_cap) {
        void** q = realloc(s_blk, (size_t)(s_cap ? s_cap * 2 : 256) * sizeof(void*));
        if (q == NULL) {
            free(p);
            return 3;
        }
        s_blk = q;
        s_cap = s_cap ? s_cap * 2 : 256;
    }
    s_blk[s_n++] = p;
    s_bytes += n;
    if (s_n == 1 || (s_n & 63) == 0)
        fprintf(stderr, "soa: texheap: the 6 MB texture heap is full; %d image(s) / %u KB outside it\n", (int)s_n,
                (unsigned)(s_bytes >> 10));
    *out = p;
    return 0;
}

s32 __wrap_resDescFree(ResDesc* d) {
    s32 i;
    for (i = s_n - 1; i >= 0; i--) {
        if (s_blk[i] == d->buf) {
            free(d->buf);
            s_blk[i] = s_blk[--s_n];
            return 0;
        }
    }
    return __real_resDescFree(d);
}
