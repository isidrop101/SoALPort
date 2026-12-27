/* PC-only game view (port/gameview/): compiled INTO soa_game with the game's flags and include path, so it reads the
 * game's structures through the decomp's own headers (include/game/field/object/fld_obj.h) instead of copying offsets into
 * port/sdk (which only sees Aurora's headers).  Read-only; no __real_ / __wrap_ symbols here (gen_stubs.py would stub
 * them): the hooks live in port/sdk/discovery.cpp and call these accessors.
 *
 * Discoveries on the world map: three act functions raise fldHakkenSkyFlags bit 0 (the compass spin) while
 * the ship is inside a discovery's box:
 *   fldAct_fldHakken   (fld_act_worldmap.c)  static, cell-relative position; parm = the record's args: w e[11], h e[12],
 *                                          discovery index e[13] (FxParm.w/h/flag); live while task->state == 1
 *   fldAct_fldHakken2  (fld_act_worldmap.c)  the same box, absolute position; state 1
 *   fldAct_fldManshipD (fld_act_manship.c)  a moving one on a path: k = stops + args[stops] + 3 with
 *                                          stops = e[13] * 3 + 14 (fldAct_fldManshipD state 0); index = w[k], cube
 *                                          half-size r = w[k - 1] (w = the args as u32[], w[0] = n) */
#include "game/field/object/fld_obj.h"

typedef struct SoaDiscSnap {
    float x, y, z; /* the box centre (world) */
    float w, h;    /* half-width (x / z), half-height (y) */
    int idx;       /* discovery index (flag 0xB54 + idx) */
    int kind;      /* 0 fldHakken, 1 fldHakken2, 2 fldManshipD */
} SoaDiscSnap;

int soa_gv_task_state(void* task) { return ((FldTask*)task)->state; }

/* fills *out from a live discovery task; 0 if it has no usable data */
int soa_gv_disc_snap(void* task, int kind, SoaDiscSnap* out) {
    FldTask* t = (FldTask*)task;
    FldEnt* e = t->work;
    FldArgs* a;
    if (e == NULL || e->place == NULL) return 0;
    a = NJP(FldArgs, e->place->args);
    if (a == NULL) return 0;
    out->x = e->x;
    out->y = e->y;
    out->z = e->z;
    out->kind = kind;
    if (kind < 2) {
        if (a->n < 14) return 0;
        out->w = (f32)(u32)a->e[11];
        out->h = (f32)(u32)a->e[12];
        out->idx = a->e[13];
    } else {
        s32 stops, k;
        if (a->n < 14) return 0;
        stops = a->e[13] * 3 + 14;
        if (stops < 0 || stops >= a->n) return 0;
        k = stops + a->e[stops] + 3; /* index into w[] = {n, e[0], ...}: w[k] = e[k - 1] */
        if (k < 2 || k - 1 >= a->n) return 0;
        out->idx = a->e[k - 1];
        out->w = out->h = (f32)(u32)a->e[k - 2];
    }
    return out->idx >= 0 && out->idx < 0x80;
}

/* the player's (ship's) position and heading (BAMS); 0 when there is no player entity */
int soa_gv_player(float* xyz, int* angY) {
    if (fldPlayerEnt == NULL) return 0;
    xyz[0] = fldPlayerEnt->x;
    xyz[1] = fldPlayerEnt->y;
    xyz[2] = fldPlayerEnt->z;
    *angY = fldPlayerEnt->angY;
    return 1;
}
