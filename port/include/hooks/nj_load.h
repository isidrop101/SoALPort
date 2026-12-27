#ifndef HOOKS_NJ_LOAD_H
#define HOOKS_NJ_LOAD_H

/* the PC side of the patches (port/patches/): convert Ninja data to host order in place, once,
 * before the game's relocation pass (port/sdk/loader_nj.c). */

void soa_nj_ref_to_host(void* ref);
void soa_nj_block_to_host(void* block);

/* the GC u32 value of a plist word the loader swapped as two u16 halves */
#define NJ_PL32(p) (((u32)((u16*)(p))[0] << 16) | ((u16*)(p))[1])

/* the 'g' marker on a host-order magic word: its top byte */
#define NJ_MARK_G(c) (*(u32*)(c) = (*(u32*)(c) & 0x00FFFFFFu) | 0x67000000u)

/* the GC s16 at +0 of a vlist word the loader swapped as a u32: its high half */
#define NJ_VL16(p) ((s16)(*(u32*)(p) >> 16))

/* strncmp(p, m, 4) of a magic word, matching the raw and the host-u32 byte order */
int soa_nj_magic_ncmp(const void* p, const void* m);
#define NJ_MAGIC_NCMP(p, m) soa_nj_magic_ncmp((p), (m))

#define NJ_LOAD_REF(c) soa_nj_ref_to_host(c)
#define NJ_LOAD_BLOCK(b) soa_nj_block_to_host(b)

#endif
