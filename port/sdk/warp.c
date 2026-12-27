/* F2 "teleport": jump to any area of the game from the field / world map.
 * A PC-only debugging aid.
 *
 *   F2                       open the game's own debug stage-select screen (fldStageSelect,
 *                            src/game/field/fld_state.c): the game leaves the field, re-enters it
 *                            with "no warp pending" (fldWarpReq == 0) and field state 1 then runs the
 *                            screen as state 2.  d-pad (T/G/F/H) = stage +-1 / letter +-1, hold = +-5,
 *                            Q/W (L/R) = stage +-100, Z (B) = reset to 000a, Enter (START) = go.
 *                            The screen shows the area and its name (the port draws it: patch of sys_debug_print.c),
 *                            checks that me%03d%c.sct + a%03d%c.mld exist, and gives a default party if none is set.
 *   SOA_WARP=AREA            warp to AREA (me002a / me002a.sct / 002a / 2a) as soon as the
 *                            field has a player (field state 8), no earlier than frame SOA_WARP_AT
 *                            (default 0, the SOA_PAD_SCRIPT frame counter).  One shot.
 *   SOA_CHAPTER=n            the chapter byte of the world map, set before the warp
 *   SOA_STAGESELECT_AT=f     press "F2" at frame f (the screen then wants pad input).
 *   SOA_SHOP=n, SOA_SHOP_AT=f  open shop n (at frame f)
 *   SOA_WARP_LIST=a,b,c      warp to each area in turn (each as soon as the field runs again and the
 *                            previous one's shot is done).  Replaces SOA_WARP.
 *   SOA_WARP_SHOT=N          N frames after a warp fired print "soa: warpshot <area> <frame>" and sleep
 *                            SOA_HOLD_SEC (the driver, port/tools/warpsweep.py, takes its screenshot meanwhile).
 *                            If the file $SOA_WARP_AGAIN exists after that sleep it is removed and the shot repeats
 *                            N frames later (the driver asks for this while the area is still loading / black).
 *
 * API:
 *   int soa_warp_to(const char* area);   queue a warp; runs at the next safe point.  0 = queued.
 *   int soa_stage_select(void);          queue the stage-select screen.
 * Both execute from VIWaitForRetrace (soa_warp_poll), i.e. between two game frames -- the same point the
 * F1 snapshot uses -- and only when the field is running (mode 6, state 8, fldPlayerEnt set): that is
 * where the game's own scripts call fldWarpTo, so the teardown it triggers (field state 15, fldLeave)
 * is the normal one.  fldWarpTo is the game's function (saves the player spot, sets entry code, state 15,
 * "warp pending"); the stage-select route replays the same leave and then clears the pending flag in the
 * one frame where field state is 1 (fldStateStep case 1), as when the game starts with no warp queued. */
#include <ctype.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include <SDL3/SDL_scancode.h>

typedef struct WarpInfo {
    int prev;
    int stage;
    signed char letter;
} WarpInfo;

extern int gGameState[];       /* per-mode state words: [6] = field state (fldStateStep) */
extern int sysModeCur;       /* top-level mode: 6 = field */
extern int fldWarpReq;       /* "a warp is pending": 0 at state 1 => the stage-select screen */
extern WarpInfo fldAreaCur;
extern char fldWarpName[];
extern void* fldPlayerEnt;
extern char* fldBattlePath;

void fldWarpTo(const char* name);
void sbScptBattleStart(const char* name); /* what the script op SbWarpEnter calls (ship-battle areas 5xx) */
/* the tail of fldStateStep's state 8 that runs right after a script op set sbBattleStartReq (fld_state.c):
 * the script op executes INSIDE the state-8 handler, the warp poll runs after it (sysMainStep's frame wait),
 * so this file replays that tail itself or state 12/14 would run without sbBgmStart (NULL fio handle) */
extern int sbBattleStartReq;
extern int fldEncountKindReq;
void sbBgmStart(void);
void sndStopAll(void);
void screenCaptureCopy(void);
void fldMovReset(void);
int fldMovStepGfx(int);
void BountyOpenShop(void* a, unsigned short idx);
extern int tasLayerSnd; /* the bounty/shop screens' parent handle (scpt_op_main.c scptBountyShopOpen) */
int fioFileExists(const char* path);

#define MODE_FIELD 6
#define FIELD_RUN 8
#define FIELD_LEAVE 15

enum { IDLE, WARP, SEL_LEAVE, SEL_WAIT };

