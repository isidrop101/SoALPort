/* PC only (port/qol/game/): gameplay speed multipliers for walking, sailing the world map and climbing.  Independent of the
 * Space game-speed clock (port/sdk/vi_frame.c): the game still runs one logic frame per 1/30 s and nothing but the player
 * (NPCs, camera, water, music) changes.  100 % = the game unchanged (the default).  Set by the Esc menu (Speed > Gameplay
 * speed, soa_move_set_speeds), or by the environment:
 *   SOA_WALK_SPEED, SOA_SHIP_SPEED, SOA_CLIMB_SPEED   percent
 *   SOA_MOVE_SCHED="frame:walk:ship:climb,..."        the three from that frame on
 *   SOA_MOVE_LOG=1|2                                  every 30th player step / every one
 *
 *   --wrap=fldPlUpdate        (fld_player_main.c) the player's whole step (act table dispatch: walk / jog / run / tilt variants,
 *                             ladder, rope, bars, then the footstep, ground-attribute and event-trigger checks) is run
 *                             N = ceil(factor) times.  Only the last run draws: the earlier ones set the entity's `hidden`
 *                             flag (+0x184), which makes the game's own motion draw (mdlObjDraw / mdlObjDrawCross) advance the
 *                             animation without submitting the model, and `fldPlShadowDraw` is skipped.  Every run is a normal
 *                             game step at the game's own step size, so collision, ground triggers, doors, footsteps and the
 *                             root motion of ladders / ropes / bars are the game's own.  Runs after the first see no button
 *                             edge (`trg`): an A press is one press.  The runs stop at once when the field stops being free
 *                             (event latch, script, fade, pause, the act changed class), and the last run always happens.
 *                             Walking with a fractional factor runs ceil(f) steps, each scaled by f / ceil(f)
 *                             (`fldPlSlopeStep` displacement and the animation step), so x1.25 is smooth, not 1-2-1-2.
 *                             Climbing (acts 5..20) is a whole-step repeat only: its steps are fixed by the motion data and
 *                             by constants in the acts, so a fractional factor alternates floor / ceil runs (an accumulator).
 *                             While a field script event is pending or running, a climb runs one step per frame, and an event
 *                             that a run requests ends the frame's runs (event_busy).
 *   --wrap=fldShipMove        (fld_ship_main.c, reached through the copy in port/gameview/fldshipsteer.c) the ship's own drive
 *                             of the frame (thrust / strafe / reverse, not the carry / wind velocity) times the factor, cut in
 *                             x1-sized sub-steps that each get the caller's collision chain (the wraps of fldGndMove /
 *                             fldGndCanStand / fldShipGndProbe: see the ship section); the steering, acceleration and turn
 *                             rate are the game's.  Only on the world map (area 99) with the ship under control.
 *   --wrap=fldPlShadowDraw    skipped in the hidden runs.
 *   --wrap=fldPlSlopeStep     the scaled displacement of a fractional walk run.
 *   --wrap=fldPlMdlDrawShadow the animation step of a scaled walk run.
 *
 * Every hook falls through to the real function while the three settings are 100 and the game is not in the controllable
 * on-foot / sailing state. */
#include "types.h"
#include "game/field/object/fld_obj.h"
#include "game/script/scpt_vm.h"
#include "../../sdk/gamestate.h"
#include "../host/qol.h"
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define MOVE_MIN 100
#define MOVE_MAX 800

static int s_set_walk = 100, s_set_ship = 100, s_set_climb = 100; /* what the Esc menu / the API set */
static int s_env_walk = -1, s_env_ship = -1, s_env_climb = -1;     /* SOA_*_SPEED: win over the API */
static int s_env_read;
static int s_log = -1;

typedef struct FldPadTrg {
    /* 0x00 */ u8 pad00[0x8];
    /* 0x08 */ u32 trg;
} FldPadTrg;

typedef struct FldAreaNo {
    s32 id0;
    s32 number;
} FldAreaNo;

extern FldPadTrg* padRecPtrs[];
extern u32 gGameFlags[];
extern FldAreaNo fldAreaCur;
extern s32 fldEventLatch;
extern s32 fldPauseMode;
extern s32 fldPlayerFadeState;
extern s32 fldPlayerHold;
extern s32 fldPlUpdateSkip;
extern f32 fldPlRunRate;
extern s32 fldEncountStepCount; /* the encounter roll's moving-frame counter (SOA_MOVE_LOG) */
extern f32 fldPlWalkDist;

