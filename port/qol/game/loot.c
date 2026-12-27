/* PC only (port/qol/game/): the game hooks of the Loot booster.  Settings, formula, modes and counters: port/qol/host/loot.c;
 * the tab and the on-screen note: loot_ui.cpp.  Every hook falls through to the game while the option is off.
 *
 *   --wrap=btlEffCmdIssue      (btl_effect_op.c, every effect command of a battle; the death hook btlUnitCheckKo and
 *                              btlUnitRollDrop are called inside their own file, where --wrap does not reach):
 *                              when the command has killed its enemy (btlCtx->kills went up) the game has rolled as
 *                              usual; its parked drop (btlCtx->drop[slot - 4]) is put back as it was and the option rolls
 *                              the record's four drop slots instead.  In "multiple drops" the hits past the first are
 *                              queued.
 *   --wrap=btlBattleInitStep   empties that queue (the extras of a fled or lost battle are not given, like its drops).
 *   --wrap=btlVictoryStep      sub-state 2 merges the parked drops into the result screen's three lines and adds those
 *                              to the inventory (btl_turn.c): before it the queued extras go into free parked
 *                              entries (8, one per enemy slot); after it whatever did not make the three lines (the
 *                              game drops a 4th different item) is added to the inventory directly, with a note.
 *   --wrap=sbAiSettleTurn      (sb_act_turn.c) on the enemy ship's defeat: the drops with a rate (sbDropCondTable 1..4) are
 *                              rolled again with the boost; always / conditional drops are untouched. */
#include "types.h"
#include "game/battle/btl_unit.h"
#include "game/data/ships.h"
#include "game/shipbattle/action/sb_command.h"
#include "../host/qol.h"
#include <stdio.h>
#include <string.h>

typedef struct LootDrop {
    /* 0x0 */ s16 count;
    /* 0x2 */ s16 id;
} LootDrop;

/* btlCtx (BattleCtx, include/game/battle/btl_combatant.h) */
typedef struct LootGains {
    /* 0x00 */ u8 pad00[0x0C];
    /* 0x0C */ s16 kills;
    /* 0x0E */ LootDrop drop[8];
} LootGains;

typedef struct LootResultItem {
    /* 0x0 */ s16 id;
    /* 0x2 */ s8 count;
    /* 0x3 */ u8 pad3;
} LootResultItem;

/* btlRewardBlock (btl_turn.c) */
typedef struct LootResult {
    /* 0x00 */ u8 pad00[0x0C];
    /* 0x0C */ LootResultItem item[3];
} LootResult;

extern BtlUnit* btlUnit[];
extern LootGains* btlCtx;
extern LootResult btlRewardBlock;
extern s32 btlTurnSubState;

void InventoryAddAuto(s16 item);
const char* soa_em_item_name(int id); /* port/sdk/escmenu_game.c */

void __real_btlEffCmdIssue(s16 id, s16 arg, s16 op);
void __real_btlBattleInitStep(void);
void __real_btlVictoryStep(void);
s32 __real_sbAiSettleTurn(s32 i, s32 side);

#define NEXTRA 32
static LootDrop s_extra[NEXTRA]; /* "multiple drops": the hits past each enemy's first, given at the victory */
static int s_nextra;

static void extra_add(s16 id, s16 count) {
    int k;
    for (k = 0; k < s_nextra; k++)
        if (s_extra[k].id == id) {
            s_extra[k].count += count;
            return;
        }
    if (s_nextra < NEXTRA) {
        s_extra[s_nextra].id = id;
        s_extra[s_nextra].count = count;
        s_nextra++;
    }
}

/* a battle drop slot's rate in %: 0 = never / empty (the codes are those of btlUnitRollDrop) */
static int drop_base(const BtlDropSlot* d) {
    int pct = (u8)d->pct;
    if (d->item < 0 || pct == 0xFF) return 0;
    if (pct <= 100) return pct;
    return pct == 101 ? 100 : pct == 102 ? 10 : pct == 103 ? 20 : 0;
}

static void roll_enemy(s32 slot, BtlEnemyRec* rec) {
    SoaLootCfg cfg;
    char name[0x16];
    int base[4], order[4], hit[4] = {0, 0, 0, 0}, chance[4];
    int n, i, k, got = -1;

    soa_loot_get(&cfg);
    memcpy(name, rec->name, 0x15);
    name[0x15] = 0;
    for (k = 0; k < 4; k++) {
        base[k] = drop_base(&rec->drop[k]);
        chance[k] = soa_loot_chance(rec->drop[k].item, base[k]);
    }
    n = soa_loot_order(name, base, order);
    for (i = 0; i < n; i++) {
        k = order[i];
        if (cfg.mode != 1 && got >= 0) break; /* one drop per enemy: the first hit wins */
        if (soa_loot_roll(chance[k])) {
            hit[k] = 1;
            if (got < 0) got = k;
            else extra_add(rec->drop[k].item, rec->drop[k].count);
        }
    }
    for (k = 0; k < 4; k++)
        if (base[k] > 0 && base[k] < 100) soa_loot_result(rec->drop[k].item, hit[k]);
    if (got >= 0) {
        btlCtx->drop[slot - 4].count = rec->drop[got].count;
        btlCtx->drop[slot - 4].id = rec->drop[got].item;
        if (cfg.mode == 2) soa_loot_rot_dropped(name, got);
    }
    fprintf(stderr, "soa: loot: %.21s dies: rolls", name);
    for (i = 0; i < n; i++)
        fprintf(stderr, " [%d %s %d%%->%.2f%%%s]", rec->drop[order[i]].item, soa_em_item_name(rec->drop[order[i]].item),
                base[order[i]], chance[order[i]] / 100.0, hit[order[i]] ? " HIT" : "");
    fprintf(stderr, " mode %d\n", cfg.mode);
}

