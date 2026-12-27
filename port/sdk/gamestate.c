/* Game-state detector; the interface is in gamestate.h.
 *
 * Reads game globals only, once per retrace (soa_state_poll, VIWaitForRetrace), between two game frames.  Nothing here
 * writes game memory or changes timing.
 *
 * Field mode 6 first checks the attract demo (area 299), the GAME OVER scene (area 90) and field state 4 (= the result screens
 * after a battle), then the other load/leave states are TRANSITION.  Priority (first match wins), field state 8 (run):
 *   save screen task > shop task > X menu (menuOpenFlag) > START quick menu / Map screen > ship battle (area >= 500)
 *   > script event (dialogue if a message window is open) > fade > world-map sailing > walking > UNKNOWN.
 * SOA_STATE_LOG: see gamestate.h.  SOA_TITLELOG=1 logs the steps of the title and the attract demo. */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "gamestate.h"

/* ---- game globals (names: config/GEAE8P/symbols.txt); host widths: int/s16/f32 are 4/2/4 bytes, pointers 8 ---- */
typedef struct StArea {
    int id;
    int number;
    signed char letter;
} StArea;
typedef struct StTask { /* a TaskHdr (include/game/sys/sys_task.h), host layout: state byte at +0x19 */
    void* fn;
    struct StTask* next;
    struct StTask *parent, *up;
    int size, w14;
    unsigned char flags, state;
} StTask;

extern int sysModeCur;
extern int titleDemoRan; /* 1 while the title's attract demo runs (a field script in area 299) */
extern unsigned gGameState[]; /* [3] title state, [6] field state */
extern StArea fldAreaCur;
extern unsigned gGameFlags[]; /* [0x21] bit 31: a script event runs */
extern void* fldPlayerEnt;
extern int fldPlayerHold, fldEventLatch, fldPlayerFadeState, fldPauseMode;
extern int fldBattleReturn, fldShipBattleReturn;
extern int menuOpenFlag, wmapActive, saveScreenReq, gMenuScreenId, saveScreenFromMenu;
extern short fldTextStep;
extern unsigned btlMainState;
extern int btlPhase, btlTurnSubState, btlCurSlot;
extern short btlResult;
extern const signed char* btlCtx; /* BtlResult*: kind at +4 (btlDefeatStep: 2 = retreat, otherwise a wipe) */
extern int sbScptInputActive, sbScptInputDone, sbRound, sbTurn;
extern float sbClockStep;
extern unsigned char taskSys[]; /* task list root = a TaskHdr at +16 (host layout) */
void fldQmenuTask(void);
void saveScreenTaskProc(void);
void BountyScreenTick(void);
void menuRootTask(void);
uint32_t soa_pad_frame(void);
uint32_t VIGetRetraceCount(void);

#define MODE_BOOT0 0
#define MODE_BOOT2 2
#define MODE_TITLE 3
#define MODE_FIELD 6
#define MODE_BATTLE 7
#define MODE_ENDING 9

/* task presence, found by one walk of the task list (field mode only) */
enum { T_QMENU = 1, T_SAVE = 2, T_SHOP = 4, T_MENUROOT = 8 };

static unsigned task_mask(void) {
    unsigned m = 0;
    int guard = 0;
    const StTask* root = (const StTask*)(taskSys + 16);
    for (const StTask* n = root->next; n != NULL && guard < 4000; n = n->next, ++guard) {
        if (n->fn == (void*)fldQmenuTask) m |= T_QMENU;
        else if (n->fn == (void*)saveScreenTaskProc) { /* the field's save task idles in state 1 (waiting for a request) all the time */
            if (n->state >= 2 && n->state <= 5) m |= T_SAVE;
        }
        else if (n->fn == (void*)BountyScreenTick) m |= T_SHOP;
        else if (n->fn == (void*)menuRootTask) m |= T_MENUROOT;
    }
    return m;
}

static const char* const k_names[SOA_ST_COUNT] = {
    "UNKNOWN", "BOOT", "ATTRACT", "TITLE", "FILE_LOAD", "FIELD_WALK", "WORLDMAP_SAIL", "EVENT", "EVENT_DIALOGUE",
    "MENU_X", "MENU_START", "SHOP", "SAVE", "TRANSITION", "BATTLE_INTRO", "BATTLE_COMMAND", "BATTLE_TURN",
    "BATTLE_RESULTS", "GAMEOVER", "SHIPBATTLE_INTRO", "SHIPBATTLE_COMMAND", "SHIPBATTLE_TURN", "SHIPBATTLE_EVENT", "SHIPBATTLE_RESULTS", "ENDING",
};

