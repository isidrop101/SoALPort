/* Esc menu, game side (PC only): what the Party / Inventory tabs of port/sdk/escmenu.cpp read and write.
 *
 * Everything here runs on the game thread, from VIWaitForRetrace (between two game frames), like the F1 snapshot.
 * The data is the live party work block gCharaWork (0x16A0 bytes, native-endian on PC); the offsets are the ones
 * the save has (payload offset - 0x10 = gCharaWork offset):
 *   +0x5C * i   CharaStat i (0..5 = Vyse Aika Fina Drachma Enrique Gilder): level +0x0B, mp +0x0D, mpMax +0x0E,
 *               hp +0x18, hpMax +0x1A, exp +0x24, stat[5] +0x3A (Power Will Vigor Agile Quick)
 *   +0x328      the live PartyBlock: party[4] (chara ids, -1 empty), gold +0x34C, the 8 inventory arrays
 *               ({s16 id; s8 count; s8 pad}, InventoryAdd's offsets, src/game/party/inventory.c)
 * Edits go through the game's own routines where one exists: PartySetExp (level-ups with the game's stat rolls),
 * InventoryAdd / InventoryRemoveFrom, PartyRecalcStatus (the derived block the menus and battles read).
 *
 * Edits are refused outside FIELD_WALK / WORLDMAP_SAIL (port/sdk/gamestate.c): a battle keeps its own unit copies
 * and writes them back at the end, a menu or shop caches what it shows. */
#include "gamestate.h"
#include <stdint.h>
#include <stdio.h>
#include <string.h>

extern unsigned char gCharaWork[];
typedef struct {
    int32_t expThr[6][99];
    int16_t magicThr[6][6][6]; /* +0x948: [chara][colour][level], party_items.c */
} SoaPartyTables;
extern SoaPartyTables* gPartyTables;
const char* soa_rec_magic_name(int id);  /* gameview/gamerecs.c; spell j = skill bit j (j < 36) */
const char* soa_rec_item_name(int id);

int PartySetExp(int member, int exp);
void PartySetMagicExp(int member, int element, int exp);
void PartySummaryRefresh(void);
void PartyRecalcStatus(int member);
void InventoryAdd(short id, int cat);
void InventoryRemoveFrom(short id, int cat);
unsigned char InventoryCount(short id, int cat);

/* A name of the game for the overlay's UTF-8 text: the European text is Latin-1; the overlay's font has no Japanese, so a
 * Japanese name becomes `what` and its number. */
static const char* soa_em_text(const char* s, char* out, size_t size, const char* what, int id) {
    size_t n = 0;
    out[0] = 0;
    if (s == NULL) return out;
    for (; *s != 0 && n + 3 < size; s++) {
        unsigned char c = (unsigned char)*s;
        if (c >= 0x20 && c < 0x7F) {
            out[n++] = (char)c;
        } else if (SOA_VERSION_EU && c >= 0xA0) {
            out[n++] = (char)(0xC0 | (c >> 6));
            out[n++] = (char)(0x80 | (c & 0x3F));
        } else if (SOA_VERSION_JP) {
            snprintf(out, size, "%s %d", what, id);
            return out;
        } else {
            out[n++] = '?';
        }
    }
    out[n] = 0;
    return out;
}

#define CHR(i) (gCharaWork + 0x5C * (i))
#define BLOCK 0x328
#define GOLD (BLOCK + 0x24)

static int16_t rd16(const unsigned char* p) {
    int16_t v;
    memcpy(&v, p, 2);
    return v;
}
static void wr16(unsigned char* p, int16_t v) { memcpy(p, &v, 2); }
static int32_t rd32(const unsigned char* p) {
    int32_t v;
    memcpy(&v, p, 4);
    return v;
}
static void wr32(unsigned char* p, int32_t v) { memcpy(p, &v, 4); }

int soa_em_can_edit(void) {
    soa_state_t s = soa_state_now();
    return s == SOA_ST_FIELD_WALK || s == SOA_ST_WORLDMAP_SAIL;
}

/* a save is loaded / New Game ran: Vyse has a level */
int soa_em_party_valid(void) { return CHR(0)[0x0B] >= 1 && CHR(0)[0x0B] <= 99; }

int soa_em_in_party(int i) {
    int k;
    for (k = 0; k < 4; k++)
        if ((signed char)gCharaWork[BLOCK + k] == i) return 1;
    return 0;
}

typedef struct SoaChara {
    int level, exp, hp, hpmax, mp, mpmax;
    int stat[5];
} SoaChara;

