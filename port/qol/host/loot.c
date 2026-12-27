/* port/qol: the host half of the Loot booster -- settings, the per-item miss counters, the per-enemy drop
 * rotation, the chance formula and the file.  The game hooks are port/qol/game/loot.c; the QoL tab and the on-screen
 * note are loot_ui.cpp.
 *
 * Chance of one drop slot = base * (mult + dmult * misses) + (flat + dflat * misses), capped at 100 %.
 *   base   the slot's own rate.  A 0 % / "never" slot and the ship's always and conditional drops are never touched.
 *   misses that item's counter: +1 each time an enemy that carries it is beaten without it dropping, back to 0 when it
 *          drops.  Kept per item, so farming one item never moves another's odds.
 * Mode (battles on foot; a ship battle already rolls its three drops one by one):
 *   0  one drop per enemy as in the game, but the slots roll RAREST FIRST (the game stops at the first slot that fires,
 *      so a boosted common first slot would otherwise starve the rare one behind it)
 *   1  every slot rolls on its own: all that fire drop
 *   2  rotation: one drop per enemy, the slot that dropped last for that enemy goes to the back of its order (rarest
 *      first to start with), so the other drops get the first roll until they drop in turn
 *
 * <user dir>/soa_loot.ini: the settings, the miss counters (`miss <item> <n>`) and the rotation orders
 * (`rot <enemy name, spaces as _> <4 digits: slot + 1, least recently dropped first, 0 = none>`).  Written on every
 * settings change and after each battle that changed a counter.  SOA_SETTINGS=0 ignores the file (as soa_qol.ini).
 * SOA_LOOT="flat,mult,dflat,dmult,mode" pins the settings for a run (the file is then neither read nor written). */
#include "qol.h"

#include <SDL3/SDL.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NITEMS 512
#define NROT 256

typedef struct {
    char name[24];
    signed char order[4];
} RotEnt;

static SoaLootCfg s_cfg = {0.0f, 1.0f, 0.0f, 0.0f, 0};
static int s_miss[NITEMS];
static RotEnt s_rot[NROT];
static int s_nrot;
static int s_loaded, s_dirty, s_pinned;
static char s_path[1024];
static unsigned long long s_rng;

static const char* path(void) {
    if (s_path[0] == 0) {
        char* p = SDL_GetPrefPath(NULL, "Skies of Arcadia Legends");
        if (p != NULL) {
            snprintf(s_path, sizeof s_path, "%ssoa_loot.ini", p);
            SDL_free(p);
        }
    }
    return s_path;
}

static int file_off(void) {
    const char* e = getenv("SOA_SETTINGS");
    return s_pinned || (e != NULL && e[0] == '0') || path()[0] == 0;
}

static void clamp_cfg(SoaLootCfg* c) {
    if (c->flat < 0) c->flat = 0;
    if (c->flat > 100) c->flat = 100;
    if (c->mult < 0) c->mult = 0;
    if (c->mult > 100) c->mult = 100;
    if (c->dflat < 0) c->dflat = 0;
    if (c->dflat > 100) c->dflat = 100;
    if (c->dmult < 0) c->dmult = 0;
    if (c->dmult > 100) c->dmult = 100;
    if (c->mode < 0 || c->mode > 2) c->mode = 0;
}

static void load(void) {
    const char* e;
    if (s_loaded) return;
    s_loaded = 1;
    s_rng = SDL_GetPerformanceCounter() | 1;
    if ((e = getenv("SOA_LOOT")) != NULL) {
        sscanf(e, "%f,%f,%f,%f,%d", &s_cfg.flat, &s_cfg.mult, &s_cfg.dflat, &s_cfg.dmult, &s_cfg.mode);
        clamp_cfg(&s_cfg);
        s_pinned = 1;
        return;
    }
    if (file_off()) return;
    FILE* f = fopen(path(), "r");
    if (f == NULL) return;
    char line[256], name[64], ord[16];
    int a, b;
    float v;
    while (fgets(line, sizeof line, f) != NULL) {
        if (sscanf(line, "miss %d %d", &a, &b) == 2) {
            if (a >= 0 && a < NITEMS) s_miss[a] = b < 0 ? 0 : b;
        } else if (sscanf(line, "rot %63s %15s", name, ord) == 2) {
            if (s_nrot < NROT && strlen(ord) == 4) {
                RotEnt* r = &s_rot[s_nrot++];
                snprintf(r->name, sizeof r->name, "%s", name);
                for (int k = 0; k < 4; k++) r->order[k] = (signed char)(ord[k] >= '1' && ord[k] <= '4' ? ord[k] - '1' : -1);
            }
        } else if (sscanf(line, "flat = %f", &v) == 1) s_cfg.flat = v;
        else if (sscanf(line, "mult = %f", &v) == 1) s_cfg.mult = v;
        else if (sscanf(line, "dflat = %f", &v) == 1) s_cfg.dflat = v;
        else if (sscanf(line, "dmult = %f", &v) == 1) s_cfg.dmult = v;
        else if (sscanf(line, "mode = %d", &a) == 1) s_cfg.mode = a;
    }
    fclose(f);
    clamp_cfg(&s_cfg);
}

