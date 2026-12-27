/* PC-only wraps of battle functions, and test hooks for battles.
 *
 * btlCalcDamage(src, dst, kind, arg) (src/game/battle/action/btl_calc_damage.c): btlEnemyActRanged calls it
 * through btlRunEffectOp with kind 0.  No case matches; the original falls to the default arm and feeds
 * uninitialised dmg/elem to btlResolveDamage, then `power = save` in the caller discards the damage.
 * Clang treats that path as undefined and indexes the jump table with -1.  Nothing in the real function is worth
 * running for such a kind, so its visible side effects are done here without damage: both ready flags and h44.
 * Layouts mirror btl_calc_damage.c (btlSlot 0x20, btlSched 0x10, ready @ +8; the unit's action state, h44 @ 0x44).
 *
 * Environment (each explained at its function):
 *   SOA_BTL_TRACE=1             log the effect commands as they run
 *   SOA_BTL_SKIPCMD=<hex id>,...  leave out some effect commands
 *   SOA_BTL_T1CMD=<hex id>      this command starts the second epoch of the pad script (pad_input.c)
 *   SOA_BTL_EACT=auto|<list>    what the enemies do; with SOA_BTL_EACT_ALL=1, SOA_BTL_EACT_EXIT=1
 *   SOA_ROLL_LOG=1              log the rolls for status effects */
#include <stddef.h>
#include <stdint.h>
#include <string.h>

extern void __real_btlCalcDamage(int32_t src, int16_t dst, int32_t kind, int32_t arg);

extern struct { uint8_t p[8]; uint8_t ready; uint8_t q[0x17]; } btlSlot[];
extern struct { uint8_t p[8]; uint8_t ready; uint8_t q[7]; } btlSched[];
extern struct BtlPcCombatant { void* hdr[4]; int32_t size, w14; uint8_t flags, state, p1A, depth; uint8_t p1C[4]; float f20;
                               struct { uint8_t p[0x44]; int16_t h44; }* action; } * btlCombatant[];

void __wrap_btlCalcDamage(int32_t src, int16_t dst, int32_t kind, int32_t arg) {
    if (kind < 1 || kind > 6) {
        btlSlot[dst].ready = 1;
        btlSched[dst].ready = 1;
        btlCombatant[dst]->action->h44 = (int8_t)arg;
        return;
    }
    __real_btlCalcDamage(src, dst, kind, arg);
}

/* SOA_BTL_TRACE=1 logs every battle effect (kind 3) / FP camera (kind 5) command the dispatchers
 * run, with the game frame (the pad-script counter) and the handler's result: `soa: btlcmd <retrace> 3:<id> -> <ret>`.  Gaps in a
 * special move's timeline (a "nothing happens" stretch) show up as the commands that never run. */
#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>

extern int32_t __real_btlEffCmdDispatch(uint32_t key, void* a, void* b);
extern int32_t __real_btlFpCmdDispatch(uint32_t key, void* a, void* b);
extern uint32_t soa_pad_frame(void);

static int btl_trace_on(void) {
    static int on = -1;
    if (on < 0) on = getenv("SOA_BTL_TRACE") != NULL;
    return on;
}

/* SOA_BTL_SKIPCMD=<hex id>[,<hex id>...] makes those battle effect commands (kind 3) a no-op that reports "done" (1),
 * to bisect which command draws a visual (ids: the btlEffCmdTbl record's id lo, `SOA_BTL_TRACE=1` prints them in hex). */
static int btl_cmd_skipped(uint32_t key) {
    static uint32_t ids[64];
    static int n = -1;
    if (n < 0) {
        const char* s = getenv("SOA_BTL_SKIPCMD");
        n = 0;
        while (s != NULL && *s != '\0' && n < 64) {
            char* e;
            ids[n++] = (uint32_t)strtoul(s, &e, 16);
            if (e == s) break;
            s = (*e == ',') ? e + 1 : e;
        }
    }
    if ((key >> 16) != 3) return 0;
    for (int i = 0; i < n; i++) if (ids[i] == (key & 0xFFFF)) return 1;
    return 0;
}

/* SOA_BTL_T1CMD=<hex id>: the first dispatch of that effect command opens the second pad-script epoch (pad_input.c:
 * SOA_HOLD_AT / SOA_PAD_SCRIPT entries 2000000+dt), to screenshot one move frame by frame. */
extern void soa_pad_mark_t1(void);
static void btl_cmd_t1(uint32_t key) {
    static long id = -2;
    if (id == -2) {
        const char* s = getenv("SOA_BTL_T1CMD");
        id = (s != NULL && *s != '\0') ? strtol(s, NULL, 16) : -1;
    }
    if (id >= 0 && (key >> 16) == 3 && (long)(key & 0xFFFF) == id) soa_pad_mark_t1();
}

