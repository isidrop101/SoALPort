#ifndef HOOKS_MEM_FOREIGN_H
#define HOOKS_MEM_FOREIGN_H

/* the PC side of the patches (port/patches/): memReallocAny on a pointer no pool owns returns a
 * copy of `size` bytes in a fresh game-heap block (port/sdk/mem_foreign.c). */

void* soa_mem_realloc_foreign(void* p, unsigned int size);

#define MEM_REALLOC_FOREIGN(p, size) return soa_mem_realloc_foreign((p), (size))

#endif