uint32_t VIGetRetraceCount(void);
void __real_fldPlUpdate(FldTask* task);
void __real_fldShipMove(void* e);
void __real_fldPlShadowDraw(FldEnt* ent);
f32 __real_fldPlSlopeStep(FldEnt* ent, Vec* tgt);
void __real_fldPlMdlDraw(FldEnt* ent);
void __real_fldPlMdlDrawShadow(FldEnt* ent);

uint32_t soa_pad_frame(void);
static void parse_sched(const char* e);
static int clampi(int v) { return v < MOVE_MIN ? MOVE_MIN : v > MOVE_MAX ? MOVE_MAX : v; }

static int env_pct(const char* name) {
    const char* e = getenv(name);
    return e && *e ? clampi(atoi(e)) : -1;
}

static void read_env(void) {
    if (s_env_read) return;
    s_env_read = 1;
    s_env_walk = env_pct("SOA_WALK_SPEED");
    s_env_ship = env_pct("SOA_SHIP_SPEED");
    s_env_climb = env_pct("SOA_CLIMB_SPEED");
    if (getenv("SOA_MOVE_SCHED")) parse_sched(getenv("SOA_MOVE_SCHED"));
    const char* l = getenv("SOA_MOVE_LOG");
    s_log = l && *l ? atoi(l) : 0;
}

/* SOA_MOVE_SCHED="frame:walk:ship:climb,..." (headless tests): from that pad frame (SOA_PAD_SCRIPT's counter) on, the
 * three percents are those; wins over everything else. */
typedef struct Sched { unsigned frame; int w, s, c; } Sched;
static Sched s_sched[64];
static int s_sched_n;

static void parse_sched(const char* e) {
    while (*e && s_sched_n < 64) {
        Sched t;
        int n = 0;
        if (sscanf(e, "%u:%d:%d:%d%n", &t.frame, &t.w, &t.s, &t.c, &n) != 4) break;
        t.w = clampi(t.w), t.s = clampi(t.s), t.c = clampi(t.c);
        s_sched[s_sched_n++] = t;
        e += n;
        if (*e == ',') e++;
    }
}

static const Sched* sched_now(void) {
    const Sched* r = NULL;
    unsigned f = soa_pad_frame();
    for (int i = 0; i < s_sched_n; i++) if (s_sched[i].frame <= f) r = &s_sched[i];
    return r;
}

static int walk_pct(void) { read_env(); const Sched* t = sched_now(); return t ? t->w : s_env_walk >= 0 ? s_env_walk : s_set_walk; }
static int ship_pct(void) { read_env(); const Sched* t = sched_now(); return t ? t->s : s_env_ship >= 0 ? s_env_ship : s_set_ship; }
static int climb_pct(void) { read_env(); const Sched* t = sched_now(); return t ? t->c : s_env_climb >= 0 ? s_env_climb : s_set_climb; }

/* ---- API (port/sdk/escmenu.cpp) ------------------------------------------------------------------------------ */

/* percent, 100 = unchanged; each is clamped to 100..800.  SOA_WALK_SPEED / SOA_SHIP_SPEED / SOA_CLIMB_SPEED win. */
void soa_move_set_speeds(int walk_pct_, int ship_pct_, int climb_pct_) {
    s_set_walk = clampi(walk_pct_);
    s_set_ship = clampi(ship_pct_);
    s_set_climb = clampi(climb_pct_);
}

/* the percents in force (the settings, or the environment's override); any pointer may be NULL */
void soa_move_get_active(int* walk, int* ship, int* climb) {
    if (walk) *walk = walk_pct();
    if (ship) *ship = ship_pct();
    if (climb) *climb = climb_pct();
}

/* ---- the player's steps ------------------------------------------------------------------------------------- */

enum { CLS_NONE, CLS_WALK, CLS_CLIMB };

/* fldPlActTable index = FldEnt::mot: 0 setup, 1 stand, 2 walk, 3 jog, 4 run, 5..9 ladder (enter, exit,
 * climb, idle, start), 10..14 rope, 15..20 bars, 21 tama ride, 22..25 tilt stand / walk / jog / run */
static int act_class(unsigned st) {
    if (st == 2 || st == 3 || st == 4 || (st >= 22 && st <= 25)) return CLS_WALK;
    if (st >= 5 && st <= 20) return CLS_CLIMB;
    return CLS_NONE;
}

