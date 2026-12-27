/* PC only: names of the game's records for port/sdk, by the game's own types.  Reading them by byte offset would be wrong for
 * the European version, whose records hold a pointer to the name (include/game/data/items.h, DATA_NAME). */
#include "types.h"
#include "game/data/items.h"
#include "game/data/ships.h"

/* The text as the game has it (Shift-JIS in the Japanese version); NULL = no such item, "" = an unused row. */
const char* soa_rec_item_name(int id) {
    if (id < 0 || id >= 510) return NULL;
    if (id < 80) return gWeaponTable[id].name;
    if (id < 160) return gArmorTable[id - 80].name;
    if (id < 240) return gAccessoryTable[id - 160].name;
    if (id < 320) return gItemTable[id - 240].name;
    if (id < 400) return gKeyItemTable[id - 320].name;
    if (id < 440) return gShipWeaponTable[id - 400].name;
    if (id < 480) return gShipPartTable[id - 440].name;
    return gShipItemTable[id - 480].name;
}

const char* soa_rec_magic_name(int id) { return id >= 0 && id < 62 ? gMagicTable[id].name : NULL; }
