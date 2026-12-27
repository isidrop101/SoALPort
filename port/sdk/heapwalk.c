/* PC-only debug aid: SOA_HEAP_CHECK=1 walks every OS heap of the game once per retrace (soa_pad_tick, before the
 * game's next frame) and logs the FIRST frame a cell is broken, instead of the next OSFreeToHeap that trips over it.
 * Off by default (one getenv); SOA_HEAP_CHECK=N checks every Nth retrace (default 1), SOA_HEAP_CHECK_ABORT=1 abort()s at
 * the first finding (gdb then has the live state; the game thread is between two frames).
 *
 * What it checks per heap (the game's own OSAlloc, src/game/sys/sys_os_heap.c; host Cell = prev +0, next +8, size +16,
 * 32-byte header, so a write past the end of a block lands in the NEXT cell's header):
 *   - OSCheckHeap's list rules for the allocated and the free list (in the arena, 32-aligned, size >= 64 and a multiple of 32,
 *     next->prev == cell, prev->next == cell, list head has no prev, free list ascending and never adjacent),
 *   - the tiling: all cells of the heap sorted by address cover [first, first + size) with no gap and no overlap,
 *   - the cell sizes add up to HeapDesc.size.
 * A finding prints the heap, list, cell address, the offending field's ADDRESS (the gdb `watch -l` target), its raw header
 * bytes, the cell before it in address order (an overrun of that block is the usual cause) and the game state.
 * It does NOT prove: that a block's CONTENTS are intact (SOA_MEM_POISON=1 checks freed blocks, mempoison.c), nor who wrote
 * the bad word -- rerun with a hardware watchpoint on the printed address (port/tools/run/heapwatch.gdb). */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamestate.h"

typedef struct HwCell {
    struct HwCell *prev, *next;
    uint32_t size;
} HwCell;
typedef struct HwHeap {
    int32_t size;
    HwCell *free, *allocated;
} HwHeap;

extern HwHeap* HeapArray;
extern int32_t NumHeaps;
extern void* ArenaStart;
extern void* ArenaEnd;
extern uint32_t soa_pad_frame(void);

/* "frame 1234 state EVENT a010a (detail)" -- used by mempoison.c as well */
void soa_dbg_where(char* buf, size_t n) {
    const soa_state_info_t* i = soa_state_info();
    snprintf(buf, n, "frame %u state %s area a%03d%c (%s)", soa_pad_frame(), soa_state_name(i->state), i->area,
             i->letter ? i->letter : '?', i->detail);
}

static int s_on = -1, s_every = 1, s_abort;
static uint32_t s_bad_mask;
static uint32_t s_ok_frame; /* last retrace on which every heap passed */

static int in_arena(const void* p) {
    return (uintptr_t)p >= (uintptr_t)ArenaStart && (uintptr_t)p < (uintptr_t)ArenaEnd;
}

typedef struct {
    HwCell* c;
    char list; /* 'A' / 'F' */
} Ent;

static int ent_cmp(const void* a, const void* b) {
    uintptr_t x = (uintptr_t)((const Ent*)a)->c, y = (uintptr_t)((const Ent*)b)->c;
    return x < y ? -1 : x > y;
}

static void dump_cell(const char* tag, const HwCell* c) {
    const uint8_t* b = (const uint8_t*)c;
    fprintf(stderr, "  %s %p: ", tag, (const void*)c);
    for (int i = 0; i < 48; i++) fprintf(stderr, "%02x%s", b[i], (i & 7) == 7 ? " " : "");
    fprintf(stderr, " (prev %p next %p size 0x%x)\n", (void*)c->prev, (void*)c->next, c->size);
}

/* report: `field` is the address of the word that failed its rule; `nb` the cell before it in address order (or NULL) */
static void finding(int heap, const char* list, int idx, const char* what, HwCell* c, const void* field, HwCell* nb) {
    char w[160];
    soa_dbg_where(w, sizeof w);
    fprintf(stderr, "soa: HEAPCHECK heap %d %s list cell #%d %s: cell %p field address %p, %s (last clean retrace %u)\n", heap,
            list, idx, what, (void*)c, field, w, s_ok_frame);
    if (in_arena(c)) dump_cell("cell", c);
    if (nb != NULL && in_arena(nb)) dump_cell("before", nb);
    fflush(stderr);
    if (s_abort) abort();
}