void __wrap_btlEffCmdIssue(s16 id, s16 arg, s16 op) {
    BtlUnit* u;
    LootDrop keep;
    int deaths;

    if (!soa_qol_on(SOA_QOL_LOOT) || id < 4 || id >= 12 || (u = btlUnit[id]) == NULL || u->record == NULL ||
        btlCtx == NULL) {
        __real_btlEffCmdIssue(id, arg, op);
        return;
    }
    keep = btlCtx->drop[id - 4];
    deaths = btlCtx->kills;
    __real_btlEffCmdIssue(id, arg, op); /* KO, exp, gold, the game's own roll: only `id` can die of it */
    deaths = btlCtx->kills - deaths;
    if (deaths <= 0) return;
    btlCtx->drop[id - 4] = keep; /* ... which the option's roll replaces */
    while (deaths-- > 0) roll_enemy(id, u->record);
}

void __wrap_btlBattleInitStep(void) {
    s_nextra = 0;
    __real_btlBattleInitStep();
}

static void give_direct(s16 id, int count, char* note, size_t n) {
    int k;
    if (count > 99) count = 99;
    for (k = 0; k < count; k++) InventoryAddAuto(id);
    snprintf(note + strlen(note), n - strlen(note), "%s%s x%d", note[0] ? ", " : "", soa_em_item_name(id), count);
}

static int in_result(s16 id) {
    int k;
    for (k = 0; k < 3; k++)
        if (btlRewardBlock.item[k].id == id) return 1;
    return 0;
}

void __wrap_btlVictoryStep(void) {
    LootDrop all[8 + NEXTRA];
    int nall = 0, k, j, nleft = 0;
    LootDrop left[NEXTRA];
    char note[512];

    if (btlTurnSubState != 2 || btlCtx == NULL || (!soa_qol_on(SOA_QOL_LOOT) && s_nextra == 0)) {
        __real_btlVictoryStep();
        return;
    }
    /* the queued extras into the free parked entries; the rest wait for after the merge */
    for (k = 0; k < s_nextra; k++) {
        for (j = 0; j < 8; j++)
            if (btlCtx->drop[j].id == -1) {
                btlCtx->drop[j] = s_extra[k];
                break;
            }
        if (j == 8) left[nleft++] = s_extra[k];
    }
    s_nextra = 0;
    for (j = 0; j < 8; j++)
        if (btlCtx->drop[j].id != -1) all[nall++] = btlCtx->drop[j];

    __real_btlVictoryStep(); /* the merge into three lines + those added to the inventory */

    note[0] = 0;
    for (k = 0; k < nall; k++) /* a parked drop the three lines had no room for: the game would lose it */
        if (!in_result(all[k].id)) give_direct(all[k].id, all[k].count, note, sizeof note);
    for (k = 0; k < nleft; k++) { /* extras with no free entry: added now, shown on the result screen when it has the item */
        for (j = 0; j < 3; j++)
            if (btlRewardBlock.item[j].id == left[k].id) {
                int c = btlRewardBlock.item[j].count + left[k].count;
                btlRewardBlock.item[j].count = (s8)(c > 127 ? 127 : c);
                break;
            }
        if (j < 3) {
            for (j = 0; j < left[k].count && j < 99; j++) InventoryAddAuto(left[k].id);
        } else {
            give_direct(left[k].id, left[k].count, note, sizeof note);
        }
    }
    if (note[0]) {
        char msg[600];
        snprintf(msg, sizeof msg, "Loot booster, also added: %s", note);
        soa_loot_note(msg);
    }
    soa_loot_save_if_dirty();
}

/* ship drop codes 1..4 have a rate (sbDropCondTable); 0 always and 5..7 conditions stay the game's */
s32 __wrap_sbAiSettleTurn(s32 i, s32 side) {
    s32 r = __real_sbAiSettleTurn(i, side);
    static const int k_base[8] = {0, 1, 10, 20, 50, 0, 0, 0};
    const ShipData* rec;
    int j;

    if (r != 1 || !soa_qol_on(SOA_QOL_LOOT) || sbCmdState == NULL) return r;
    rec = &gShipTable[sbCmdState->row[i].req[1].actor];
    for (j = 0; j < 3; j++) {
        int cond = rec->drop[j].cond, item = rec->drop[j].item, hit, chance;
        if (cond < 0 || cond > 7 || k_base[cond] == 0 || item < 0) continue;
        chance = soa_loot_chance(item, k_base[cond]);
        hit = soa_loot_roll(chance);
        sbCmdState->drop[j].item = hit ? item : -1;
        if (hit) sbCmdState->drop[j].on = 1;
        soa_loot_result(item, hit);
        fprintf(stderr, "soa: loot: ship drop [%d %s %d%%->%.2f%%%s]\n", item, soa_em_item_name(item), k_base[cond],
                chance / 100.0, hit ? " HIT" : "");
    }
    soa_loot_save_if_dirty();
    return r;
}