/* the field is free to move the player: no event latch, no script, no fade, no pause, no script hold (fldActIdle() == 0) */
static int field_free(void) {
    if (fldEventLatch == 1 || (gGameFlags[0x21] & 0x80000000u)) return 0;
    if (fldPlayerFadeState == -1 || fldPauseMode == 1 || fldPlayerHold == 1) return 0;
    return 1;
}

/* a field script event is pending or running: scptRunEventNo (scpt_vm.c) refuses a request while gScpt.running is 1 and
 * the caller never asks again, so an event that the player's own overlap raises meanwhile is lost.  The events of a ladder are
 * timed for the game's own climbing speed (B043). */
static int event_busy(void) {
    return gScpt.running == 1;
}

static int controllable(void) {
    return soa_state_now() == SOA_ST_FIELD_WALK && soa_state_stable() == SOA_ST_FIELD_WALK && field_free();
}

static int s_hidden_run;    /* inside a non-final run: no shadow */
static float s_scale = 1.f; /* inside a scaled walk run: the displacement / animation scale (<= 1) */
static float s_climb_acc;   /* the climb accumulator (fractional factors) */

void __wrap_fldPlShadowDraw(FldEnt* ent) {
    if (s_hidden_run) return;
    __real_fldPlShadowDraw(ent);
}

/* the scaled walk run: the real step, then the displacement it made times s.  The speed it returns (the stick x walk rate)
 * is unchanged, so the walk / jog / run thresholds and the animation choice are the game's. */
f32 __wrap_fldPlSlopeStep(FldEnt* ent, Vec* tgt) {
    if (s_scale == 1.f) return __real_fldPlSlopeStep(ent, tgt);
    f32 x0 = ent->x, y0 = ent->y, z0 = ent->z;
    f32 r = __real_fldPlSlopeStep(ent, tgt);
    ent->x = x0 + (ent->x - x0) * s_scale;
    ent->y = y0 + (ent->y - y0) * s_scale;
    ent->z = z0 + (ent->z - z0) * s_scale;
    ent->velX *= s_scale;
    ent->velY *= s_scale;
    ent->velZ *= s_scale;
    return r;
}

/* the animation step (+0x190) of a scaled run: the stride is scaled, so the walk cycle is too */
void __wrap_fldPlMdlDrawShadow(FldEnt* ent) {
    if (s_scale == 1.f) { __real_fldPlMdlDrawShadow(ent); return; }
    f32 st = ent->motSpeed;
    ent->motSpeed = st * s_scale;
    __real_fldPlMdlDrawShadow(ent);
    ent->motSpeed = st;
}

/* SOA_MOVE_LOG=1: every 30th player step, =2: every one (headless measurements) */
static void log_player(FldEnt* ent, const char* what) {
    static unsigned long calls;
    if (s_log <= 0) return;
    ++calls;
    if (s_log == 1 && calls % 30) return;
    fprintf(stderr, "soa: move: %s call %lu frame %u pos %.3f %.3f %.3f ang %d st %u sub %u spd %.3f frm %.3f stable %s enc %d\n", what, calls,
            (unsigned)soa_pad_frame(), ent->x, ent->y, ent->z, (int)ent->angY, (unsigned)ent->mot, (unsigned)ent->motNext, ent->speed,
            ent->motFrame, soa_state_name(soa_state_stable()), (int)fldEncountStepCount);
}