void soa_loot_save(void) {
    load();
    s_dirty = 0;
    if (file_off()) return;
    FILE* f = fopen(path(), "w");
    if (f == NULL) {
        fprintf(stderr, "soa: loot: cannot write %s\n", path());
        return;
    }
    fprintf(f, "# Skies of Arcadia Legends PC port: the Loot booster (Esc > QoL)\n");
    fprintf(f, "flat = %g\nmult = %g\ndflat = %g\ndmult = %g\nmode = %d\n", s_cfg.flat, s_cfg.mult, s_cfg.dflat, s_cfg.dmult,
            s_cfg.mode);
    for (int i = 0; i < NITEMS; i++)
        if (s_miss[i] > 0) fprintf(f, "miss %d %d\n", i, s_miss[i]);
    for (int i = 0; i < s_nrot; i++)
        fprintf(f, "rot %s %d%d%d%d\n", s_rot[i].name, s_rot[i].order[0] + 1, s_rot[i].order[1] + 1, s_rot[i].order[2] + 1,
                s_rot[i].order[3] + 1); /* slot + 1, 0 = none */
    fclose(f);
}

void soa_loot_save_if_dirty(void) {
    if (s_dirty) soa_loot_save();
}

void soa_loot_get(SoaLootCfg* c) {
    load();
    *c = s_cfg;
}

void soa_loot_set(const SoaLootCfg* c) {
    load();
    s_cfg = *c;
    clamp_cfg(&s_cfg);
    soa_loot_save();
}

int soa_loot_pinned(void) {
    load();
    return s_pinned;
}

int soa_loot_misses(int item) {
    load();
    return item >= 0 && item < NITEMS ? s_miss[item] : 0;
}

int soa_loot_tracked(void) {
    int n = 0;
    load();
    for (int i = 0; i < NITEMS; i++) n += s_miss[i] > 0;
    return n;
}

void soa_loot_reset_counters(void) {
    load();
    memset(s_miss, 0, sizeof s_miss);
    s_nrot = 0;
    soa_loot_save();
}

/* the chance in hundredths of a percent (0..10000); base in percent */
int soa_loot_chance(int item, int base) {
    double m, c;
    load();
    if (base <= 0) return 0;
    m = item >= 0 && item < NITEMS ? s_miss[item] : 0;
    c = base * (s_cfg.mult + s_cfg.dmult * m) + s_cfg.flat + s_cfg.dflat * m;
    if (c > 100) c = 100;
    if (c < 0) c = 0;
    return (int)(c * 100 + 0.5);
}

/* xorshift64*: the port's own dice, so the game's rand() sequence is not disturbed beyond what the game itself rolls */
int soa_loot_roll(int chance) {
    unsigned long long x;
    load();
    if (chance >= 10000) return 1;
    if (chance <= 0) return 0;
    x = s_rng;
    x ^= x >> 12;
    x ^= x << 25;
    x ^= x >> 27;
    s_rng = x;
    return (int)((x * 2685821657736338717ULL) >> 33) % 10000 < chance;
}

void soa_loot_result(int item, int dropped) {
    load();
    if (item < 0 || item >= NITEMS) return;
    if (dropped) {
        if (s_miss[item] != 0) s_dirty = 1;
        s_miss[item] = 0;
    } else {
        s_miss[item]++;
        s_dirty = 1;
    }
}

static RotEnt* rot_find(const char* enemy, int make) {
    char key[24];
    int k;
    for (k = 0; k < 23 && enemy[k]; k++) key[k] = enemy[k] == ' ' || (unsigned char)enemy[k] < 0x21 ? '_' : enemy[k];
    key[k] = 0;
    if (k == 0) return NULL;
    for (int i = 0; i < s_nrot; i++)
        if (strcmp(s_rot[i].name, key) == 0) return &s_rot[i];
    if (!make) return NULL;
    if (s_nrot == NROT) memmove(s_rot, s_rot + 1, sizeof(RotEnt) * --s_nrot); /* full: forget the oldest */
    RotEnt* r = &s_rot[s_nrot++];
    snprintf(r->name, sizeof r->name, "%s", key);
    for (k = 0; k < 4; k++) r->order[k] = -1;
    return r;
}

/* The order the slots roll in: `base[k]` > 0 = a slot that can drop.  Rarest first (ties: slot order); in mode 2 the
 * enemy's remembered order instead (its slots that are not in it yet first, rarest first).  Returns the count. */
int soa_loot_order(const char* enemy, const int base[4], int order[4]) {
    int n = 0, k, j;
    load();
    for (k = 0; k < 4; k++)
        if (base[k] > 0) order[n++] = k;
    for (k = 1; k < n; k++) /* stable insertion sort by rate */
        for (j = k; j > 0 && base[order[j]] < base[order[j - 1]]; j--) {
            int t = order[j];
            order[j] = order[j - 1];
            order[j - 1] = t;
        }
    if (s_cfg.mode == 2) {
        RotEnt* r = rot_find(enemy, 0);
        if (r != NULL) {
            int out[4], m = 0;
            for (k = 0; k < n; k++) { /* not remembered yet: first */
                int seen = 0;
                for (j = 0; j < 4; j++) seen |= r->order[j] == order[k];
                if (!seen) out[m++] = order[k];
            }
            for (j = 0; j < 4; j++) /* then the remembered order (least recently dropped first) */
                for (k = 0; k < n; k++)
                    if (r->order[j] == order[k]) out[m++] = order[k];
            memcpy(order, out, sizeof(int) * n);
        }
    }
    return n;
}

/* mode 2: slot `slot` of that enemy dropped: it goes to the back of the enemy's order */
void soa_loot_rot_dropped(const char* enemy, int slot) {
    RotEnt* r;
    int k, m = 0;
    signed char out[4];
    load();
    if ((r = rot_find(enemy, 1)) == NULL) return;
    for (k = 0; k < 4; k++)
        if (r->order[k] >= 0 && r->order[k] != slot) out[m++] = r->order[k];
    out[m++] = (signed char)slot;
    while (m < 4) out[m++] = -1;
    memcpy(r->order, out, 4);
    s_dirty = 1;
}
