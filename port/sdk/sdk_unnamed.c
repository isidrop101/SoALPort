/* Functions of the GameCube SDK that the game calls and Aurora does not have. */
#include <dolphin/ar.h>
#include <dolphin/dvd.h>
#include <dolphin/gx.h>

/* GXGetFifoBase / GXGetFifoSize (dolphin/gx/GXFifo.c).
 * Aurora keeps no FIFO memory (TODO in its GXFifo.cpp).  The only caller is the
 * GP-hang recovery (gpHangWatchdog), which re-runs GXInit(base, size); a GP hang
 * cannot happen on PC, so the FIFO is empty. */
void* GXGetFifoBase(const GXFifoObj* fifo) { (void)fifo; return NULL; }
u32 GXGetFifoSize(const GXFifoObj* fifo) { (void)fifo; return 0; }

/* TEXGet (dolphin/charPipeline/texPalette.c): &table->entries[idx], 8-byte entries.
 * The table is a TPL read from the disc and bound
 * by memdrvTplBind (src/game/save/w_memdrv_init.c), which keeps the GC layout: the
 * descriptor table slot at +8 is a 32-bit handle (port/include/hooks/nj_ptr.h) and every descriptor
 * is {u32 img; u32 pal} (port/sdk/loader_tpl.c converts the headers). */
#include "../include/hooks/nj_ptr.h" /* the PC shadow (port/include) */
typedef struct SoaTplTable { u32 version; u32 count; NJPTR(u8) entries; } SoaTplTable;
void* TEXGet(SoaTplTable* table, u32 idx) { return NJP(u8, table->entries) + idx * 8; }

/* TEXReleasePalette (dolphin/charPipeline/texPalette.c): release a resource that may
 * sit in the resident cache (DODisplayCache).  memdrvReleaseRes frees the memory-card
 * banner/icon TPLs through it, when the save screen exits and at reset.  The cache flag
 * fileCacheEnabled is never set by the game, so the GC path taken is the heap one: free to
 * the current heap and clear the slot.  The cache half (DSReleaseCacheObj, with DSGetCacheObj /
 * DSAddCacheNode) is not implemented on PC and stops loudly if the flag is ever set. */
#include <dolphin/os.h>
#include <stdio.h>
#include <stdlib.h>
extern u8 fileCacheEnabled[];
void TEXReleasePalette(void** p) {
    if (fileCacheEnabled[0] != 0) {
        fprintf(stderr, "soa: TEXReleasePalette: resident resource cache in use -- not implemented on PC\n");
        abort();
    }
    OSFreeToHeap(__OSCurrHeap, *p);
    *p = NULL;
}