int32_t __wrap_btlEffCmdDispatch(uint32_t key, void* a, void* b) {
    if (btl_cmd_skipped(key)) return 1;
    btl_cmd_t1(key);
    int32_t r = __real_btlEffCmdDispatch(key, a, b);
    if (btl_trace_on()) fprintf(stderr, "soa: btlcmd %u %u:%X -> %d\n", soa_pad_frame(), key >> 16, key & 0xFFFF, r);
    return r;
}

int32_t __wrap_btlFpCmdDispatch(uint32_t key, void* a, void* b) {
    int32_t r = __real_btlFpCmdDispatch(key, a, b);
    if (btl_trace_on()) fprintf(stderr, "soa: btlcmd %u %u:%X -> %d\n", soa_pad_frame(), key >> 16, key & 0xFFFF, r);
    return r;
}

/* is the battle command ring waiting for a button?  btlCmdMenuTask (src/game/battle/ui/btl_cmd_menu.c) runs its input
 * arm in state 3; the task node is the TaskHdr of the other views here (4 pointers, size, w14, flags, state).  Used by the
 * SOA_BTL_KEYS pad driver (pad_input.c) so a headless run presses the ring's keys when the ring is up, not at a guessed retrace. */
extern struct BtlPcCmdTask { void* hdr[4]; int32_t size, w14; uint8_t flags, state; } * btlCmdMenuTaskPtr;

int soa_btl_ring_ready(void) {
    return btlCmdMenuTaskPtr != NULL && btlCmdMenuTaskPtr->state == 3;
}

/* SOA_BTL_EACT forces what the enemies do each round, so every special attack can be run (and crashes found) without
 * waiting for the AI dice.  btlAiDecide (src/game/battle/ai/btl_enemy_ai.c) runs the enemy's script at record +0x8A, entries
 * {s16 op, a, b} (op 1 = action a with target mode b); this wrap swaps entry 0 for {1, a, b} for the one call and restores it.
 *   SOA_BTL_EACT=auto        each enemy cycles through the distinct (action, mode) pairs of ITS OWN script, skipping the plain attack/
 *                            guard/etc. ids 0x226..0x228 (SOA_BTL_EACT_ALL=1 keeps them); an enemy with none attacks as scripted
 *   SOA_BTL_EACT=a[:m],a[:m] a list of action ids (decimal or 0x..), mode m (default 2 = any-party), used by every enemy in turn
 * Logs `soa: eact slot=S enemy=E action=0xA mode=M [k/n]` per decision and, once every enemy has issued all of its actions and one
 * more round has passed, `soa: eact done` (SOA_BTL_EACT_EXIT=1 then exits the process with status 0).  Test hook only: nothing
 * runs unless the variable is set, and a confused enemy (flag 0x800) keeps its forced attack. */
extern int32_t __real_btlAiDecide(int32_t actor);
extern struct BtlPcAiUnit { uint8_t p0[0x1C]; uint32_t flags; uint8_t p20[0xF0]; struct { uint8_t p[0x8A]; int16_t script[1]; }* stats; }* btlUnit[12];
extern int16_t btlSlotEnemyId[12];

static int eact_cands(struct BtlPcAiUnit* u, int auto_mode, const int16_t* list, int nlist, int16_t (*out)[2], int max) {
    int n = 0, i, j;
    if (!auto_mode) {
        for (i = 0; i < nlist && n < max; i++) { out[n][0] = list[i * 2]; out[n][1] = list[i * 2 + 1]; n++; }
        return n;
    }
    for (i = 0; i < 64 && n < max; i++) {
        const int16_t* e = u->stats->script + i * 3;
        if (e[0] == 0) continue;
        if (e[0] != 1) break;
        if (!getenv("SOA_BTL_EACT_ALL") && e[1] >= 0x226 && e[1] <= 0x228) continue;
        for (j = 0; j < n && !(out[j][0] == e[1] && out[j][1] == e[2]); j++) {
        }
        if (j == n) { out[n][0] = e[1]; out[n][1] = e[2]; n++; }
    }
    return n;
}

