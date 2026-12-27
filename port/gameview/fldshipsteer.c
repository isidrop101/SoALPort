/* PC-only: keeps the hooks of the player's ship reachable.
 *
 * The whole ship controller is one file, src/game/field/player/fld_ship_main.c, and GNU ld's --wrap only rewrites calls from
 * other files.  The calls of fldShipMove and fldShipGndProbe in it would not reach the wraps of qol/game/movespeed.c
 * (Gameplay speed > Ship).
 *
 * Two functions are reached from other files, so --wrap works on them:
 *   - fldAct_fldShip, through the field actor table: its wrap runs the states 2 (fldShipStep), 3 (fldShipStepSteer) and
 *     0xFF (retire) through the copies below, and every other state through the game's own function;
 *   - sbGeffVerbSet, with which fldShipInit installs fldShipStepStill as the ship's geff verb 0: its wrap installs the copy.
 * The copies are the game's code line for line.  Their calls of fldShipMove / fldShipGndProbe / fldShipPartsDraw /
 * fldShipPartsFree are undefined references in this file, so the linker sends them to the wraps, or to the game's functions
 * where there is no wrap.
 *
 * wrapcheck: routed fldShipMove fldShipGndProbe */
#include "types.h"
#include "dolphin/vec.h"
#include "game/field/object/fld_obj.h"
#include <stddef.h>

typedef struct SoaShipParts {
    /* 0x00 */ s16 mode;
    /* 0x02 */ u8 pad02[0x6];
    /* 0x08 */ f32 unk08;
    /* 0x0C */ f32 unk0C;
    /* 0x10 */ f32 unk10;
    /* 0x14 */ f32 unk14;
} SoaShipParts;

/* the ship entity as fld_ship_main.c sees it: the same member sequence, so the same host layout; checked against FldEnt below */
typedef struct SoaShipEnt {
    /* 0x000 */ u8 pad000[0x38];
    /* 0x038 */ f32 x;
    /* 0x03C */ f32 y;
    /* 0x040 */ f32 z;
    /* 0x044 */ s32 angX;
    /* 0x048 */ s32 angY;
    /* 0x04C */ s32 angZ;
    /* 0x050 */ u8 pad050[0x10];
    /* 0x060 */ f32 unk060;
    /* 0x064 */ u8 pad064[0x8];
    /* 0x06C */ s32 roll;
    /* 0x070 */ u8 pad070[0x48];
    /* 0x0B8 */ f32 unk0B8;
    /* 0x0BC */ u8 pad0BC[0x4];
    /* 0x0C0 */ s32 unk0C0;
    /* 0x0C4 */ u8 pad0C4[0x20];
    /* 0x0E4 */ void* p0E4;
    /* 0x0E8 */ void* p0E8;
    /* 0x0EC */ void* p0EC;
    /* 0x0F0 */ void* p0F0;
    /* 0x0F4 */ u8 pad0F4[0xC];
    /* 0x100 */ void* p100;
    /* 0x104 */ f32 lastX;
    /* 0x108 */ f32 lastY;
    /* 0x10C */ f32 lastZ;
    /* 0x110 */ u8 pad110[0x54];
    /* 0x164 */ f32 speed;
    /* 0x168 */ u8 pad168[0x4];
    /* 0x16C */ s16 unk16C;
    /* 0x16E */ u8 pad16E[0x8];
    /* 0x176 */ u16 flags;
    /* 0x178 */ u8 pad178[0x34];
    /* 0x1AC */ void* p1AC;
    /* 0x1B0 */ void* p1B0;
    /* 0x1B4 */ void* p1B4;
    /* 0x1B8 */ void* p1B8;
    /* 0x1BC */ void* p1BC;
    /* 0x1C0 */ void* p1C0;
    /* 0x1C4 */ void* unk1C4;
    /* 0x1C8 */ void* p1C8;
    /* 0x1CC */ void* p1CC;
    /* 0x1D0 */ void* p1D0;
    /* 0x1D4 */ u8 pad1D4[0x4];
    /* 0x1D8 */ void* p1D8;
    /* 0x1DC */ u8 pad1DC[0x8];
    /* 0x1E4 */ void* p1E4;
    /* 0x1E8 */ void* p1E8;
    /* 0x1EC */ u8 pad1EC[0x50];
    /* 0x23C */ void* p23C;
    /* 0x240 */ u8 pad240[0x8];
    /* 0x248 */ u32 se;
    /* 0x24C */ u8 pad24C[0x10];
    /* 0x25C */ SoaShipParts* parts;
} SoaShipEnt;