/* 0 = heap fine; else 1 (a finding was printed) */
static int check_heap(int h) {
    HwHeap* hd = &HeapArray[h];
    static Ent* ents;
    static size_t cap;
    size_t n = 0;
    uint64_t total = 0;
    size_t limit = ((uintptr_t)ArenaEnd - (uintptr_t)ArenaStart) / 64 + 1;

    if (hd->allocated != NULL && !in_arena(hd->allocated)) {
        finding(h, "allocated", 0, "head outside the arena", hd->allocated, &hd->allocated, NULL);
        return 1;
    }
    if (hd->free != NULL && !in_arena(hd->free)) {
        finding(h, "free", 0, "head outside the arena", hd->free, &hd->free, NULL);
        return 1;
    }
    if (hd->allocated != NULL && hd->allocated->prev != NULL) {
        finding(h, "allocated", 0, "head has a prev", hd->allocated, &hd->allocated->prev, NULL);
        return 1;
    }
    if (hd->free != NULL && hd->free->prev != NULL) {
        finding(h, "free", 0, "head has a prev", hd->free, &hd->free->prev, NULL);
        return 1;
    }
    for (int pass = 0; pass < 2; pass++) {
        const char* name = pass ? "free" : "allocated";
        HwCell* prev = NULL;
        int idx = 0;
        for (HwCell* c = pass ? hd->free : hd->allocated; c != NULL; prev = c, c = c->next, idx++) {
            if ((size_t)idx > limit) {
                finding(h, name, idx, "list does not end (cycle?)", c, &c->next, prev);
                return 1;
            }
            if (c->prev != prev) {
                finding(h, name, idx, "prev does not point back", c, &c->prev, prev);
                return 1;
            }
            if (c->size < 64 || (c->size & 31)) {
                finding(h, name, idx, "bad size", c, &c->size, prev);
                return 1;
            }
            if (c->next != NULL && (!in_arena(c->next) || ((uintptr_t)c->next & 31))) {
                finding(h, name, idx, "next outside the arena / unaligned", c, &c->next, prev);
                return 1;
            }
            if (pass && c->next != NULL && (char*)c + c->size >= (char*)c->next) {
                finding(h, name, idx, "free cells not ascending / adjacent", c, &c->next, prev);
                return 1;
            }
            total += c->size;
            if (total > (uint64_t)(uint32_t)hd->size) {
                finding(h, name, idx, "cells add up to more than the heap", c, &c->size, prev);
                return 1;
            }
            if (n == cap) {
                cap = cap ? cap * 2 : 4096;
                ents = realloc(ents, cap * sizeof *ents);
            }
            ents[n].c = c, ents[n].list = pass ? 'F' : 'A', n++;
        }
    }
    if (total != (uint64_t)(uint32_t)hd->size) {
        char w[160];
        soa_dbg_where(w, sizeof w);
        fprintf(stderr, "soa: HEAPCHECK heap %d: cells add up to 0x%llx, heap size 0x%x, %s (last clean retrace %u)\n", h,
                (unsigned long long)total, (unsigned)hd->size, w, s_ok_frame);
        if (s_abort) abort();
        return 1;
    }
    qsort(ents, n, sizeof *ents, ent_cmp);
    for (size_t i = 0; i + 1 < n; i++) {
        HwCell *c = ents[i].c, *nx = ents[i + 1].c;
        if ((char*)c + c->size != (char*)nx) {
            finding(h, ents[i].list == 'A' ? "allocated" : "free", (int)i, (char*)c + c->size > (char*)nx ? "overlaps the next cell" : "gap before the next cell", nx,
                    nx, c);
            return 1;
        }
    }
    return 0;
}

void soa_heapwalk_poll(uint32_t frame) {
    if (s_on < 0) {
        const char* v = getenv("SOA_HEAP_CHECK");
        s_on = v != NULL && *v != '0';
        if (s_on) {
            s_every = atoi(v) > 1 ? atoi(v) : 1;
            s_abort = getenv("SOA_HEAP_CHECK_ABORT") != NULL;
            fprintf(stderr, "soa: HEAPCHECK on (every %d retrace%s)\n", s_every, s_abort ? ", abort at the first finding" : "");
        }
    }
    if (!s_on || HeapArray == NULL || ArenaStart == NULL || frame % (uint32_t)s_every != 0) return;
    int bad = 0;
    {   /* SOA_HEAP_CHECK_INJECT=<retrace>: self-test, breaks the first free cell with a successor */
        static uint32_t inject = ~0u;
        if (inject == ~0u) inject = getenv("SOA_HEAP_CHECK_INJECT") ? (uint32_t)atoi(getenv("SOA_HEAP_CHECK_INJECT")) : 0;
        if (inject != 0 && frame == inject) {
            for (int h = 0; h < NumHeaps && h < 32; h++)
                if (HeapArray[h].size >= 0 && HeapArray[h].free != NULL && HeapArray[h].free->next != NULL) {
                    fprintf(stderr, "soa: HEAPCHECK inject: heap %d free cell %p next := 0xd000000000000\n", h, (void*)HeapArray[h].free);
                    HeapArray[h].free->next = (HwCell*)0xd000000000000ull;
                    break;
                }
        }
    }
    for (int h = 0; h < NumHeaps && h < 32; h++) {
        if (HeapArray[h].size < 0 || (s_bad_mask >> h & 1)) continue;
        if (check_heap(h)) s_bad_mask |= 1u << h, bad = 1;
    }
    if (!bad) s_ok_frame = frame;
}