void __wrap_fldPlUpdate(FldTask* task) {
    int wp = walk_pct(), cp = climb_pct();
    FldEnt* ent;
    int cls, n, i;
    float f;
    FldPadTrg* pad;
    u32 trg;

    if (task->work != NULL) log_player(task->work, "pre");
    if ((wp == 100 && cp == 100) || fldPlUpdateSkip == 1 || (ent = task->work) == NULL || ent != fldPlayerEnt ||
        !controllable()) {
        __real_fldPlUpdate(task);
        return;
    }
    cls = act_class(ent->mot);
    /* A mount's first two sub-states (ladder 5, rope 10, bars 15; sub 0 sends the walk-into-place script, sub 1 starts the
     * mount motion and snapshots the position) run once per frame, as in the game: the script only holds the player from the
     * next frame.  A repeated run would do sub 1 before the walk, and the root motion would start from the old spot. */
    if ((ent->mot == 5 || ent->mot == 10 || ent->mot == 15) && ent->motNext <= 1) cls = CLS_NONE;
    if (cls == CLS_NONE || (cls == CLS_WALK && wp == 100) || (cls == CLS_CLIMB && cp == 100)) {
        __real_fldPlUpdate(task);
        return;
    }
    if (cls == CLS_CLIMB && event_busy()) {
        /* an event script is running: climb at the game's own pace until it is over (see event_busy) */
        __real_fldPlUpdate(task);
        return;
    }
    s_scale = 1.f;
    if (cls == CLS_WALK && ent->mot <= 4) {
        /* walk / jog / run: fldPlSlopeStep scales, see above */
        f = wp / 100.f;
        n = (int)(f + 0.9999f);
        s_scale = f / (float)n;
    } else {
        /* climbing, and the tilt walks (their own step code): whole steps only, an accumulator for the fraction */
        f = (cls == CLS_WALK ? wp : cp) / 100.f;
        s_climb_acc += f;
        n = (int)s_climb_acc;
        s_climb_acc -= (float)n;
        if (n < 1) n = 1;
    }
    pad = padRecPtrs[0];
    trg = pad ? pad->trg : 0;
    s32 hidden = ent->hidden;
    for (i = 0; i < n; i++) {
        int last = (i == n - 1);
        if (!last && (!field_free() || act_class(ent->mot) != cls || fldPlUpdateSkip == 1 || (cls == CLS_CLIMB && event_busy()))) {
            i = n - 2; /* the field stopped being free (a door, a script, a new act class): one drawn step and out */
            continue;
        }
        if (pad) pad->trg = i == 0 ? trg : 0;
        if (!last) {
            ent->hidden = 1;
            s_hidden_run = 1;
        } else {
            ent->hidden = hidden;
            s_hidden_run = 0;
        }
        __real_fldPlUpdate(task);
    }
    s_hidden_run = 0;
    s_scale = 1.f;
    if (pad) pad->trg = trg;
}

/* ---- the ship ----------------------------------------------------------------------------------------------- */

typedef struct ShipPos {
    /* 0x00 */ u8 pad00[0x38];
    /* 0x38 */ f32 x;
    /* 0x3C */ f32 y;
    /* 0x40 */ f32 z;
} ShipPos;

/* The ship at x2..x4.  Multiplying the frame's whole translation does not work:
 *   - the carry velocity (fldShipCarryVel: what the last push-out moved the ship, halved each frame) is part of it, so the
 *     push of a wall would come back f times stronger the next frame, and the ship would shake;
 *   - one long step against the wall probes (half-span ~ rate + 4) and the can-stand test (|dy| <= rate / 2) fails far more
 *     often than short ones, and a failed can-stand puts the ship back at the frame start: stuck.
 * So a frame at x f runs n = ceil(f) of the game's own translation steps: fldShipMove runs once with the carry / wind
 * velocities zeroed (its drive: thrust / strafe / reverse), and each sub-step moves drive x f / n + carry + wind, capped
 * at 4 f / n (the game caps at 4), then gets the caller's collision chain (fldShipWallPush, fldGndMove, fldGndPushOut,
 * fldGndCanStand; a sub-step that cannot stand is undone) and the caller's carry update (halved, plus what the
 * collision moved the ship).  The last sub-step's chain and carry update are the caller's own: its fldGndMove gets
 * the last sub-step's start instead of the frame's (s_ship_from), and a can-stand failure goes back to that start
 * (fldShipGndProbe, right after) instead of to the frame start. */
s32 fldShipWallPush(Vec* p, void* ent);
void fldGndPushOut(void* ent);
s32 __real_fldGndMove(void* ent, Vec* to, Vec* from);
s32 __real_fldGndCanStand(void* ent);
s32 __real_fldShipGndProbe(void* e);
extern Vec fldShipCarryVel;
extern Vec fldShipVel;

enum { SUB_NONE, SUB_MOVE, SUB_STAND, SUB_PROBE };
static int s_ship_sub;     /* where the caller's collision chain is in a sub-stepped frame */
static int s_ship_cant;    /* the caller's can-stand failed */
static Vec s_ship_from;    /* the last sub-step's start */

