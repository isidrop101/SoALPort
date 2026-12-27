/* The game's encounter roll on the port: --wrap=fldEncountRoll.
 * Pass-through unless something asks: the "Battle on B" and "No random encounters" options (port/qol), or a test variable
 * (each explained below, at its code):
 *   SOA_ENC_BUTTON=1, SOA_ENC_EVERY=<n>              a battle on B / after n steps
 *   SOA_BTL_FORCE=<enemies>,<stage>                  a certain battle, on B or by itself (SOA_BTL_FORCE_AUTO=<n>)
 *   SOA_BTL_STORY=<group>,<stage>                    a story battle, with SOA_BTL_PARTY, SOA_BTL_ENEMIES
 *   SOA_BTL_SP=<n>                                   spirit points at the start
 *   SOA_TEST_HEAL=1                                  full HP before each battle of SOA_ENC_EVERY
 *   SOA_ENC_DEBUG=1                                  log the inputs of every world-map pick */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sys/mman.h>
#include <unistd.h>

#include "../qol/host/qol.h"

typedef struct ModPad { /* the game's PadRec (sb_act_input.c SbPad) */
    uint32_t held;
    uint8_t pad4[4];
    uint32_t trg;
} ModPad;
extern ModPad* padRecPtrs[]; /* pad records, port 0 first */
extern unsigned gGameFlags[];  /* [0x21] bit 31: a script event runs */
extern unsigned char gCharaWork[]; /* party live work blocks, stride 0x5C: hp +0x18, maxHp +0x1A (include/game/battle/btl_unit.h) */
extern int fldEncountStepCount;       /* encounter roll: moving-frame counter */
extern unsigned fldEncountForced;     /* a script-posted battle (fldEncountForce) */
extern int fldEncountState;           /* the roll's state (10: a picked party still loading) */
extern float fldEncountDanger;
extern float fldPlWalkDist;     /* encounter roll: "the player moved" gate */
/* encounter roll: final factor, the game's `extern const f32 lbl_80349008`.  Written here
 * through a NON-const alias of the same symbol: with the const declaration LLVM deletes every store to it (a store to a
 * constant global is UB). */
extern float soa_enc_factor __asm__("lbl_80349008");
extern void* fldPlayerEnt; /* host layout: x/y/z at 0x38/0x3C/0x40 */
extern int fldSkyRegion, fldSkyEncountId, fldSkyEncountValid;
extern unsigned short fldGroundAttr;
extern signed char gameEventBlock[];
extern unsigned char* fldEncEctCur;
extern unsigned char* fldEncEnpCur;
/* SOA_ENC_DEBUG=1 prints the inputs of every world-map pick (chapter letter, sky region, table id, ground attr, ship pos/alt, weather) */
static void enc_debug_line(void) {
    if (!getenv("SOA_ENC_DEBUG") || !fldPlayerEnt) return;
    fprintf(stderr, "soa: enc-debug: chapter=%d region=%d id=%d valid=%d attr=%d weather=%d pos=(%.0f,%.0f,%.0f) ect=%p\n", gameEventBlock[6], fldSkyRegion,
            fldSkyEncountId, fldSkyEncountValid, (int)fldGroundAttr, gameEventBlock[0x2B], ((float*)((char*)fldPlayerEnt + 0x38))[0], ((float*)((char*)fldPlayerEnt + 0x38))[1], ((float*)((char*)fldPlayerEnt + 0x38))[2], (void*)fldEncEctCur);
}
int __real_fldEncountRoll(void);
void btlStageResList(short stage);
extern short fldEncParties[]; /* [0] = count */
extern short btlEncounter[]; /* {s16 a; u16 party; s16 group} (fld_encounter.c) */

#define BTN_B 0x200

static void make_writable(void* p, size_t n) {
    long pg = sysconf(_SC_PAGESIZE);
    uintptr_t a = (uintptr_t)p & ~(uintptr_t)(pg - 1);
    uintptr_t e = ((uintptr_t)p + n + pg - 1) & ~(uintptr_t)(pg - 1);
    if (mprotect((void*)a, e - a, PROT_READ | PROT_WRITE) != 0) {
        perror("soa: encounter: mprotect");
        exit(2);
    }
}

