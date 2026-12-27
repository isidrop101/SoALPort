#ifndef HOOKS_TPL_LOAD_H
#define HOOKS_TPL_LOAD_H

/* the PC side of the patches (port/patches/): a TPL's headers to host order, in place, once
 * (port/sdk/loader_tpl.c). */

void soa_tpl_to_host(void* tpl);

#define TPL_LOAD(p) soa_tpl_to_host(p)

#endif
