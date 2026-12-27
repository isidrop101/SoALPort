#ifndef HOOKS_SAVE_BLOB_H
#define HOOKS_SAVE_BLOB_H

/* the PC side of the patches (port/patches/): swap the save payload's multi-byte fields in place
 * (port/sdk/saveblob.c). */

void soa_saveblob_swap(void* payload);

#define SAVE_BLOB_FROM_BE(d) soa_saveblob_swap(d)
#define SAVE_BLOB_TO_BE(d) soa_saveblob_swap(d)

#endif