_Static_assert(offsetof(SoaShipEnt, x) == offsetof(FldEnt, x), "ship x");
_Static_assert(offsetof(SoaShipEnt, roll) == offsetof(FldEnt, rotStepY), "ship roll");
_Static_assert(offsetof(SoaShipEnt, unk0B8) == offsetof(FldEnt, ofsY), "ship unk0B8");
_Static_assert(offsetof(SoaShipEnt, unk0C0) == offsetof(FldEnt, ofsAngX), "ship unk0C0");
_Static_assert(offsetof(SoaShipEnt, p0E4) == offsetof(FldEnt, model), "ship p0E4");
_Static_assert(offsetof(SoaShipEnt, lastX) == offsetof(FldEnt, lastX), "ship lastX");
_Static_assert(offsetof(SoaShipEnt, speed) == offsetof(FldEnt, speed), "ship speed");
_Static_assert(offsetof(SoaShipEnt, unk16C) == offsetof(FldEnt, useOfs), "ship unk16C");
_Static_assert(offsetof(SoaShipEnt, flags) == offsetof(FldEnt, drawClass), "ship flags");
_Static_assert(offsetof(SoaShipEnt, unk1C4) == offsetof(FldEnt, touch), "ship unk1C4");
_Static_assert(offsetof(SoaShipEnt, p1E8) == offsetof(FldEnt, leader), "ship p1E8");
_Static_assert(offsetof(SoaShipEnt, p23C) == offsetof(FldEnt, work), "ship p23C");
_Static_assert(offsetof(SoaShipEnt, se) + 4 == offsetof(FldEnt, posX), "ship se");
_Static_assert(offsetof(SoaShipEnt, parts) == offsetof(FldEnt, exit), "ship parts");

/* the parts of other units' data that the ship reads (byte offsets: no pointer precedes the members) */
typedef struct SoaShipSave {
    /* 0x00 */ u8 pad00[0x54];
    /* 0x54 */ f32 x;
    /* 0x58 */ f32 y;
    /* 0x5C */ f32 z;
    /* 0x60 */ s32 angX;
    /* 0x64 */ s32 angY;
    /* 0x68 */ s32 angZ;
} SoaShipSave;

typedef struct SoaShipPad {
    /* 0x00 */ u8 pad00[0x8];
    /* 0x08 */ u32 btn;
} SoaShipPad;

typedef struct SoaShipArea {
    /* 0x00 */ s32 id0;
    /* 0x04 */ s32 number;
} SoaShipArea;

typedef struct SoaShipFlags {
    /* 0x00 */ u8 pad00[0x88];
    /* 0x88 */ u32 flags;
} SoaShipFlags;

extern u8 fldShipSave[];
extern SoaShipPad* padRecPtrs[];
extern s32 padActivePort;
extern SoaShipArea fldAreaCur;
extern u32 gGameFlags[];
extern Vec fldShipVel;
extern Vec fldShipCarryVel;
extern s32 fldShipVelPushed;
extern s32 fldPlayerHold;
extern s32 fldEventLatch;
extern s32 fldCamInputOff;
extern FldTask* fldShipTask;

#define SAVE (*(SoaShipSave*)fldShipSave)
#define FLAGS (*(SoaShipFlags*)gGameFlags)

void fldAltimSetTarget(f32);
void fldCompassSetNeedleTarget(s32);
void fldCompassSetHeadingTarget(s32);
void fldCompassSetHeading(s32, s32);
void fldDialsClose(void);
s32 sbGeffRun(void*);
void sbGeffDestroy(void*);
void fldPlApplyPlaceReq(void*);
s32 fldQmenuHasMap(void);
s32 fldQmenuOpen(s32);
void skyMapReveal(f32*);
s32 fldShipWallPush(f32*, void*);
s32 fldGndMove(void*, f32*, f32*);
void fldGndPushOut(void*);
s32 fldGndCanStand(void*);
void fldPlayerGndStep(void*);
s32 fldAngApproachDiv(s32 a, s32 b, f32 c);
f32 sysSin(s32 ang);
void sndStop(u32);
void fldCamSpawnRequest(void);
void fldActRetire(void*);
void memFree(void*);
/* the game's own (src/game/field/player/fld_ship_main.c); the four hooked ones reach the wraps from here */
void fldShipPartsStep(void*);
void fldShipPartsDraw(void*);
void fldShipPartsFree(void*);
void fldShipMove(void*);
s32 fldShipGndProbe(void*);
s32 fldShipStepStill(void*);
void __real_fldAct_fldShip(FldTask* task);
void __real_sbGeffVerbSet(void* m, s32 verb, void* fn);

