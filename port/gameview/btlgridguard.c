/* PC-only (B099): btlGridRestamp writes a fighter's cell without testing that it is on the 9x9 grid (it tests the
 * neighbours of a large one only).  A fighter pushed out of the field writes in front of or behind btlState.grid.  On the
 * GameCube the byte in front falls in `loading` / `recsA`'s neighbours and does no visible harm; here the pointers are 8 bytes,
 * it falls in the upper half of `recsB` / `recsA`: the suspected (not proved) cause of the B099 crash.
 * --wrap=btlGridRestamp (its caller is in the same file: port/cmake/routes.txt): the game's code runs as it is, so a cell that
 * wraps to another row still counts as in the original; everything of btlState but the grid is put back after it. */
#include "types.h"
#include "game/battle/btl_state.h"
#include "game/battle/btl_actor.h"
#include "game/battle/model/btl_chara_draw.h"
#include "game/battle/model/btl_char.h"
#include <stdio.h>
#include <string.h>

void __real_btlGridRestamp(BtlActor* actor);

void __wrap_btlGridRestamp(BtlActor* actor) {
    static int s_logged;
    BtlActorWork* work = actor->work;
    int gx = (s16)((67.5f + work->inst.pos.x) / 15.0f);
    int gz = (s16)((67.5f + work->inst.pos.z) / 15.0f);
    int cell = gx * 9 + gz;
    BtlState keep;
    s8 grid[9][9];

    if (gx >= 0 && gx < 9 && gz >= 0 && gz < 9) {
        __real_btlGridRestamp(actor);
        return;
    }
    if (s_logged++ < 8) {
        fprintf(stderr, "soa: B099 btlGridRestamp: unit %d stands off the grid, cell (%d, %d)\n", work->chr->unit, gx, gz);
    }
    /* a cell and its neighbours that would leave btlState itself: only take the unit off the grid */
    if (cell - 10 < -(int)__builtin_offsetof(BtlState, grid) || cell + 10 >= (int)(sizeof(BtlState) - __builtin_offsetof(BtlState, grid))) {
        btlGridEraseUnit(work->chr->unit);
        return;
    }
    keep = btlState;
    __real_btlGridRestamp(actor);
    memcpy(grid, btlState.grid, sizeof(grid));
    btlState = keep;
    memcpy(btlState.grid, grid, sizeof(grid));
}
