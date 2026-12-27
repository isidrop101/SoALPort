/* PC-only debug mode (B034 / B001): SOA_MEM_POISON=1 makes reads of memory the game freed earlier fault
 * at once, where they happen, instead of only when the block happens to have been reused.
 * A block freed by the game's allocator (memFreeBlock: memFree / memFreeField / memFreeStatic, the pool sweeps) is not
 * handed back to the OS heap at once: OSFreeToHeap (--wrap, only for memFreeBlock's call) keeps it, and at the NEXT
 * game free it is filled with 0xDB (a non-canonical pointer, a huge count) and parked in a quarantine of at most
 * POISON_HOLD blocks / POISON_BYTES bytes (the arena is the GameCube's 24 MB); the oldest go back to the heap.
 * The one-free delay lets the original code's "free, then read one field" pattern through (fioQueueStep:
 * memFreeStatic(job); *best = job->next) -- harmless on the GameCube, where freed bytes stay intact until reused.
 * B040: a quarantined block is VERIFIED to still be all 0xDB when it leaves the quarantine and once per retrace
 * (soa_mempoison_poll, from soa_pad_tick): a write into freed memory is reported the retrace it happens (block address, size,
 * first changed offset + bytes, when it was freed and from where, the game state), not at the next free of a neighbour.
 * It sees only blocks still in the quarantine (the newest 512 / 2 MB) and only writes that change a byte (a write of 0xDB
 * is invisible); a stale write into a block the heap already took back is the job of SOA_HEAP_CHECK=1 (sdk/heapwalk.c).
 * SOA_MEM_POISON=2 also mprotect(PROT_NONE)s the whole pages inside every quarantined block: a stale read or write of the
 * freed block (game thread, DVD worker, anything) faults AT the access, so a run under gdb (SOA_GDB=1) ends with the
 * writer's backtrace.  The pages are made accessible again when the block leaves the quarantine.  Blocks smaller than two
 * pages are only filled.  The PER-RETRACE scan skips the protected pages (they cannot change).
 * Off by default. */
#include "game/sys/sys_heap.h"
#include "dolphin/os.h"
#include <execinfo.h>
#include <pthread.h>
#include <stdio.h>
#include <sys/mman.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#define POISON_HOLD 512
#define POISON_BYTES 0x200000u

typedef struct {
    OSHeapHandle heap;
    void* cell;    /* what OSFreeToHeap gets: the block header */
    void* payload; /* header + sizeof(MemBlock) */
    u32 size;
    u32 frame;    /* retrace it was freed on */
    int bt_n;     /* return addresses of the free (memFreeBlock's caller chain) */
    void* bt[8];
    u8 reported;  /* a changed byte was already logged for it */
} Held;

void __real_memFreeBlock(MemBlock** list, void* p);
void __real_OSFreeToHeap(OSHeapHandle heap, void* ptr);

static int s_on = -1, s_prot;
static int s_in_free; /* inside memFreeBlock: its OSFreeToHeap is the one to hold */
static u32 s_in_size;
static Held s_pending;
static Held s_ring[POISON_HOLD]; /* FIFO: s_head is the oldest, s_n entries */
static u32 s_head, s_n, s_bytes;
extern u32 soa_pad_frame(void);
extern void soa_dbg_where(char* buf, size_t n);

static pthread_mutex_t s_mx = PTHREAD_MUTEX_INITIALIZER;

static int poison_on(void) {
    if (s_on < 0) {
        const char* v = getenv("SOA_MEM_POISON");
        s_on = v != NULL && *v != '0';
        s_prot = s_on && atoi(v) >= 2;
    }
    return s_on;
}

/* the whole pages inside the payload */
static int page_span(const Held* h, uintptr_t* a, uintptr_t* b) {
    uintptr_t lo = ((uintptr_t)h->payload + 4095) & ~(uintptr_t)4095, hi = ((uintptr_t)h->payload + h->size) & ~(uintptr_t)4095;
    *a = lo, *b = hi;
    return s_prot && hi >= lo + 4096;
}