const char* soa_state_name(soa_state_t s) { return (unsigned)s < SOA_ST_COUNT ? k_names[s] : "?"; }

static soa_state_info_t s_i;
static int s_log = -1;

int soa_state_event_running(void) { return sysModeCur != MODE_BATTLE && (int)(gGameFlags[0x21] & 0x80000000u) != 0; }

/* ---- classification ---- */
static soa_state_t classify_title(soa_state_info_t* o) {
    int t = (int)gGameState[3];
    snprintf(o->detail, sizeof o->detail, "title %d", t);
    if (t == 0 || (t >= 2 && t <= 6)) return SOA_ST_BOOT;   /* boot, warning pages (load, font, arq, done, free) */
    if (t == 1) return SOA_ST_BOOT;                         /* titleStateSelect */
    if (t == 7 || t == 8 || t == 9 || t == 10) return SOA_ST_ATTRACT; /* demo movies, scene init, intro */
    if (t == 16 || t == 17) return SOA_ST_FILE_LOAD;        /* load open / wait: the file select */
    return SOA_ST_TITLE;                                    /* 11 press start, 12 menu, 13 exit, 14/15 new game, 18 idle */
}

static soa_state_t classify_battle(soa_state_info_t* o) {
    unsigned m = btlMainState;
    o->bmain = (int)m;
    o->bphase = btlPhase;
    o->bsub = btlTurnSubState;
    snprintf(o->detail, sizeof o->detail, "btl m%u p%d s%d", m, btlPhase, btlTurnSubState);
    if (m == 9) return SOA_ST_GAMEOVER;
    if (m >= 6 && m <= 8) return btlResult == 2 ? SOA_ST_GAMEOVER : SOA_ST_BATTLE_RESULTS; /* fade out + teardown after the end */
    if (m == 5) {
        switch (btlPhase) {
        case 0: return SOA_ST_BATTLE_INTRO;     /* btlBattleInitStep: waits for the fade */
        case 1: return SOA_ST_BATTLE_COMMAND;   /* btlCmdInputStep */
        case 2: case 3: case 4: case 5: case 6: return SOA_ST_BATTLE_TURN; /* plan, actor start, action wait, turn end, round end */
        case 7: case 9: return SOA_ST_BATTLE_RESULTS; /* victory step, reward build */
        case 8: return (btlCtx != NULL && btlCtx[4] == 2) ? SOA_ST_BATTLE_RESULTS : SOA_ST_GAMEOVER; /* defeat step (kind 2 = retreat) */
        default: return SOA_ST_UNKNOWN;
        }
    }
    return SOA_ST_BATTLE_INTRO; /* main 0..4, 10..12: loading, preload, intro */
}

