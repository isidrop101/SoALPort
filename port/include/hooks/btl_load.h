#ifndef HOOKS_BTL_LOAD_H
#define HOOKS_BTL_LOAD_H

/* the PC side of the patches (port/patches/): battle tables to host order, in place, once
 * (port/sdk/loader_btl.c). */

void* soa_btl_enemy_to_host(void* rec);
void* soa_btl_enp_to_host(void* enp, int pairs);
void* soa_btl_ect_to_host(void* ect);
void* soa_btl_lmt_to_host(void* lmt);
void soa_btl_std_to_host(void* ents, int n);

#define BTL_LOAD_ENEMY(p) soa_btl_enemy_to_host(p)
#define BTL_LOAD_ENP(p, n) soa_btl_enp_to_host((p), (n))
#define BTL_LOAD_ECT(p) soa_btl_ect_to_host(p)
#define BTL_LOAD_LMT(p) soa_btl_lmt_to_host(p)
#define BTL_LOAD_STDENTS(e, n) soa_btl_std_to_host((e), (n))
void soa_btl_stage_to_host(void* sml, void* sst);
#define BTL_LOAD_STAGE(m, s) soa_btl_stage_to_host((m), (s))
void* soa_btl_recs_to_host(void* buf, int has_hdr);
#define BTL_LOAD_RECS(p, hdr) soa_btl_recs_to_host((p), (hdr))
void* soa_btl_mlk_to_host(void* pack);
#define BTL_LOAD_MLK(p) soa_btl_mlk_to_host(p)
void* soa_btl_pack_to_host(void* p);
#define BTL_LOAD_PACK(p) soa_btl_pack_to_host(p)

void soa_btl_wmap_enc_to_host(void* ect, void* enp);
#define BTL_LOAD_WMAP_ENC(ect, enp) soa_btl_wmap_enc_to_host((ect), (enp))

#endif