/* The roll fldEncountRoll computes `danger *= lbl_80349008`; a B press runs one call of the
 * game's own roll with every gate satisfied.  Checks that are the game's own (events, fades,
 * no-encounter zones, loading) stay in force: they return before the step counter matters. */
extern uint8_t gPartyStatBlock[]; /* +0x2D0 spiritMax, +0x2D2 spirit: the SP a battle starts with */
int __wrap_fldEncountRoll(void) {
    ModPad* pad = padRecPtrs[0];
    /* SOA_BTL_SP=<n> starts every battle triggered by a B press (SOA_BTL_FORCE / SOA_ENC_BUTTON) with n spirit
     * points (max raised to 8). */
    if (pad && (pad->trg & BTN_B) && getenv("SOA_BTL_SP")) {
        int16_t sp = (int16_t)atoi(getenv("SOA_BTL_SP"));
        *(int16_t*)&gPartyStatBlock[0x2D0] = 8;
        *(int16_t*)&gPartyStatBlock[0x2D2] = sp;
    }
    /* SOA_BTL_FORCE=<enemies>,<stage> (decimal; enemies = the .ect slot's party id):
     * a B press starts exactly that battle, the tail of the game's own roll (fld_encounter.c). */
    static int forced = -2, f_party, f_group;
    if (forced == -2) {
        const char* e = getenv("SOA_BTL_FORCE");
        forced = e && sscanf(e, "%d,%d", &f_party, &f_group) == 2;
    }
    /* SOA_BTL_FORCE_AUTO=<n> starts the forced battle by itself after n roll calls in which the player moved
     * (for a run without a window). */
    static int f_auto = -2, f_moved;
    if (f_auto == -2) {
        const char* e = getenv("SOA_BTL_FORCE_AUTO");
        f_auto = e ? atoi(e) : 0;
    }
    int auto_go = f_auto > 0 && fldPlWalkDist != 0.0f && ++f_moved >= f_auto;
    if (forced > 0 && ((pad && (pad->trg & BTN_B)) || auto_go) && !(gGameFlags[0x21] & 0x80000000)) {
        if (fldEncEnpCur == NULL) { /* no table here (sky region 0, a town): btlSetupUnits would read through NULL */
            fprintf(stderr, "soa: SOA_BTL_FORCE: no encounter table at this place\n");
            return 0;
        }
        f_moved = 0;
        btlEncounter[0] = -1;
        btlEncounter[1] = (short)f_party;
        btlEncounter[2] = (short)f_group;
        btlStageResList((short)f_group);
        fldEncParties[0] = 0;
        fldEncountStepCount = 0;
        return 1;
    }
    /* SOA_BTL_STORY=<group>,<stage>: like SOA_BTL_FORCE but a STORY battle -- group = a row of the event party file
     * (battle/epevent.evp, what a script's battle op names), stage = the arena; the party comes from the row.  With SOA_BTL_ENEMIES
     * (loader_btl.c) the row's enemies are replaced and the party row index is -1 (records load from the disc by id).  Same trigger as
     * SOA_BTL_FORCE (B press / SOA_BTL_FORCE_AUTO). */
    static int story = -2, st_group, st_stage;
    if (story == -2) {
        const char* e = getenv("SOA_BTL_STORY");
        story = e && sscanf(e, "%d,%d", &st_group, &st_stage) == 2;
    }
    if (story > 0 && ((pad && (pad->trg & BTN_B)) || auto_go) && !(gGameFlags[0x21] & 0x80000000)) {
        f_moved = 0;
        /* SOA_BTL_PARTY=a,b,c,d (party slot ids, -1 empty): needed when the save's party does not match the row, which has positions
         * for its own members only: a member without one stands outside the grid, and the game writes out of bounds */
        if (getenv("SOA_BTL_PARTY")) {
            int ids[4] = {-1, -1, -1, -1}, n = sscanf(getenv("SOA_BTL_PARTY"), "%d,%d,%d,%d", &ids[0], &ids[1], &ids[2], &ids[3]);
            for (int i = 0; i < 4 && n > 0; i++) ((signed char*)gCharaWork)[0x328 + i] = (signed char)ids[i];
        }
        btlEncounter[0] = (short)st_group;
        btlEncounter[1] = getenv("SOA_BTL_ENEMIES") ? -1 : (short)st_group;
        btlEncounter[2] = (short)st_stage;
        btlStageResList((short)st_stage);
        fldEncParties[0] = 0;
        fldEncountStepCount = 0;
        return 1;
    }
    /* SOA_ENC_EVERY=<n>: after n roll calls in which the player moved (the ship sailing, a walk), arm the
     * game's own roll with a huge step counter, so the party comes from the area's real table (ground / sky altitude).
     * The roll still refuses where the game refuses (events, fades, no-encounter ground).  Every picked encounter is logged. */
    static int every = -2, moved_calls;
    if (every == -2) {
        const char* e = getenv("SOA_ENC_EVERY");
        every = e ? atoi(e) : 0;
    }
    if (every > 0 && !(pad && (pad->trg & BTN_B)) && fldPlWalkDist != 0.0f && ++moved_calls >= every) {
        int keep_n = fldEncountStepCount;
        static int heal = -2;
        if (heal == -2) heal = getenv("SOA_TEST_HEAL") != NULL; /* SOA_TEST_HEAL=1: full HP before each rolled encounter */
        if (heal) {
            unsigned char* cw = gCharaWork;
            for (int i = 0; i < 6; i++) {
                short mx = *(short*)(cw + i * 0x5C + 0x1A);
                if (mx > 0) *(short*)(cw + i * 0x5C + 0x18) = mx;
            }
        }
        fldEncountStepCount = 0x10000;
        int r = __real_fldEncountRoll();
        if (r != 0) {
            moved_calls = 0;
            enc_debug_line();
            fprintf(stderr, "soa: encounter picked: party %u group %d (r=%d)\n", (unsigned)(unsigned short)btlEncounter[1],
                    (int)btlEncounter[2], r);
        } else {
            fldEncountStepCount = keep_n;
        }
        return r;
    }
    /* SOA_ENC_BUTTON=1 = "Battle on B" plus a log line */
    static int env_btn = -1;
    if (env_btn < 0) env_btn = getenv("SOA_ENC_BUTTON") != NULL;
    if (!(env_btn || soa_qol_on(SOA_QOL_ENCBTN)) || !pad || !(pad->trg & BTN_B)) {
        int r;
        if (soa_qol_on(SOA_QOL_NOENC)) {
            /* the "No random encounters" option: the game's own roll with its final factor at 0 (danger 0 never beats the
             * roll); a script-forced battle (fldEncountForced) returns before the factor is read, so story fights still start */
            static int writable;
            volatile float* scale = &soa_enc_factor;
            float keep = *scale;
            if (!writable) {
                make_writable((void*)scale, sizeof *scale);
                writable = 1;
            }
            *scale = 0.0f;
            r = __real_fldEncountRoll();
            *scale = keep;
        } else {
            r = __real_fldEncountRoll();
        }
        if (r != 0) {
            enc_debug_line();
            fprintf(stderr, "soa: encounter picked: party %u group %d (r=%d)\n", (unsigned)(unsigned short)btlEncounter[1],
                    (int)btlEncounter[2], r);
        }
        return r;
    }
    volatile float* scale = &soa_enc_factor;
    float keep_scale = *scale, keep_move = fldPlWalkDist;
    int keep_n = fldEncountStepCount;
    make_writable((void*)scale, sizeof *scale);
    fldEncountStepCount = 0x10000; /* the threshold is far past any roll */
    fldPlWalkDist = 1.0f;    /* "the player moved" */
    *scale = 1.0f;          /* even where the factor is 0 */
    int r = __real_fldEncountRoll();
    *scale = keep_scale;
    if (r == 0) { /* refused: put the counter back so a refused press cannot arm the next step */
        fldEncountStepCount = keep_n;
        fldPlWalkDist = keep_move;
    }
    if (env_btn) fprintf(stderr, "soa: encounter roll -> %d stage %d party %d group %d\n", r, btlEncounter[0], btlEncounter[1], btlEncounter[2]);
    return r;
}