static soa_state_t classify_field(soa_state_info_t* o) {
    int fs = (int)gGameState[6];
    o->fstate = fs;
    if (titleDemoRan != 0 && fldAreaCur.number == 299) { /* the title's attract demos are field scripts of area 299 */
        snprintf(o->detail, sizeof o->detail, "attract demo field %d", fs);
        return SOA_ST_ATTRACT;
    }
    if (fldAreaCur.number == 90) { /* the GAME OVER scene (a090a) after a wipe: load, script, soft reset */
        snprintf(o->detail, sizeof o->detail, "game over scene field %d", fs);
        return SOA_ST_GAMEOVER;
    }
    /* back from a battle: field states 0..3 are the few frames before fldAreaLoadStart picks 4 (rsMain: the exp / gold / level-up screens
     * while the area loads); fldBattleReturn / fldShipBattleReturn (set by main.c / sbModuleLeave) stay 1 until state 7 */
    if (fs <= 4 && (fldBattleReturn == 1 || fldShipBattleReturn == 1)) {
        snprintf(o->detail, sizeof o->detail, "results screens (field %d)", fs);
        return fldShipBattleReturn == 1 ? SOA_ST_SHIPBATTLE_RESULTS : SOA_ST_BATTLE_RESULTS;
    }
    if (fs != 8) {
        const char* why = fs <= 7 ? "load" : fs <= 11 ? "to-battle" : fs <= 14 ? "to-shipbattle" : "leave";
        snprintf(o->detail, sizeof o->detail, "field %d %s", fs, why);
        return SOA_ST_TRANSITION;
    }
    unsigned tm = task_mask();
    int event = (gGameFlags[0x21] & 0x80000000u) != 0;
    if (tm & T_SAVE) {
        snprintf(o->detail, sizeof o->detail, saveScreenFromMenu ? "save (from menu)" : "save");
        return SOA_ST_SAVE;
    }
    if (tm & T_SHOP) {
        snprintf(o->detail, sizeof o->detail, "shop");
        return SOA_ST_SHOP;
    }
    if (menuOpenFlag == 1 || (tm & T_MENUROOT)) {
        snprintf(o->detail, sizeof o->detail, "xmenu screen %d", gMenuScreenId);
        return SOA_ST_MENU_X;
    }
    if (wmapActive != 0) {
        snprintf(o->detail, sizeof o->detail, "map screen");
        return SOA_ST_MENU_START;
    }
    if (tm & T_QMENU) {
        snprintf(o->detail, sizeof o->detail, "qmenu");
        return SOA_ST_MENU_START;
    }
    if (fldAreaCur.number >= 500) { /* ship battle: the SbModule runs inside the field state 8 */
        int input = sbScptInputActive != 0 && sbScptInputDone != 1;
        snprintf(o->detail, sizeof o->detail, "sb round %d turn %d clk %.0f in %d/%d ev %d", sbRound, sbTurn, sbClockStep,
                 sbScptInputActive, sbScptInputDone, event);
        if (input) return SOA_ST_SHIPBATTLE_COMMAND;
        if (sbClockStep != 0.0f) return SOA_ST_SHIPBATTLE_TURN;
        if (sbRound == 0 && sbTurn == 0) return SOA_ST_SHIPBATTLE_INTRO;
        return SOA_ST_SHIPBATTLE_EVENT;
    }
    if (event) {
        int open = fldTextStep >= 2 && fldTextStep < 8;
        snprintf(o->detail, sizeof o->detail, "event text %d", (int)fldTextStep);
        return open ? SOA_ST_EVENT_DIALOGUE : SOA_ST_EVENT;
    }
    if (fldPlayerHold == 1) { /* a script holds the player (set before the event bit rises, released a frame after it falls) */
        snprintf(o->detail, sizeof o->detail, "event tail (player held)");
        return SOA_ST_EVENT;
    }
    if (fldPlayerEnt == NULL) {
        snprintf(o->detail, sizeof o->detail, "no player");
        return SOA_ST_TRANSITION;
    }
    if (fldPlayerFadeState == -1) {
        snprintf(o->detail, sizeof o->detail, "fade");
        return SOA_ST_TRANSITION;
    }
    if (fldEventLatch != 1 && fldPauseMode != 1) {
        snprintf(o->detail, sizeof o->detail, fldAreaCur.number == 99 ? "sail" : "walk");
        return fldAreaCur.number == 99 ? SOA_ST_WORLDMAP_SAIL : SOA_ST_FIELD_WALK;
    }
    snprintf(o->detail, sizeof o->detail, "latch %d pause %d hold %d", fldEventLatch, fldPauseMode, fldPlayerHold);
    return SOA_ST_UNKNOWN;
}

static void raw_dump(char* b, int n, const soa_state_info_t* o) {
    snprintf(b, (size_t)n,
             "mode %d title %u field %u area a%03d%c ev %d | btl m%u p%d s%d res %d | hold %d latch %d fade %d pause %d menu %d wmap %d savereq %d "
             "text %d | sb in %d/%d round %d turn %d clk %.1f",
             o->mode, gGameState[3], gGameState[6], o->area, o->letter ? o->letter : '?', o->event, btlMainState, btlPhase,
             btlTurnSubState, (int)btlResult, fldPlayerHold, fldEventLatch, fldPlayerFadeState, fldPauseMode, menuOpenFlag, wmapActive,
             saveScreenReq, (int)fldTextStep, sbScptInputActive, sbScptInputDone, sbRound, sbTurn, sbClockStep);
}