static int s_phase;
static char s_name[32];
static int s_stage;
static int s_sel_pending;
static unsigned s_frame;

/* "me002a.sct" | "me002a" | "002a" | "2a" -> canonical "me002a.sct"; 0 on success */
static int canon_area(const char* in, char* out, size_t outsz, int* stage, char* letter) {
    const char* p = in;
    char* end;
    long n;
    if ((p[0] == 'm' || p[0] == 'M') && (p[1] == 'e' || p[1] == 'E')) p += 2;
    n = strtol(p, &end, 10);
    if (end == p || n < 0 || n > 599 || !isalpha((unsigned char)*end)) return -1;
    *letter = (char)tolower((unsigned char)*end);
    *stage = (int)n;
    snprintf(out, outsz, "me%03d%c.sct", *stage, *letter);
    return 0;
}

static int area_exists(int stage, char letter) {
    char path[128];
    const char* dir = fldBattlePath ? fldBattlePath : "";
    snprintf(path, sizeof path, "%sme%03d%c.sct", dir, stage, letter);
    if (fioFileExists(path) != 1) return 0;
    snprintf(path, sizeof path, "%sa%03d%c.mld", dir, stage, letter);
    return fioFileExists(path) == 1;
}

int soa_warp_to(const char* area) {
    char canon[32], letter;
    int stage;
    if (area == NULL || canon_area(area, canon, sizeof canon, &stage, &letter) != 0) {
        fprintf(stderr, "soa: warp: bad area name '%s' (want me002a / 002a / 2a)\n", area ? area : "(null)");
        return -1;
    }
    if (!area_exists(stage, letter)) {
        fprintf(stderr, "soa: warp: %s: me%03d%c.sct / a%03d%c.mld not on the disc\n", canon, stage, letter, stage,
                letter);
        return -1;
    }
    strcpy(s_name, canon);
    s_stage = stage;
    s_phase = WARP;
    fprintf(stderr, "soa: warp: queued %s\n", canon);
    return 0;
}

int soa_stage_select(void) {
    s_phase = SEL_LEAVE;
    fprintf(stderr, "soa: stage select: queued\n");
    return 0;
}

/* from pump_events: key-down */
void soa_warp_key(int sdl_scancode) {
    if (sdl_scancode == SDL_SCANCODE_F2) s_sel_pending = 1;
}

static int field_running(void) {
    return sysModeCur == MODE_FIELD && gGameState[MODE_FIELD] == FIELD_RUN && fldPlayerEnt != NULL;
}

/* SOA_SHOP=<idx> [SOA_SHOP_AT=<frame>] opens shop <idx> the way the script opcode does
 * (scptBountyShopOpen -> BountyOpenShop) once the field runs. */
static void shop_poll(void) {
    static int init, pend;
    static unsigned at;
    static unsigned short idx;
    if (!init) {
        const char* v = getenv("SOA_SHOP");
        const char* a = getenv("SOA_SHOP_AT");
        init = 1;
        if (v != NULL && v[0] != 0) {
            idx = (unsigned short)strtoul(v, NULL, 10);
            pend = 1;
        }
        at = a ? (unsigned)strtoul(a, NULL, 10) : 0;
    }
    if (pend && s_frame >= at && field_running()) {
        pend = 0;
        fprintf(stderr, "soa: shop: BountyOpenShop(%u) at frame %u\n", (unsigned)idx, s_frame);
        BountyOpenShop((void*)(uintptr_t)(unsigned)tasLayerSnd, idx);
    }
}

