/* Fast-mode auto text: while Space fast mode is on, a field message
 * window that waits for the A button (the page arrow) advances by itself after SOA_FAST_TEXT_MS
 * of wall time (default 700).  SOA_FAST_TEXT=0 turns it off.
 *
 * fldTextStepWait(ctx) (src/game/field/fld_text.c; reached through gameview/textwin.c) is the window's "waiting for the reader"
 * step, called once per frame from fldTextTask while it waits.  With neither flag 0x10 (timed
 * scroll) nor 0x40 (timed close) it advances on A (padRecPtrs[padActivePort]->trg & 0x100).
 * The wrap below ORs that A edge into trg for the one call and restores it, so nothing else sees
 * the press.  Windows with 0x200 (a choice comes next) are left to the player, and the choice
 * step itself (fldTextStepChoice) is never touched.  Layouts: FldTextCtx.unk00 (u16 at +0) and
 * the pad record's trg (u32 at +8) are the same on GC and PC. */
#include <stdint.h>
#include <stdlib.h>
#include <time.h>

extern int32_t __real_fldTextStepWait(void* ctx);
extern int32_t padActivePort;
extern struct { uint8_t p[8]; uint32_t trg; }* padRecPtrs[];
uint32_t soa_vi_fast(void);

static uint64_t now_ms(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

int32_t __wrap_fldTextStepWait(void* ctx) {
    static int on = -1;
    static uint64_t delay;
    static void* last_ctx;
    static uint64_t since, last_call;
    uint16_t flags = *(uint16_t*)ctx;
    uint64_t t;
    int32_t r;

    if (on < 0) {
        const char* e = getenv("SOA_FAST_TEXT");
        const char* d = getenv("SOA_FAST_TEXT_MS");
        on = !(e != NULL && e[0] == '0');
        delay = d != NULL ? strtoull(d, NULL, 10) : 700;
    }
    if (!on || !soa_vi_fast() || (flags & 0x250)) return __real_fldTextStepWait(ctx);

    t = now_ms();
    if (ctx != last_ctx || t - last_call > 250) since = t; /* a new wait (not the same page) */
    last_ctx = ctx;
    last_call = t;
    if (t - since < delay || padRecPtrs[padActivePort] == NULL) return __real_fldTextStepWait(ctx);

    {
        uint32_t trg = padRecPtrs[padActivePort]->trg;
        padRecPtrs[padActivePort]->trg = trg | 0x100;
        r = __real_fldTextStepWait(ctx);
        padRecPtrs[padActivePort]->trg = trg;
    }
    since = t; /* the next page waits its own delay */
    return r;
}
