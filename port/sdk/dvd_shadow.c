/* DVDFileInfo shadow objects.
 *
 * The game embeds its DVDFileInfo in records of its own (SndStream, AkFile, resRdFile, ...).  Every Aurora entry point that
 * takes a DVDFileInfo / DVDCommandBlock of the game is reached through here: the game's object is only a KEY, and Aurora
 * works on a shadow of its own type that lives from the first use on.  The two fields the game reads out of its own struct
 * (startAddr 0x48, length 0x4C) are copied back after an open.  Callbacks (Aurora calls them with the shadow) get the
 * game's pointer.  With the pinned Aurora both structs have 88 bytes and the same layout, so the shadows only protect
 * against a change of Aurora's.
 *
 * `--wrap` set in port/CMakeLists.txt; the read entry is soa_dvd_read_raw (used by
 * audio_pc.c's DVDReadAsyncPrio wrap and dvd_timing.c).
 * SOA_DVD_LOG=1 names every path the game looks up; a path that is not on the disc is always logged.
 *
 * Does NOT cover: DVDSeek, DVDPrepareStream and DVDReadPrio (the game does not call them). */
#include <stdio.h>
#include <dolphin/dvd.h>
#include <aurora/dvd.h>
#include <dirent.h>
#include <fcntl.h>
#include <pthread.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define GAME_FI_STARTADDR 0x48 /* offsets in the game's 88-byte DVDFileInfo */
#define GAME_FI_LENGTH 0x4C

typedef struct Ent {
    void* g;
    DVDFileInfo* s;
    DVDCallback cb;
} Ent;

static Ent** s_ent;
static int s_n, s_cap;
static pthread_mutex_t s_lk = PTHREAD_MUTEX_INITIALIZER;

BOOL __real_DVDOpen(const char* name, DVDFileInfo* fi);
BOOL __real_DVDFastOpen(s32 entry, DVDFileInfo* fi);
BOOL __real_DVDClose(DVDFileInfo* fi);
BOOL __real_DVDReadAsyncPrio(DVDFileInfo* fi, void* addr, s32 len, s32 off, DVDCallback cb, s32 prio);
s32 __real_DVDGetCommandBlockStatus(const DVDCommandBlock* b);
s32 __real_DVDCancel(volatile DVDCommandBlock* b);
s32 __real_DVDGetTransferredSize(DVDFileInfo* fi);

/* caller holds s_lk */
static Ent* find_g(const void* g) {
    for (int i = 0; i < s_n; i++)
        if (s_ent[i]->g == g)
            return s_ent[i];
    return NULL;
}

static Ent* get(const void* g) {
    Ent* e;
    pthread_mutex_lock(&s_lk);
    e = find_g(g);
    if (e == NULL) {
        if (s_n == s_cap) {
            s_cap = s_cap ? s_cap * 2 : 128;
            s_ent = realloc(s_ent, s_cap * sizeof(*s_ent));
        }
        e = calloc(1, sizeof(Ent));
        e->g = (void*)g;
        e->s = calloc(1, sizeof(DVDFileInfo));
        s_ent[s_n++] = e;
    }
    pthread_mutex_unlock(&s_lk);
    return e;
}

static void publish(Ent* e) {
    memcpy((char*)e->g + GAME_FI_STARTADDR, &e->s->startAddr, 4);
    memcpy((char*)e->g + GAME_FI_LENGTH, &e->s->length, 4);
}

BOOL __wrap_DVDFastOpen(s32 entry, DVDFileInfo* gfi) {
    Ent* e = get(gfi);
    BOOL r = __real_DVDFastOpen(entry, e->s);
    if (r)
        publish(e);
    return r;
}

/* The game does not check for a path that is missing on the disc and crashes later (akFioOpenASync -> NULL
 * -> fioQueueStep), so name it in the log. */
s32 __real_DVDConvertPathToEntrynum(const char* path);
s32 __wrap_DVDConvertPathToEntrynum(const char* path) {
    s32 r = __real_DVDConvertPathToEntrynum(path);
    static int s_all = -1; /* SOA_DVD_LOG=1 */
    if (s_all < 0)
        s_all = getenv("SOA_DVD_LOG") != NULL;
    if (s_all && r != -1)
        fprintf(stderr, "soa: dvd: path %s\n", path ? path : "(null)");
    if (r == -1)
        fprintf(stderr, "soa: dvd: path not on the disc: \"%s\"\n", path ? path : "(null)");
    return r;
}

BOOL __wrap_DVDOpen(const char* name, DVDFileInfo* gfi) {
    Ent* e = get(gfi);
    BOOL r = __real_DVDOpen(name, e->s);
    if (r)
        publish(e);
    return r;
}

BOOL __wrap_DVDClose(DVDFileInfo* gfi) {
    Ent* e = get(gfi);
    BOOL r = __real_DVDClose(e->s);
    /* keep the entry: the game reuses its record and a stack DVDFileInfo is opened twice */
    return r;
}

s32 __wrap_DVDGetCommandBlockStatus(const DVDCommandBlock* b) {
    return __real_DVDGetCommandBlockStatus((const DVDCommandBlock*)get(b)->s);
}

s32 __wrap_DVDCancel(volatile DVDCommandBlock* b) {
    return __real_DVDCancel((volatile DVDCommandBlock*)get((const void*)b)->s);
}

s32 __wrap_DVDGetTransferredSize(DVDFileInfo* gfi) { return __real_DVDGetTransferredSize(get(gfi)->s); }

static void shim_cb(s32 result, DVDFileInfo* sfi) {
    DVDCallback cb = NULL;
    void* g = NULL;
    pthread_mutex_lock(&s_lk);
    for (int i = 0; i < s_n; i++) {
        if (s_ent[i]->s == sfi) {
            cb = s_ent[i]->cb;
            g = s_ent[i]->g;
            break;
        }
    }
    pthread_mutex_unlock(&s_lk);
    if (cb != NULL)
        cb(result, (DVDFileInfo*)g);
}

/* Aurora read on the game's file, bypassing the audio_pc.c wrap (which locks). */
BOOL soa_dvd_read_raw(DVDFileInfo* gfi, void* addr, s32 len, s32 off, DVDCallback cb, s32 prio) {
    Ent* e = get(gfi);
    e->cb = cb;
    return __real_DVDReadAsyncPrio(e->s, addr, len, off, cb != NULL ? shim_cb : NULL, prio);
}
