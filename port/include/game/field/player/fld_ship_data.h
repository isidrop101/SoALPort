#ifndef GAME_FIELD_PLAYER_FLD_SHIP_DATA_H
#define GAME_FIELD_PLAYER_FLD_SHIP_DATA_H

/* PC shadow of the header with the same path in the decomp: the tables of the ship on the world map, included by
 * src/game/field/player/fld_ship_main.c only.  The rows come from your main.dol at build time, as in the decomp.
 * FldShipGndKind.fx holds 4-byte pointers (NJPTR), which cannot be filled at compile time: the rows go into a copy with real
 * pointers, and a constructor stores them. */

#include "types.h"
#include "dolphin/vec.h"
#include "hooks/nj_ptr.h"
#include "game/field/player/fld_ship_main.h"

typedef char FldShipGndKind_size_check[(sizeof(FldShipGndKind) == 0x20) ? 1 : -1];

Vec fldShipVel = { 0.0f, 0.0f, 0.0f };      /* wind / push velocity */
Vec fldShipCarryVel = { 0.0f, 0.0f, 0.0f }; /* what the last push-out moved the ship */

/* Copied into fldBodyXformTmp by fldShipInit (0x24 bytes). */
f32 fldShipBodyXform[9] = { 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f };

/* 17 kinds of ground, by gameEventBlock.chapter */
FldShipGndKind fldShipGndTbl[0x11];

static const struct {
    f32 rate;
    s32 flags;
    s16 se, seVol;
    s32 unused0C;
    const char* fx[4];
} fldShipGndRows[0x11] = {
#include "fldShipGndTbl.inc"
};

/* The ship's hit box for hitNewBox (fldShipInit): eight corners */
Vec fldShipHitBox[8] = {
#include "fldShipHitBox.inc"
};

__attribute__((constructor)) static void fldShipGndTblInit(void) {
    int k, i;
    for (k = 0; k < 0x11; k++) {
        fldShipGndTbl[k].rate = fldShipGndRows[k].rate;
        fldShipGndTbl[k].flags = fldShipGndRows[k].flags;
        fldShipGndTbl[k].se = fldShipGndRows[k].se;
        fldShipGndTbl[k].seVol = fldShipGndRows[k].seVol;
        fldShipGndTbl[k].unused0C = fldShipGndRows[k].unused0C;
        for (i = 0; i < 4; i++) fldShipGndTbl[k].fx[i] = NJH(fldShipGndRows[k].fx[i]);
    }
}

#endif
