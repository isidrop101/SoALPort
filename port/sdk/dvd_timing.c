/* Disc timing for the game's asynchronous reads.
 *
 * Aurora completes a DVDReadAsyncPrio as fast as the host can read the image.
 * The game was written against a real drive: the intro script races a
 * delayed `face` command against an object load (scptObjLoad, op 23) and only
 * works when the load takes a few frames.  With instant reads the `face`
 * arrives after its model was freed, and the intro waits forever.
 *
 * port/include/prelude.h renames the game's DVDReadAsyncPrio /
 * DVDGetCommandBlockStatus / DVDCancel to the soa_ versions below.  Each read
 * gets a completion time from a drive model (SOA_DVD_SEEK_US, default 60 ms,
 * plus length / SOA_DVD_RATE, default 3 MB/s, counted from the later of the
 * request and the previous read's completion: one drive, reads in order).
 * Aurora's worker thread does the host read, then waits out the modelled time
 * before it runs the game's callback -- on the worker thread, so
 * the game's spin-waits on callback flags (snd_driver.c at boot) still see
 * progress.  The command block reads BUSY until the callback has run.
 * SOA_DVD_FAST=1 restores instant reads.  Synchronous reads are not delayed.
 * SOA_DVD_LOG=1: log every modelled read as
 *   `soa: dvd-model frame F len L wait W ms done D ms`  (W = how long the drive was still busy with earlier reads,
 *   D = request-to-completion time of this one).
 *
 * Game speed: the modelled time is divided by the game's speed (soa_audio_game_rate: the measured rate, at most
 * the nominal Space multiplier, 1.0 at x1), so a load takes the same number of GAME frames at x8 as at x1 (never fewer:
 * the measured rate, not the nominal one, so a host that lags the clock does not get short loads).
 *
 * Not modelled: seek distance, read-ahead caching, read priorities. */
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

unsigned int soa_pad_frame(void); /* pad_input.c */
double soa_audio_game_rate(void);  /* audio_pc.c: the game's actual speed, >= 1 (1.0 at x1) */

#define SOA_DVD_SLOTS 64

typedef struct SoaDvdPend {
    DVDFileInfo* fi;
    DVDCallback cb;
    unsigned long long deadline;
    atomic_int used;
} SoaDvdPend;

static SoaDvdPend s_pend[SOA_DVD_SLOTS];
BOOL soa_dvd_read_raw(DVDFileInfo* fi, void* addr, s32 len, s32 off, DVDCallback cb, s32 prio); /* dvd_shadow.c */
static int s_mode = -1; /* 0 instant, 1 modelled */
static double s_rate = 3.0e6;
static unsigned long long s_seek_ns = 60000000ull;
static unsigned long long s_drive_free; /* when the modelled drive finishes its queue */

static unsigned long long now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (unsigned long long)ts.tv_sec * 1000000000ull + (unsigned long long)ts.tv_nsec;
}

static void init_mode(void) {
    const char* e;
    if (s_mode >= 0) return;
    s_mode = getenv("SOA_DVD_FAST") == NULL;
    if ((e = getenv("SOA_DVD_RATE")) != NULL && atof(e) > 0) s_rate = atof(e);
    if ((e = getenv("SOA_DVD_SEEK_US")) != NULL) s_seek_ns = (unsigned long long)atoll(e) * 1000ull;
}

static SoaDvdPend* find_fi(const DVDFileInfo* fi) {
    for (int i = 0; i < SOA_DVD_SLOTS; i++) {
        if (atomic_load_explicit(&s_pend[i].used, memory_order_acquire) && s_pend[i].fi == fi) return &s_pend[i];
    }
    return NULL;
}

/* Aurora's worker thread, after the host read: wait out the drive model, then
 * complete to the game. */
static void soa_dvd_tramp(s32 result, DVDFileInfo* fi) {
    SoaDvdPend* p = find_fi(fi);
    DVDCallback cb;
    unsigned long long t;
    if (p == NULL) return;
    cb = p->cb;
    if (result >= 0) {
        while ((t = now_ns()) < p->deadline) {
            unsigned long long d = p->deadline - t;
            struct timespec ts = {(time_t)(d / 1000000000ull), (long)(d % 1000000000ull)};
            nanosleep(&ts, NULL);
        }
    }
    atomic_store_explicit(&p->used, 0, memory_order_release); /* free first: cb may queue the next read */
    if (cb != NULL) {
        /* The game's callback runs "in the DVD interrupt": under the irq lock (audio_pc.c), but
         * only AFTER the drive-model sleep.  Sleeping under the lock would stall the MusyX render
         * thread for 60+ ms per read: audible cuts. */
        BOOL lvl = OSDisableInterrupts();
        cb(result, fi);
        OSRestoreInterrupts(lvl);
    }
}

BOOL soa_DVDReadAsyncPrio(DVDFileInfo* fi, void* addr, s32 length, s32 offset, DVDCallback cb, s32 prio) {
    SoaDvdPend* p = NULL;
    unsigned long long start;
    init_mode();
    if (s_mode == 1) {
        for (int i = 0; i < SOA_DVD_SLOTS; i++) {
            if (!atomic_load_explicit(&s_pend[i].used, memory_order_acquire)) {
                p = &s_pend[i];
                break;
            }
        }
    }
    if (p == NULL) return DVDReadAsyncPrio(fi, addr, length, offset, cb, prio);
    start = now_ns();
    if (s_drive_free > start) start = s_drive_free;
    p->fi = fi;
    p->cb = cb;
    {
        double model = (double)s_seek_ns + (double)(length > 0 ? length : 0) / s_rate * 1e9;
        p->deadline = start + (unsigned long long)(model / soa_audio_game_rate());
    }
    s_drive_free = p->deadline;
    if (getenv("SOA_DVD_LOG") != NULL) {
        unsigned long long t0 = now_ns();
        fprintf(stderr, "soa: dvd-model frame %u len %d wait %.1f ms done %.1f ms\n", soa_pad_frame(), (int)length,
                start > t0 ? (double)(start - t0) / 1e6 : 0.0, (double)(p->deadline - t0) / 1e6);
    }
    atomic_store_explicit(&p->used, 1, memory_order_release);
    /* raw: bypass audio_pc.c's --wrap trampoline, which would take the irq lock around
     * soa_dvd_tramp and so hold it through the sleep; soa_dvd_tramp locks itself. */
    return soa_dvd_read_raw(fi, addr, length, offset, soa_dvd_tramp, prio);
}

s32 soa_DVDGetCommandBlockStatus(const DVDCommandBlock* block) {
    for (int i = 0; i < SOA_DVD_SLOTS; i++) {
        if (atomic_load_explicit(&s_pend[i].used, memory_order_acquire) && &s_pend[i].fi->cb == block) {
            return DVD_STATE_BUSY;
        }
    }
    return DVDGetCommandBlockStatus(block);
}

s32 soa_DVDCancel(volatile DVDCommandBlock* block) {
    /* Aurora cancels or waits for the command; a cancelled read reaches the
     * trampoline with a negative result and completes without the delay. */
    return DVDCancel(block);
}
