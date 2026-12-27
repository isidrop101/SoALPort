#ifndef HOOKS_LBL_OFF_H
#define HOOKS_LBL_OFF_H

/* the PC side of the patches (port/patches/): LBL_OFF(base, off) resolves a GC offset past the
 * end of label `base` against the label that owns the address.  soa_lbl_off() (port/sdk/lbloff.c)
 * looks `base` up in the generated group table (port/sdk/lbloff_tbl.inc, from symbols.txt) and
 * returns owner + remainder; a base that is not in the table is a plain add (the offset
 * stays inside the label's own object).  Regenerate the table with
 * `port/tools/labeloff.py --gen-table` after adding LBL_OFF sites (`--gen-table --check`
 * says whether it is stale).  The result keeps the type of `base + 0`. */

extern void* soa_lbl_off(const void* base, unsigned long bytes);

#define LBL_OFF(base, off) ((__typeof__((base) + 0))soa_lbl_off((base), (unsigned long)(off) * sizeof(*(base))))

#endif