/* the block is all 0xDB, or log the first changed offset (once per block) */
static void verify(Held* h, const char* when) {
    const u8* p = h->payload;
    u32 i = 0;
    uintptr_t pa, pb;
    int prot = page_span(h, &pa, &pb);
    if (h->reported) return;
    for (;;) { /* skip the protected pages: they fault on any access and cannot have changed */
        if (prot && (uintptr_t)(p + i) >= pa && (uintptr_t)(p + i) < pb) i = (u32)(pb - (uintptr_t)p);
        if (i >= h->size || p[i] != 0xDB) break;
        i++;
    }
    if (i >= h->size) return;
    h->reported = 1;
    u32 changed = 0;
    for (u32 j = i; j < h->size; j++) changed += !((prot && (uintptr_t)(p + j) >= pa && (uintptr_t)(p + j) < pb)) && p[j] != 0xDB;
    char w[200];
    soa_dbg_where(w, sizeof w);
    fprintf(stderr, "soa: MEMPOISON freed block %p (payload %p, size 0x%x, freed on retrace %u) was written to while freed: first changed "
            "offset 0x%x (%u bytes differ), at %p: ", h->cell, h->payload, h->size, h->frame, i, changed, (const void*)(p + i));
    for (u32 j = i; j < i + 16 && j < h->size; j++) fprintf(stderr, "%02x ", p[j]);
    fprintf(stderr, "-- seen %s, %s\n  freed from:\n", when, w);
    fflush(stderr);
    backtrace_symbols_fd(h->bt, h->bt_n, 2);
}

/* once per retrace (soa_pad_tick): every quarantined block must still be 0xDB */
void soa_mempoison_poll(void) {
    if (!poison_on()) return;
    pthread_mutex_lock(&s_mx);
    for (u32 k = 0; k < s_n; k++) verify(&s_ring[(s_head + k) % POISON_HOLD], "by the per-retrace scan");
    pthread_mutex_unlock(&s_mx);
}

void __wrap_memFreeBlock(MemBlock** list, void* p) {
    if (!poison_on() || p == NULL) {
        __real_memFreeBlock(list, p);
        return;
    }
    MemBlock* b = (MemBlock*)p - 1;
    memcpy(&s_in_size, &b->size, sizeof s_in_size); /* MemBlock.size (+0x04): the payload, rounded up to 0x20 */
    s_in_free = 1;
    __real_memFreeBlock(list, p);
    s_in_free = 0;
}

void __wrap_OSFreeToHeap(OSHeapHandle heap, void* ptr) {
    if (!poison_on() || !s_in_free || ptr == NULL || s_in_size == 0 || s_in_size >= 0x1000000) {
        __real_OSFreeToHeap(heap, ptr);
        return;
    }
    Held out[8];
    int nout = 0;
    pthread_mutex_lock(&s_mx);
    if (s_pending.cell != NULL) {
        memset(s_pending.payload, 0xDB, s_pending.size);
        {
            uintptr_t a, b;
            if (page_span(&s_pending, &a, &b)) mprotect((void*)a, b - a, PROT_NONE);
        }
        s_ring[(s_head + s_n) % POISON_HOLD] = s_pending;
        s_n++, s_bytes += s_pending.size;
        while (nout < 8 && s_n > 0 && (s_n == POISON_HOLD || s_bytes > POISON_BYTES)) {
            {
                uintptr_t a, b;
                if (page_span(&s_ring[s_head], &a, &b)) mprotect((void*)a, b - a, PROT_READ | PROT_WRITE);
            }
            verify(&s_ring[s_head], "when it left the quarantine");
            out[nout++] = s_ring[s_head];
            s_bytes -= s_ring[s_head].size;
            s_head = (s_head + 1) % POISON_HOLD, s_n--;
        }
    }
    s_pending.heap = heap, s_pending.cell = ptr, s_pending.size = s_in_size;
    s_pending.payload = (u8*)ptr + sizeof(MemBlock);
    s_pending.frame = soa_pad_frame(), s_pending.reported = 0;
    s_pending.bt_n = backtrace(s_pending.bt, 8);
    pthread_mutex_unlock(&s_mx);
    for (int i = 0; i < nout; i++) __real_OSFreeToHeap(out[i].heap, out[i].cell);
}
