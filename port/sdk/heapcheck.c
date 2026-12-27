/* Opt-in canary check for the game's OSAllocFromHeap heap (SOA_HEAPCHECK=1).
 * Not called by default: the calls are in port/tools/heapcheck_hook.patch.  Layout of a host Cell:
 * prev +0, next +8, size +16 (u32), free bytes +20..+31 (used here: userSize, magic).
 * Each allocation is padded by HC_PAD bytes: trailer at ptr+userSize = 8-byte magic + 8 return addrs. */
#include <execinfo.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define HC_PAD 96
#define HC_HMAGIC 0xC0DEF00Du
#define HC_TMAGIC 0xA5A5A5A5A5A5A5A5ull

typedef struct { void* cell; uint32_t us, csz; void* bt[8]; } Rec;
#define HC_N (1u << 20)
static Rec* s_tab;
static Rec* rec_of(void* cell) {
    if (!s_tab) s_tab = calloc(HC_N, sizeof(Rec));
    uint32_t h = (uint32_t)(((uintptr_t)cell >> 5) * 2654435761u) & (HC_N - 1);
    while (s_tab[h].cell && s_tab[h].cell != cell) h = (h + 1) & (HC_N - 1);
    s_tab[h].cell = cell;
    return &s_tab[h];
}
static int s_on = -1;
static int s_dead;
int soa_hc_enabled(void) { if (s_on < 0) s_on = getenv("SOA_HEAPCHECK") != NULL; return s_on; }
unsigned soa_hc_pad(void) { return soa_hc_enabled() ? HC_PAD : 0; }

void soa_hc_on_alloc(void* cell, unsigned userSize) {
    if (!soa_hc_enabled() || !cell) return;
    uint8_t* c = cell;
    Rec* r = rec_of(c);
    r->us = userSize;
    r->csz = *(uint32_t*)(c + 16);
    *(uint32_t*)(c + 24) = HC_HMAGIC;
    *(uint64_t*)(c + 32 + userSize) = HC_TMAGIC;
    memset(r->bt, 0, sizeof r->bt);
    backtrace(r->bt, 8);
}

static void report(const char* what, uint8_t* c) {
    Rec* r = rec_of(c);
    uint32_t us = r->us;
    fprintf(stderr, "HEAPCHECK: %s cell=%p userSize=0x%x cellsize=0x%x hmagic=%08x\n", what, (void*)c, us,
            *(uint32_t*)(c + 16), *(uint32_t*)(c + 24));
    if (*(uint32_t*)(c + 24) == HC_HMAGIC && us < 0x4000000) {
        uint8_t* t = c + 32 + us;
        fprintf(stderr, "  trailer magic=%016llx; bytes:", (unsigned long long)*(uint64_t*)t);
        for (int i = 0; i < 16; i++) fprintf(stderr, " %02x", t[i]);
        fprintf(stderr, "\n  alloc bt:\n");
        backtrace_symbols_fd(r->bt, 8, 2);
    }
    uint8_t* p = c + 32;
    fprintf(stderr, "  first payload words:");
    for (int i = 0; i < 8; i++) fprintf(stderr, " %02x", p[i]);
    fprintf(stderr, "\n");
    fflush(stderr);
}

/* walk the allocated list; the caller passes the list head */
void soa_hc_scan(void* head, const char* where) {
    if (!soa_hc_enabled() || s_dead >= 3) return;
    uint8_t* prev = NULL;
    for (uint8_t* c = head; c; prev = c, c = *(uint8_t**)(c + 8)) {
        if (*(uint32_t*)(c + 24) != HC_HMAGIC) {
            fprintf(stderr, "HEAPCHECK(%s): bad header, prev cell follows\n", where);
            if (prev) report("PREV-CELL (overran into next header?)", prev);
            fprintf(stderr, "bad cell raw: ");
            for (int i = 0; i < 32; i++) fprintf(stderr, "%02x ", c[i]);
            fprintf(stderr, "\n");
            s_dead++;
            return;
        }
        uint32_t us = rec_of(c)->us;
        if (*(uint64_t*)(c + 32 + us) != HC_TMAGIC) {
            fprintf(stderr, "HEAPCHECK(%s): dead trailer, scanning thread:\n", where);
            { void* sb[10]; int n = backtrace(sb, 10); backtrace_symbols_fd(sb, n, 2); }
            report("DEAD-CANARY", c);
            s_dead++;
            return;
        }
    }
}

/* called from OSFreeToHeap before unlinking: verify the canary, then invalidate the header magic */
void soa_hc_on_free(void* ptr) {
    if (!soa_hc_enabled() || !ptr || s_dead >= 3) return;
    uint8_t* c = (uint8_t*)ptr - 32;
    if (*(uint32_t*)(c + 24) != HC_HMAGIC) {
        fprintf(stderr, "HEAPCHECK(free): freeing %p with no live header (double free / foreign)\n", ptr);
        void* sb[10]; int n = backtrace(sb, 10); backtrace_symbols_fd(sb, n, 2);
        s_dead++;
        return;
    }
    Rec* r = rec_of(c);
    if (*(uint64_t*)(c + 32 + r->us) != HC_TMAGIC) {
        fprintf(stderr, "HEAPCHECK(free): dead trailer at free, freeing thread:\n");
        void* sb[10]; int n = backtrace(sb, 10); backtrace_symbols_fd(sb, n, 2);
        report("DEAD-CANARY-AT-FREE", c);
        s_dead++;
    }
    *(uint32_t*)(c + 24) = 0;
}
