#ifndef HOOKS_SCT_LOAD_H
#define HOOKS_SCT_LOAD_H

/* the PC side of the patches (port/patches/).  The script image is in host order after
 * soa_sct_to_host (port/sdk/loader_sct.c), so a GC `stwbrx` repair of a token
 * becomes "store the byte-swapped VALUE" (the port's __stwbrx stores v as is). */

void soa_sct_to_host(void* buf, unsigned size);

#define SCT_LOAD(buf, size) soa_sct_to_host((buf), (size))
#define SCPT_STWBRX(v, p) (*(unsigned int*)(p) = __builtin_bswap32((unsigned int)(v)))

#endif