/* fldShipStepStill: geff verb 0 (the ship held by a scripted effect) */
static s32 soa_fldShipStepStill(SoaShipEnt* e) {
    s32 save;
    s32 ang;
    SoaShipParts* ps = e->parts;
    f32 t;
    f32 k;

    ps->mode = 0;
    ps->unk14 = 0.0f;
    ps->unk10 = 0.0f;
    ps->unk0C = 0.0f;
    e->roll = fldAngApproachDiv(0, e->roll, 4.0f);
    e->lastX = e->x;
    e->lastY = e->y;
    e->lastZ = e->z;
    e->speed = 0.0f;
    e->unk060 = 0.0f;
    save = e->angY;
    e->angY = save + e->roll;
    e->unk16C = 1;
    fldShipPartsStep(e);
    ang = e->unk0C0;
    e->unk0C0 = 0;
    t = (f32)__fabs(e->speed);
    t = t / ps->unk08;
    k = 1.0f - t;
    k *= 0.3f;
    e->unk0B8 = k * sysSin(ang);
    if (0.0f < e->speed) {
        if (ang & 0x7FFFF) {
            ang = (ang + 0x100) & 0xFFFF;
        }
    } else {
        ang = (ang + 0x100) & 0xFFFF;
    }
    fldShipPartsDraw(e);
    e->unk16C = 0;
    e->unk0C0 = ang;
    e->angY = save;
    return 1;
}

static void soa_fldShipStepBody(SoaShipEnt* e) {
    s32 save;
    s32 ang;
    SoaShipParts* ps;
    f32 t;
    f32 k;

    save = e->angY;
    ps = e->parts;
    e->angY = save + e->roll;
    e->unk16C = 1;
    fldShipPartsStep(e);
    ang = e->unk0C0;
    e->unk0C0 = 0;
    t = (f32)__fabs(e->speed);
    t = t / ps->unk08;
    k = 1.0f - t;
    k *= 0.3f;
    e->unk0B8 = k * sysSin(ang);
    if (0.0f < e->speed) {
        if (ang & 0x7FFFF) {
            ang = (ang + 0x100) & 0xFFFF;
        }
    } else {
        ang = (ang + 0x100) & 0xFFFF;
    }
    fldShipPartsDraw(e);
    e->unk16C = 0;
    e->unk0C0 = ang;
    e->angY = save;
}

/* the player ship under control (world map sailing) */
static void soa_fldShipStepSteer(FldTask* task) {
    s32 busy;
    s32 old;
    u32 btn;
    Vec pp;
    f32 d;
    Vec prev;
    SoaShipEnt* e = (SoaShipEnt*)task->work;

    fldAltimSetTarget(e->y);
    fldCompassSetNeedleTarget(e->roll);
    fldCompassSetHeadingTarget(e->angY);
    fldCamInputOff = 1;
    fldPlayerHold = 1;
    if (sbGeffRun(e) == 0) {
        old = e->angY;
        fldPlApplyPlaceReq(e);
        if (old != e->angY) {
            fldCompassSetHeading(e->angY, e->angY);
        }
        soa_fldShipStepBody(e);
        prev.x = e->x;
        prev.y = e->y;
        prev.z = e->z;
        if (fldEventLatch != 1) {
            btn = padRecPtrs[padActivePort]->btn;
            if (btn & 0x800) {
                if (fldQmenuHasMap() != 0) {
                    busy = fldQmenuOpen(1);
                }
            } else if (btn & 0x1000) {
                busy = fldQmenuOpen(0);
            } else {
                busy = 0;
            }
            if (busy == 0) {
                fldCamInputOff = 0;
                fldPlayerHold = 0;
            }
            skyMapReveal(&e->x);
            fldShipMove(e);
            pp.x = e->x;
            pp.y = e->y;
            pp.z = e->z;
            fldShipWallPush(&e->x, e);
            fldGndMove(e, &e->x, &prev.x);
            fldGndPushOut(e);
            if (fldGndCanStand(e) != 0) {
                fldShipCarryVel.x *= 0.5f;
                fldShipCarryVel.y *= 0.5f;
                fldShipCarryVel.z *= 0.5f;
                if (pp.x != e->x || pp.y != e->y || pp.z != e->z) {
                    fldShipCarryVel.x += e->x - pp.x;
                    fldShipCarryVel.y += e->y - pp.y;
                    fldShipCarryVel.z += e->z - pp.z;
                }
            } else {
                e->x = prev.x;
                e->y = prev.y;
                e->z = prev.z;
            }
            fldShipGndProbe(e);
            if (busy == 0) {
                fldPlayerGndStep(e);
            }
        } else {
            e->unk060 = 0.0f;
            e->speed = 0.0f;
        }
        if (fldAreaCur.number == 0x63) {
            f32 x = e->x;
            f32 z;
            d = x - (-8.4e+03f);
            if (d < 0.0f) {
                e->x = 8.4e+03f + d;
                prev.x = (8.4e+03f + prev.x) - (-8.4e+03f);
            } else {
                d = x - 8.4e+03f;
                if (d > 0.0f) {
                    e->x = (-8.4e+03f) + d;
                    prev.x = ((-8.4e+03f) + prev.x) - 8.4e+03f;
                }
            }
            z = e->z;
            d = z - (-7.2e+03f);
            if (d < 0.0f) {
                e->z = 7.2e+03f + d;
                prev.z = (7.2e+03f + prev.z) - (-7.2e+03f);
            } else {
                d = z - 7.2e+03f;
                if (d > 0.0f) {
                    e->z = (-7.2e+03f) + d;
                    prev.z = ((-7.2e+03f) + prev.z) - 7.2e+03f;
                }
            }
        }
        SAVE.x = e->x;
        SAVE.y = e->y;
        SAVE.z = e->z;
        SAVE.angX = e->angX;
        SAVE.angY = e->angY;
        SAVE.angZ = e->angZ;
        e->lastX = prev.x;
        e->lastY = prev.y;
        e->lastZ = prev.z;
    } else {
        e->lastX = e->x;
        e->lastY = e->y;
        e->lastZ = e->z;
        e->unk060 = 0.0f;
        e->speed = 0.0f;
    }
    if (fldShipVelPushed == 0) {
        fldShipVel.x *= 0.9f;
        fldShipVel.y *= 0.9f;
        fldShipVel.z *= 0.9f;
    }
    fldShipVelPushed = 0;
}

