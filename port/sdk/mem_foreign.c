/* memReallocAny on a pointer no game pool owns (port/include/hooks/mem_foreign.h).
 *
 * The original warns and runs memRealloc on memPools[-1], taking the 0x20 bytes before
 * the pointer as a block header (for the battle stage models: the .sml record table).
 * What survives of that is a fresh block holding the first `size` bytes, which the caller
 * keeps; the header's prev/next words are written through, and the fake old block is
 * "freed".  Here: a fresh block from the game allocator (same pool selection as
 * memAlloc) holding the same bytes, and nothing else is touched. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

void* memAlloc(int size);

void* soa_mem_realloc_foreign(void* p, unsigned int size) {
    void* n;
    if (p == NULL) return NULL;
    n = memAlloc((int)size);
    if (n == NULL) {
        fprintf(stderr, "soa: memReallocAny(%p, 0x%x): not a pool block, and no memory for a copy\n", p, size);
        return p;
    }
    memcpy(n, p, size);
    if (getenv("SOA_BTL_LOG"))
        fprintf(stderr, "soa: memReallocAny(%p, 0x%x): not a pool block -> copy %p\n", p, size, n);
    return n;
}