int32_t __wrap_btlAiDecide(int32_t actor) {
    static int cfg = -1, nlist, counter[12], armed, done_logged, total;
    static int16_t list[64 * 2];
    static const char* env;
    if (cfg < 0) {
        const char* s = env = getenv("SOA_BTL_EACT");
        cfg = (s != NULL && *s != '\0');
        if (cfg && strcmp(s, "auto") != 0) {
            while (*s != '\0' && nlist < 64) {
                char* e;
                list[nlist * 2] = (int16_t)strtol(s, &e, 0);
                list[nlist * 2 + 1] = (*e == ':') ? (int16_t)strtol(e + 1, &e, 0) : 2;
                nlist++;
                if (e == s) break;
                s = (*e == ',') ? e + 1 : e;
            }
        }
    }
    if (!cfg || btlUnit[actor] == NULL || (btlUnit[actor]->flags & 0x800) || btlUnit[actor]->stats == NULL) return __real_btlAiDecide(actor);
    {
        struct BtlPcAiUnit* u = btlUnit[actor];
        int16_t c[64][2];
        int auto_mode = strcmp(env, "auto") == 0;
        int n = eact_cands(u, auto_mode, list, nlist, c, 64);
        int16_t save[3];
        int32_t r;
        int s, all = 1, any_alive = 0;
        if (n == 0) return __real_btlAiDecide(actor);
        {
            int k = counter[actor]++;
            memcpy(save, u->stats->script, sizeof save);
            u->stats->script[0] = 1;
            u->stats->script[1] = c[k % n][0];
            u->stats->script[2] = c[k % n][1];
            r = __real_btlAiDecide(actor);
            memcpy(u->stats->script, save, sizeof save);
            fprintf(stderr, "soa: eact slot=%d enemy=%d action=0x%X mode=%d [%d/%d]\n", actor, btlSlotEnemyId[actor], c[k % n][0], c[k % n][1],
                    (k % n) + 1, n);
        }
        for (s = 4; s < 12; s++) {
            int16_t cc[64][2];
            if (btlUnit[s] == NULL || btlUnit[s]->stats == NULL || (btlUnit[s]->flags & (0x800 | 0x6500))) continue; /* 0x6500: btlPlanRound skips these (dead / unable to act) */
            any_alive = 1;
            if (counter[s] < eact_cands(btlUnit[s], auto_mode, list, nlist, cc, 64)) all = 0;
        }
        {
            int first = -1;
            for (s = 4; s < 12 && first < 0; s++)
                if (btlUnit[s] != NULL && btlUnit[s]->stats != NULL && !(btlUnit[s]->flags & (0x800 | 0x6500))) first = s;
            if (armed && actor == first && !done_logged) {
                done_logged = 1;
                fprintf(stderr, "soa: eact done\n");
                if (getenv("SOA_BTL_EACT_EXIT")) { fflush(stderr); _exit(0); } /* exit() crashes in Aurora */
            }
            if (any_alive && all) armed = 1;
            if (++total >= 80 && armed == 0) { armed = 1; fprintf(stderr, "soa: eact gives up waiting for the rest (80 decisions)\n"); } /* an enemy that never acts again */
        }
        return r;
    }
}

/* With SOA_BTL_ENEMIES (a story row whose enemies were replaced, encounter.c / loader_btl.c) an enemy id that the event party
 * file does not embed (a summon: btlQueueCallAllies -> BattleGetEnemyRecord) finds no record in a story-mode battle, and the
 * caller writes through NULL.  A random battle looks the id up on the disc (encounter group -1, party row -1); so does this. */
extern void* __real_BattleGetEnemyRecord(uint8_t id);
extern int16_t btlEncounter[];
void* __wrap_BattleGetEnemyRecord(uint8_t id) {
    void* r = __real_BattleGetEnemyRecord(id);
    if (r == NULL && getenv("SOA_BTL_STORY") != NULL) {
        int16_t a = btlEncounter[0], b = btlEncounter[1];
        btlEncounter[0] = -1;
        btlEncounter[1] = -1;
        r = __real_BattleGetEnemyRecord(id);
        btlEncounter[0] = a;
        btlEncounter[1] = b;
    }
    return r;
}

/* SOA_ROLL_LOG=1 logs every status roll (btlStatusRoll, btl_damage.c: lands when res / 10 * atk * d100 / def > thr, the
 * d100 forced to 0 under 10 and to 100 from 90): attacker stat, target stat, target resistance (10 = normal), threshold, result. */
extern int32_t __real_btlStatusRoll(int16_t rate, int16_t div, int16_t base, int16_t thr);
int32_t __wrap_btlStatusRoll(int16_t rate, int16_t div, int16_t base, int16_t thr) {
    int32_t r = __real_btlStatusRoll(rate, div, base, thr);
    static int on = -1;
    if (on < 0) on = getenv("SOA_ROLL_LOG") != NULL;
    if (on) fprintf(stderr, "soa: status roll atk %d def %d res %d thr %d -> %s\n", rate, div, base, thr, r == 1 ? "LANDS" : "misses");
    return r;
}