/* from VIWaitForRetrace, after the events and the pad tick: the safe point */
void soa_warp_poll(void) {
    static int init;
    static unsigned warp_at, sel_at;
    static int env_pending, sel_env;
    static const char* list_next; /* SOA_WARP_LIST: rest of the list */
    static unsigned shot_n, shot_at;
    static char shot_name[32];
    s_frame++;
    shop_poll();
    if (!init) {
        const char* w = getenv("SOA_WARP");
        const char* a = getenv("SOA_WARP_AT");
        const char* s = getenv("SOA_STAGESELECT_AT");
        init = 1;
        const char* l = getenv("SOA_WARP_LIST");
        const char* n = getenv("SOA_WARP_SHOT");
        if (w != NULL && w[0] != 0) {
            strncpy(s_name, w, sizeof s_name - 1);
            env_pending = 1;
        }
        if (l != NULL && l[0] != 0) list_next = l;
        shot_n = n ? (unsigned)strtoul(n, NULL, 10) : 0;
        warp_at = a ? (unsigned)strtoul(a, NULL, 10) : 0;
        if (s != NULL && s[0] != 0) {
            sel_at = (unsigned)strtoul(s, NULL, 10);
            sel_env = 1;
        }
    }
    if (sel_env && s_frame >= sel_at) {
        sel_env = 0;
        s_sel_pending = 1;
    }
    if (s_sel_pending) {
        s_sel_pending = 0;
        if (s_phase == IDLE && sysModeCur == MODE_FIELD) soa_stage_select();
        else fprintf(stderr, "soa: stage select: ignored (not in the field, or already busy)\n");
    }
    if (shot_at != 0 && s_frame >= shot_at) {
        const char* sec = getenv("SOA_HOLD_SEC");
        shot_at = 0;
        fprintf(stderr, "soa: warpshot %s %u\n", shot_name, s_frame);
        fflush(stderr);
        sleep(sec != NULL ? (unsigned)atoi(sec) : 1);
        {
            const char* again = getenv("SOA_WARP_AGAIN");
            if (again != NULL && access(again, F_OK) == 0) {
                unlink(again);
                shot_at = s_frame + shot_n;
            }
        }
    }
    if (list_next != NULL && !env_pending && s_phase == IDLE && shot_at == 0 && s_frame >= warp_at) {
        size_t k = strcspn(list_next, ",");
        if (k == 0 && *list_next == 0) list_next = NULL;
        else {
            if (k >= sizeof s_name) k = sizeof s_name - 1;
            memcpy(s_name, list_next, k);
            s_name[k] = 0;
            list_next += k;
            if (*list_next == ',') list_next++;
            if (k != 0) env_pending = 1;
        }
    }
    if (env_pending && s_phase == IDLE && s_frame >= warp_at && field_running()) {
        char tmp[32];
        env_pending = 0;
        strcpy(tmp, s_name);
        soa_warp_to(tmp);
    }
    switch (s_phase) {
    case WARP:
        if (field_running()) {
            s_phase = IDLE;
            /* ship-battle areas (500..583) are entered by the script op SbWarpEnter = sbScptBattleStart:
             * it remembers the return area and uses fldWarpToNoRestore.  fldWarpTo would reparse fldAreaCur
             * to the battle area at once, so fldLeave's sbModuleLeave (number >= 500) tears down a battle
             * that was never set up (sbRewardBuild reads the NULL sbCmdState). */
            if (s_stage >= 500) {
                fprintf(stderr, "soa: warp: sbScptBattleStart(%s) at frame %u\n", s_name, s_frame);
                sbScptBattleStart(s_name);
                sbBattleStartReq = 0;
                sbBgmStart();
                sndStopAll();
                screenCaptureCopy();
                fldMovReset();
                gGameState[MODE_FIELD] = 12;
                fldMovStepGfx(fldEncountKindReq);
            } else {
                fprintf(stderr, "soa: warp: fldWarpTo(%s) at frame %u\n", s_name, s_frame);
                { /* SOA_CHAPTER=n forces the world-map chapter byte (gameEventBlock[6]: a099a + n, the encounter band) before the warp */
                    extern signed char gameEventBlock[];
                    const char* ch = getenv("SOA_CHAPTER");
                    if (ch) gameEventBlock[6] = (signed char)atoi(ch);
                }
                fldWarpTo(s_name);
            }
            if (shot_n != 0) {
                shot_at = s_frame + shot_n;
                strcpy(shot_name, s_name);
            }
        }
        break;
    case SEL_LEAVE:
        if (field_running()) {
            /* the screen starts on the current area: fldLeave re-parses fldWarpName into fldAreaCur */
            snprintf(fldWarpName, 0x20, "me%03d%c.sct", fldAreaCur.stage, fldAreaCur.letter);
            gGameState[MODE_FIELD] = FIELD_LEAVE;
            s_phase = SEL_WAIT;
            fprintf(stderr, "soa: stage select: leaving the field at frame %u\n", s_frame);
        }
        break;
    case SEL_WAIT:
        /* fldLeave -> sysModeSet(6) -> state 0 (fldStartUp) -> state 1: cancel "warp pending" now */
        if (sysModeCur == MODE_FIELD && gGameState[MODE_FIELD] == 1 && fldWarpReq == 1) {
            fldWarpReq = 0;
            s_phase = IDLE;
            fprintf(stderr, "soa: stage select: screen up at frame %u\n", s_frame);
        }
        break;
    }
}