void soa_em_chara_get(int i, SoaChara* c) {
    const unsigned char* p = CHR(i);
    int k;
    c->level = p[0x0B];
    c->exp = rd32(p + 0x24);
    c->hp = rd16(p + 0x18);
    c->hpmax = rd16(p + 0x1A);
    c->mp = p[0x0D];
    c->mpmax = p[0x0E];
    for (k = 0; k < 5; k++) c->stat[k] = rd16(p + 0x3A + 2 * k);
}

static int clampi(int v, int lo, int hi) { return v < lo ? lo : v > hi ? hi : v; }

/* HP / MP / the five stats, clamped to the game's own caps (PartySetExp: hp 9999, mp 99, stats 999). */
void soa_em_chara_set(int i, const SoaChara* c) {
    unsigned char* p = CHR(i);
    int k, hpmax = clampi(c->hpmax, 1, 9999), mpmax = clampi(c->mpmax, 0, 99);
    if (!soa_em_can_edit()) return;
    wr16(p + 0x1A, (int16_t)hpmax);
    wr16(p + 0x18, (int16_t)clampi(c->hp, 0, hpmax));
    p[0x0E] = (unsigned char)mpmax;
    p[0x0D] = (unsigned char)clampi(c->mp, 0, mpmax);
    for (k = 0; k < 5; k++) wr16(p + 0x3A + 2 * k, (int16_t)clampi(c->stat[k], 0, 999));
    PartyRecalcStatus(i);
}

/* Raise member i to `level` the way the game does: set the exp to that level's threshold and let PartySetExp
 * apply every level-up on the way (stat / HP / MP rolls).  Never lowers a level. */
void soa_em_level_to(int i, int level) {
    int cur = CHR(i)[0x0B], exp = rd32(CHR(i) + 0x24), want;
    if (!soa_em_can_edit() || gPartyTables == NULL) return;
    level = clampi(level, 1, 99);
    if (level <= cur) return;
    want = gPartyTables->expThr[i][level - 1];
    if (want <= exp) return;
    PartySetExp(i, want);
    PartyRecalcStatus(i);
}

void soa_em_heal_all(void) {
    int i;
    if (!soa_em_can_edit()) return;
    for (i = 0; i < 6; i++) {
        unsigned char* p = CHR(i);
        if (p[0x0B] == 0) continue;
        wr16(p + 0x18, rd16(p + 0x1A));
        p[0x0D] = p[0x0E];
        PartyRecalcStatus(i);
    }
}

/* ---- magic: per colour (0 green 1 red 2 purple 3 blue 4 yellow 5 silver) level +0x34[6], exp +0x44[6] (cap 9999),
 * weapon colour +0x0F, learned spells = skill bits +0x2C (bit j < 36 = gMagicTable[j]) ---- */
void soa_em_magic_get(int i, int lv[6], int exp[6], int next[6]) {
    const unsigned char* p = CHR(i);
    int e;
    for (e = 0; e < 6; e++) {
        lv[e] = p[0x34 + e];
        exp[e] = rd32(p + 0x44 + 4 * e);
        next[e] = (lv[e] < 6 && gPartyTables != NULL) ? gPartyTables->magicThr[i][e][lv[e]] - exp[e] : -1;
        if (next[e] < 0) next[e] = -1;
    }
}

static void magic_add(int i, int e, int amount) {
    int64_t v = (int64_t)rd32(CHR(i) + 0x44 + 4 * e) + amount;
    PartySetMagicExp(i, e, (int)(v > 9999 ? 9999 : v < 0 ? 0 : v)); /* levels + spell unlocks */
}

void soa_em_magic_add(int i, int e, int amount) {
    if (!soa_em_can_edit() || gPartyTables == NULL || e < 0 || e > 5 || amount <= 0) return;
    magic_add(i, e, amount);
    PartyRecalcStatus(i);
}

static const char* const k_colour[6] = {"Green", "Red", "Purple", "Blue", "Yellow", "Silver"};
static const char* const k_name[6] = {"Vyse", "Aika", "Fina", "Drachma", "Enrique", "Gilder"};

/* Give the current party (party[4], not the benched members) `exp` EXP and `mexp` magic EXP the way a won battle
 * does (src/game/battle/btl_turn.c): PartySetExp(exp + gain) for each member, then for each member's weapon
 * colour every member gets mexp in that colour and its wielder gets it twice; PartySummaryRefresh at the end.
 * The battle only pays the members still standing: here everyone in the party counts.  Writes a summary of the
 * level-ups / magic levels / spells learned into out. */
