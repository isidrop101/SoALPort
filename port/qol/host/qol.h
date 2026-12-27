/* port/qol: the options that change how the game plays.  Plain C: included by host code (port/sdk, port/qol/host) and by the
 * game files of port/qol/game alike.
 *
 * Every one is off by default: with nothing on, the port plays as the GameCube game, each --wrap hook falls through to the
 * real function.  The Esc menu's QoL tab (qol_tab.cpp) switches them, at once; the choice is kept in <user dir>/soa_qol.ini
 * (~/.local/share/Skies of Arcadia Legends/).
 * SOA_QOL=noenc,encbtn,loot (a list, or empty for none) wins over the file: headless runs. */
#ifndef SOA_QOL_H
#define SOA_QOL_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum soa_qol_id {
    SOA_QOL_NOENC,  /* no random encounters: the game's own roll runs with its encounter factor at 0 (port/sdk/encounter.c) */
    SOA_QOL_ENCBTN, /* B on the field starts a random battle from the area's own table (port/sdk/encounter.c) */
    SOA_QOL_LOOT,   /* loot booster: drop chance boosts, misses raise them, multi-drop / rotation (loot.c) */
    SOA_QOL_COUNT
} soa_qol_id;

typedef struct SoaQolInfo {
    const char* key;   /* its name in soa_qol.ini and SOA_QOL */
    const char* title; /* the QoL tab */
    const char* desc;
} SoaQolInfo;

void soa_qol_init(void);              /* main.c, first thing: the file + the environment */
int soa_qol_on(soa_qol_id q);
void soa_qol_set(soa_qol_id q, int on); /* the checkbox; saves the file */
int soa_qol_locked(void);             /* SOA_QOL decides: the tab is read-only */
const SoaQolInfo* soa_qol_info(soa_qol_id q);

void soa_qol_tab(void);               /* qol_tab.cpp: the Esc menu tab */

/* loot.c ("loot"): the Loot booster's settings and state; the formula and the modes in loot.c */
typedef struct SoaLootCfg {
    float flat, mult;   /* chance = base * (mult + dmult * misses) + flat + dflat * misses, in % */
    float dflat, dmult; /* per miss of that item, back to 0 when it drops */
    int mode;           /* 0 one drop, rarest slot first; 1 every slot rolls (multi-drop); 2 drop rotation */
} SoaLootCfg;
void soa_loot_get(SoaLootCfg* c);
void soa_loot_set(const SoaLootCfg* c);         /* saves soa_loot.ini */
int soa_loot_pinned(void);                      /* SOA_LOOT set: the tab is read-only */
int soa_loot_chance(int item, int base);        /* hundredths of a percent */
int soa_loot_roll(int chance);
void soa_loot_result(int item, int dropped);    /* the miss counter */
int soa_loot_misses(int item);
int soa_loot_tracked(void);                     /* items with a miss count */
void soa_loot_reset_counters(void);             /* the miss counters and the rotations */
int soa_loot_order(const char* enemy, const int base[4], int order[4]);
void soa_loot_rot_dropped(const char* enemy, int slot);
void soa_loot_save(void);
void soa_loot_save_if_dirty(void);
/* loot_ui.cpp */
void soa_loot_tab(void);                        /* the settings under the QoL tab's checkbox */
void soa_loot_note(const char* text);           /* a short on-screen note (items added past the result screen's 3 lines) */
void soa_loot_draw(void);                       /* vi_frame.c, every presented frame */

/* game/movespeed.c (not in the QoL tab: the Esc menu's Speed > Gameplay speed sets it): walk / ship / climb speed
 * multipliers in percent (100 = the game unchanged, 100..800), independent of the Space game-speed clock.  The hooks fall through
 * to the game at 100 and outside the controllable on-foot / sailing state.  SOA_WALK_SPEED / SOA_SHIP_SPEED / SOA_CLIMB_SPEED win. */
void soa_move_set_speeds(int walk_pct, int ship_pct, int climb_pct);
void soa_move_get_active(int* walk_pct, int* ship_pct, int* climb_pct); /* in force (the environment's override included); NULLs ok */

#ifdef __cplusplus
}
#endif
#endif