void soa_state_poll(void) {
    static unsigned long polls;
    static int last_unknown_log = -100000;
    soa_state_info_t* o = &s_i;
    if (s_log < 0) {
        const char* e = getenv("SOA_STATE_LOG");
        s_log = e && *e ? atoi(e) : 1;
    }
    ++polls;
    o->mode = sysModeCur;
    o->fstate = o->tstate = o->bmain = o->bphase = o->bsub = 0;
    o->tstate = (int)gGameState[3];
    o->area = fldAreaCur.number;
    o->letter = fldAreaCur.letter;
    o->event = (gGameFlags[0x21] & 0x80000000u) != 0;
    o->detail[0] = 0;

    { /* SOA_TITLELOG=1 logs every change of (sysMode, title state, area, field state): the attract/intro sequence */
        static int tl = -1;
        static int lm = -1, lt = -1, la = -1, lf = -1;
        if (tl < 0) tl = getenv("SOA_TITLELOG") != NULL;
        if (tl && (sysModeCur != lm || (int)gGameState[3] != lt || fldAreaCur.number != la || (int)gGameState[6] != lf)) {
            lm = sysModeCur; lt = (int)gGameState[3]; la = fldAreaCur.number; lf = (int)gGameState[6];
            fprintf(stderr, "soa: titlelog retrace %u frame %u mode %d title %d area %d%c field %d demoRan %d\n", VIGetRetraceCount(), (unsigned)soa_pad_frame(), lm, lt, la,
                    fldAreaCur.letter ? fldAreaCur.letter : '?', lf, titleDemoRan);
        }
    }

    soa_state_t st;
    switch (sysModeCur) {
    case MODE_BOOT0:
    case MODE_BOOT2: st = SOA_ST_BOOT; snprintf(o->detail, sizeof o->detail, "boot mode %d", sysModeCur); break;
    case MODE_TITLE: st = classify_title(o); break;
    case MODE_FIELD: st = classify_field(o); break;
    case MODE_BATTLE: st = classify_battle(o); break;
    case MODE_ENDING: st = SOA_ST_ENDING; snprintf(o->detail, sizeof o->detail, "ending"); break;
    default: st = SOA_ST_UNKNOWN; snprintf(o->detail, sizeof o->detail, "mode %d", sysModeCur); break;
    }

    if (st != o->state || polls == 1) {
        unsigned lasted = o->age;
        soa_state_t was = o->state;
        if (polls > 1 && lasted >= SOA_STATE_STABLE) o->stable = was;
        o->prev = was;
        o->state = st;
        o->age = 0;
        if (s_log && polls > 1) {
            char area[16] = "";
            if (o->area > 0) snprintf(area, sizeof area, "a%03d%c", o->area, o->letter ? o->letter : '?');
            fprintf(stderr, "soa: state %s -> %s @frame %u (%s)", soa_state_name(was), soa_state_name(st), (unsigned)soa_pad_frame(), area);
            if (lasted < SOA_STATE_STABLE) fprintf(stderr, "  [%s lasted %u retrace%s: flicker]", soa_state_name(was), lasted, lasted == 1 ? "" : "s");
            if (s_log >= 2 || st == SOA_ST_UNKNOWN) {
                char raw[512];
                raw_dump(raw, sizeof raw, o);
                fprintf(stderr, "\n  raw: %s", raw);
            }
            fputc('\n', stderr);
        }
        if (st == SOA_ST_UNKNOWN) last_unknown_log = (int)polls;
    } else {
        ++o->age;
        if (st == SOA_ST_UNKNOWN && s_log && (int)polls - last_unknown_log >= 600) {
            char raw[512];
            raw_dump(raw, sizeof raw, o);
            fprintf(stderr, "soa: state UNKNOWN still @frame %u: %s\n", (unsigned)soa_pad_frame(), raw);
            last_unknown_log = (int)polls;
        }
    }
    if (o->age >= SOA_STATE_STABLE) o->stable = o->state;
}

soa_state_t soa_state_now(void) { return s_i.state; }
soa_state_t soa_state_stable(void) { return s_i.stable; }
const soa_state_info_t* soa_state_info(void) { return &s_i; }

int soa_state_overlay_text(char* buf, int n) {
    char area[16] = "";
    if (s_i.area > 0) snprintf(area, sizeof area, " a%03d%c", s_i.area, s_i.letter ? s_i.letter : '?');
    return snprintf(buf, (size_t)n, "state %s (%s)%s", soa_state_name(s_i.state), s_i.detail, area);
}