void __wrap_fldShipMove(void* w) {
    ShipPos* e = (ShipPos*)w;
    Vec* pos = (Vec*)&e->x;
    int sp = ship_pct();
    s_ship_sub = SUB_NONE;
    if (s_log > 0) {
        static unsigned long calls;
        if (s_log >= 2 || ++calls % 30 == 0)
            fprintf(stderr, "soa: move: ship frame %u pos %.3f %.3f %.3f speed %.3f stable %s enc %d\n", (unsigned)soa_pad_frame(), e->x, e->y, e->z,
                    ((float*)w)[0x164 / 4], soa_state_name(soa_state_stable()), (int)fldEncountStepCount);
    }
    if (sp == 100 || fldAreaCur.number != 99 || soa_state_stable() != SOA_ST_WORLDMAP_SAIL) {
        __real_fldShipMove(w);
        return;
    }
    /* the drive alone: fldShipMove adds carry + wind and caps the sum at 4; run it with them zeroed */
    Vec cv = fldShipCarryVel, wv = fldShipVel, p0 = *pos, drive;
    fldShipCarryVel.x = fldShipCarryVel.y = fldShipCarryVel.z = 0.f;
    fldShipVel.x = fldShipVel.y = fldShipVel.z = 0.f;
    __real_fldShipMove(w);
    fldShipCarryVel = cv;
    fldShipVel = wv;
    f32 f = sp / 100.f;
    int n = (int)(f + 0.9999f), i;
    f32 k = f / (f32)n; /* each sub-step drives k x the frame's drive (1 at x2, x3, x4) */
    drive.x = (pos->x - p0.x) * k, drive.y = (pos->y - p0.y) * k, drive.z = (pos->z - p0.z) * k;
    *pos = p0;
    /* each sub-step is the game's frame of translation: drive + carry + wind capped at 4 k, the caller's collision
     * chain, and the caller's carry update (halved, plus what the collision moved the ship); the last one's chain and
     * update are the caller's own */
    for (i = 0; i < n; i++) {
        Vec prev = *pos, d, pre;
        d.x = drive.x + fldShipCarryVel.x + fldShipVel.x;
        d.y = drive.y + fldShipCarryVel.y + fldShipVel.y;
        d.z = drive.z + fldShipCarryVel.z + fldShipVel.z;
        f32 m = sqrtf(d.x * d.x + d.y * d.y + d.z * d.z);
        if (m > 4.f * k) d.x *= 4.f * k / m, d.y *= 4.f * k / m, d.z *= 4.f * k / m;
        pos->x += d.x, pos->y += d.y, pos->z += d.z;
        if (i == n - 1) {
            s_ship_from = prev;
            break;
        }
        pre = *pos;
        fldShipWallPush(pos, w);
        __real_fldGndMove(w, pos, &prev);
        fldGndPushOut(w);
        if (__real_fldGndCanStand(w) == 0) {
            *pos = prev; /* the game's revert; the next sub-step tries again from here */
            continue;
        }
        fldShipCarryVel.x *= 0.5f, fldShipCarryVel.y *= 0.5f, fldShipCarryVel.z *= 0.5f;
        if (pre.x != pos->x || pre.y != pos->y || pre.z != pos->z) {
            fldShipCarryVel.x += pos->x - pre.x;
            fldShipCarryVel.y += pos->y - pre.y;
            fldShipCarryVel.z += pos->z - pre.z;
        }
    }
    if (s_log >= 2)
        fprintf(stderr, "soa: move: ship drive %.3f %.3f %.3f x%d carry %.3f %.3f %.3f\n", drive.x, drive.y, drive.z, n,
                fldShipCarryVel.x, fldShipCarryVel.y, fldShipCarryVel.z);
    s_ship_sub = SUB_MOVE;
    s_ship_cant = 0;
}

s32 __wrap_fldGndMove(void* ent, Vec* to, Vec* from) {
    if (s_ship_sub == SUB_MOVE) {
        s_ship_sub = SUB_STAND;
        from = &s_ship_from;
    }
    return __real_fldGndMove(ent, to, from);
}

s32 __wrap_fldGndCanStand(void* ent) {
    s32 r = __real_fldGndCanStand(ent);
    if (s_ship_sub == SUB_STAND) {
        s_ship_sub = SUB_PROBE;
        s_ship_cant = r == 0;
    }
    return r;
}

s32 __wrap_fldShipGndProbe(void* w) {
    if (s_log >= 2 && s_ship_sub != SUB_NONE) fprintf(stderr, "soa: move: ship last sub %s\n", s_ship_cant ? "cannot stand" : "ok");
    if (s_ship_sub == SUB_PROBE && s_ship_cant) *(Vec*)&((ShipPos*)w)->x = s_ship_from;
    s_ship_sub = SUB_NONE;
    return __real_fldShipGndProbe(w);
}