/* the ship before the player has control (state 2: waiting for gGameFlags 0x10000) */
static void soa_fldShipStep(FldTask* task) {
    s32 old;
    SoaShipEnt* e = (SoaShipEnt*)task->work;

    fldAltimSetTarget(e->y);
    fldCompassSetNeedleTarget(e->roll);
    fldCompassSetHeadingTarget(e->angY);
    fldCamInputOff = 1;
    fldPlayerHold = 1;
    if (sbGeffRun(e) == 0) {
        old = e->angY;
        fldPlApplyPlaceReq(e);
        if (old != e->angY) {
            fldCompassSetHeading(e->angY, e->angY);
        }
        soa_fldShipStepBody(e);
        SAVE.x = e->x;
        SAVE.y = e->y;
        SAVE.z = e->z;
        SAVE.angX = e->angX;
        SAVE.angY = e->angY;
        SAVE.angZ = e->angZ;
    }
    e->lastX = e->x;
    e->lastY = e->y;
    e->lastZ = e->z;
    e->unk060 = 0.0f;
    e->speed = 0.0f;
    if (fldShipVelPushed == 0) {
        fldShipVel.x *= 0.9f;
        fldShipVel.y *= 0.9f;
        fldShipVel.z *= 0.9f;
    }
    fldShipVelPushed = 0;
}

/* fldAct_fldShip: states 2, 3 and 0xFF are the game's, through the copies; the rest is the game's function */
void __wrap_fldAct_fldShip(FldTask* task) {
    SoaShipEnt* e;

    if (task->state != 2 && task->state != 3 && task->state != 0xFF) {
        __real_fldAct_fldShip(task);
        return;
    }
    e = (SoaShipEnt*)task->work;
    fldShipTask = task;
    fldPlayerEnt = (FldEnt*)e;
    switch (task->state) {
    case 2:
        if (FLAGS.flags & 0x10000) {
            task->state = 3;
        }
        soa_fldShipStep(task);
        e->flags |= 0x1000;
        break;
    case 3:
        soa_fldShipStepSteer(task);
        break;
    case 0xFF:
        e = (SoaShipEnt*)task->work;
        if (e->se != 0) {
            sndStop(e->se);
            e->se = 0;
        }
        sbGeffDestroy(task->work);
        fldDialsClose();
        fldCamSpawnRequest();
        memFree(e->unk1C4);
        fldShipPartsFree(e);
        fldActRetire(task);
        break;
    }
}

/* fldShipInit installs fldShipStepStill as the ship's geff verb 0: install the copy instead */
void __wrap_sbGeffVerbSet(void* m, s32 verb, void* fn) {
    if (fn == (void*)fldShipStepStill) {
        fn = (void*)soa_fldShipStepStill;
    }
    __real_sbGeffVerbSet(m, verb, fn);
}
