/* The tracker's options: kept by the Esc menu (escmenu.cpp, soa_settings.ini), read by tracker.cpp. */
#ifndef SOA_TRACKER_H
#define SOA_TRACKER_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SoaTrkOpts {
    int mode;                  /* collectibles: 0 off, 1 counts, 2 counts + missing list (F4) */
    int chest, moonfish, cham; /* which kinds the collectible box counts */
    int loot;                  /* enemy loot: 0 off, 1 all, 2 rare, 3 equipment (F5) */
    int unowned;               /* items never owned: 0 hidden, 1 ???, 2 ??? for equipment only, 3 named (Moonberry: always named) */
    int consumables;           /* 0 = hide the consumables (non-rare items) */
    int legend;                /* 1 = the colour legend under the loot header */
    int disc;                  /* discoveries on the world map: 0 off, 1 counts, 2 counts + what is available and missing */
    int disc_range;            /* compass "??": 0 off, else the distance (world units) it starts pointing from */
} SoaTrkOpts;
const SoaTrkOpts* soa_escmenu_trk_opts(void); /* escmenu.cpp */
int soa_tracker_seen_n(void);                 /* tracker.cpp: items marked looted */
void soa_tracker_forget_seen(void);           /* tracker.cpp: back to ??? for all */
#ifdef __cplusplus
}
struct ImVec4;
ImVec4 soa_tracker_loot_colour(int cls); /* tracker.cpp: SOA_LOOT_* -> the list's colour (the Esc menu's legend) */
#endif
#endif
