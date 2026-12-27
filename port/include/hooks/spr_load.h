#ifndef HOOKS_SPR_LOAD_H
#define HOOKS_SPR_LOAD_H

/* the PC side of the patches (port/patches/): a sprite bank to host order with host-shaped
 * SprList entries; returns the new blob (port/sdk/loader_spr.c). */
void* soa_spr_bank_to_host(void* blob);

void* soa_spr_bank_to_host_keep(void* blob);

#define SPR_BANK_LOAD(blob) ((u32*)soa_spr_bank_to_host(blob))
#define SPR_BANK_BIND(blob) ((u32*)soa_spr_bank_to_host_keep(blob))

#endif