void soa_em_give_exp(int exp, int mexp, char* out, int n) {
    int ids[4], cnt = 0, k, j, e;
    unsigned char lv0[4], mlv0[4][6], bits0[4][5];
    size_t len = 0;
    out[0] = 0;
    if (!soa_em_can_edit() || gPartyTables == NULL || (exp <= 0 && mexp <= 0)) return;
    for (k = 0; k < 4; k++) {
        signed char c = (signed char)gCharaWork[BLOCK + k];
        if (c < 0 || c > 5) break;
        ids[cnt] = c;
        lv0[cnt] = CHR(c)[0x0B];
        memcpy(mlv0[cnt], CHR(c) + 0x34, 6);
        memcpy(bits0[cnt], CHR(c) + 0x2C, 5);
        cnt++;
    }
    if (exp > 0)
        for (k = 0; k < cnt; k++) {
            int64_t v = (int64_t)rd32(CHR(ids[k]) + 0x24) + exp;
            PartySetExp(ids[k], (int)(v > 99999999 ? 99999999 : v));
        }
    if (mexp > 0)
        for (k = 0; k < cnt; k++) {
            int col = CHR(ids[k])[0x0F];
            if (col > 5) continue; /* no / corrupt weapon colour */
            for (j = 0; j < cnt; j++) magic_add(ids[j], col, ids[j] == ids[k] ? 2 * mexp : mexp);
        }
    for (k = 0; k < cnt; k++) PartyRecalcStatus(ids[k]);
    PartySummaryRefresh();

    for (k = 0; k < cnt; k++) {
        const unsigned char* p = CHR(ids[k]);
        int first = 1;
        char line[256];
        size_t l = (size_t)snprintf(line, sizeof line, "%s:", k_name[ids[k]]);
#define ADD(...) (l += (size_t)snprintf(line + l, l < sizeof line ? sizeof line - l : 0, __VA_ARGS__))
        if (p[0x0B] != lv0[k]) ADD(" Lv %d -> %d", lv0[k], p[0x0B]), first = 0;
        for (e = 0; e < 6; e++)
            if (p[0x34 + e] != mlv0[k][e]) ADD("%s %s %d -> %d", first ? "" : ",", k_colour[e], mlv0[k][e], p[0x34 + e]), first = 0;
        for (j = 0; j < 36; j++)
            if (((p[0x2C + j / 8] & ~bits0[k][j / 8]) >> (j % 8)) & 1) {
                char name[40];
                ADD("%s learned %s", first ? "" : ",", soa_em_text(soa_rec_magic_name(j), name, sizeof name, "Spell", j));
                first = 0;
            }
        if (first) ADD(" no level-up");
#undef ADD
        if (len < (size_t)n) len += (size_t)snprintf(out + len, (size_t)n - len, "%s%s", len ? "\n" : "", line);
    }
}

int soa_em_gold_get(void) { return rd32(gCharaWork + GOLD); }
void soa_em_gold_set(int g) {
    if (soa_em_can_edit()) wr32(gCharaWork + GOLD, clampi(g, 0, 99999999));
}

/* ---- items: global ids, 8 categories (ItemGetRecord's partition) ---- */
static const struct {
    int first, n;
} k_cat[8] = {{0, 80}, {80, 80}, {160, 80}, {240, 80}, {320, 80}, {400, 40}, {440, 40}, {480, 30}};

int soa_em_cat_first(int cat) { return k_cat[cat].first; }
int soa_em_cat_count(int cat) { return k_cat[cat].n; }

/* "" for an unused slot. */
const char* soa_em_item_name(int id) {
    static char buf[40];
    return soa_em_text(soa_rec_item_name(id), buf, sizeof buf, "Item", id);
}

int soa_em_item_count(int cat, int id) { return InventoryCount((short)id, cat); }

/* the loot window's "looted once" test (tracker.cpp): in the inventory, or worn by a member who has joined
 * (weapon +0x10, armor +0x12, accessory +0x14 of the 0x5C record) */
int soa_em_item_owned(int id) {
    int cat, i;
    for (cat = 7; cat >= 0 && id < k_cat[cat].first; cat--) {
    }
    if (cat < 0 || id >= k_cat[cat].first + k_cat[cat].n) return 0;
    if (InventoryCount((short)id, cat) > 0) return 1;
    if (cat <= 2)
        for (i = 0; i < 6; i++)
            if (CHR(i)[0x0B] != 0 && rd16(CHR(i) + 0x10 + 2 * cat) == id) return 1;
    return 0;
}

/* set the stack to n (0..99) with the game's add / remove, one at a time */
void soa_em_item_set(int cat, int id, int n) {
    int have = InventoryCount((short)id, cat), guard = 0;
    if (!soa_em_can_edit()) return;
    n = clampi(n, 0, 99);
    while (have < n && guard++ < 100) {
        InventoryAdd((short)id, cat);
        if (InventoryCount((short)id, cat) == have) break; /* category full */
        have++;
    }
    while (have > n && guard++ < 200) {
        InventoryRemoveFrom((short)id, cat);
        have--;
    }
}
