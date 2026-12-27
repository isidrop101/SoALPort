/* The collectible tracker's and the loot window's tables: GENERATED into the build dir by port/tools/trackgen.py. */
#ifndef SOA_TRACKER_DATA_H
#define SOA_TRACKER_DATA_H
#ifdef __cplusplus
extern "C" {
#endif
typedef struct SoaTrkArea {
    short stage;
    char letter;
    short zone;
} SoaTrkArea;
enum { SOA_TRK_CHEST = 0, SOA_TRK_MOONFISH = 1, SOA_TRK_CHAM = 2 };
typedef struct SoaTrkItem {
    short zone;
    short kind;
    int flag;          /* gGameFlags bit: set = collected */
    const char* label; /* chest contents / "Moonfish" / cham kind */
    const char* area;  /* the map it is in, "a002c" */
} SoaTrkItem;
enum { SOA_LOOT_EQUIP = 0, SOA_LOOT_ITEM = 1, SOA_LOOT_RARE = 2 }; /* equipment / consumable / rare (incl. key items) */
typedef struct SoaTrkLoot {
    short zone;  /* field zone (soa_trk_zone_name), -1 on a world-map row */
    short wm;    /* world-map encounter table band * 15 + region - 1, -1 on a field row */
    short item;  /* global item id */
    short pct;   /* the enemy record's drop % (raw) */
    short count; /* how many drop */
    short cls;   /* SOA_LOOT_* */
    const char* enemy;
    const char* name; /* the item's name */
} SoaTrkLoot;
typedef struct SoaTrkDisc {
    short idx;      /* the game's discovery index: found = flag 0xB54 + idx, found late = 0xBAE + idx */
    short log;      /* the in-game log slot 1..89 */
    short gate;     /* soa_trk_gate_flag[gate]: available once that story flag is set (-1 = from the start) */
    short deadline; /* StoryProgress point: late once the progress reaches it (the next Guild gives it to Domingo); 20 = never */
    short gc;       /* 1 = Legends-only */
    const char* name;
    const char* sky; /* mid / lower / upper / central */
} SoaTrkDisc;
extern const char* const soa_trk_zone_name[];
extern const int soa_trk_zone_n;
extern const SoaTrkArea soa_trk_area[];
extern const int soa_trk_area_n;
extern const SoaTrkItem soa_trk_item[];
extern const int soa_trk_item_n;
extern const SoaTrkLoot soa_trk_loot[];
extern const int soa_trk_loot_n;
extern const SoaTrkDisc soa_trk_disc[];
extern const int soa_trk_disc_n;
extern const int soa_trk_gate_flag[24];
extern const int soa_trk_milestone_flag[20];
#ifdef __cplusplus
}
#endif
#endif
