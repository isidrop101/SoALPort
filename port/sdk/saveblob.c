/* The save payload's byte order.  `d` is the 0x3200-byte SaveData at card-file +0x1440
 * (include/game/save/save.h): the GameCube's memory image, big-endian.  The PC game's live globals
 * (gCharaWork, gGameFlags, the event block) are native, so the payload is swapped in place at the
 * card boundary: FROM_BE after a read (+ checksum check), TO_BE before the checksum + copy of a write.
 * One function does both (a byte swap is its own inverse).
 *
 * The field map is from the access widths in the DOL (port/tools/symaccess.py gCharaWork /
 * gameEventBlock / gGameFlags); regions that the code never touches are zero in the save files of the GameCube:
 *   +0x0000 magic[0x10]   bytes
 *   +0x0010 gCharaWork (0x16A0):
 *       CharaStat[6] x 0x5C: name/level/flags bytes 0x00-0x0F; s16 0x10..0x22 (10); s32 0x24 exp;
 *         f32 0x28; skill bits + magic levels bytes 0x2C-0x39; s16 0x3A..0x42 (5); s32 0x44..0x58 (6)
 *       +0x228..0x327 unused (zero)
 *       two copies of the party/inventory block at +0x328 and +0xC48 (+0x920 apart, 0x82C each):
 *         +0x00..0x1B bytes (party ids, Cupil name); s16 +0x1C..+0x22 (4); s32 +0x24 gold, +0x28;
 *         eight inventory arrays of {s16 id; s8 count; s8 pad}: 80/80/80/80/80/30/40/40 slots at
 *         +0x2C, +0x16C, +0x2AC, +0x3EC, +0x52C, +0x66C, +0x6E4, +0x784; bytes +0x824..+0x82B
 *       +0x1568 ShipState: bytes id/level/name 0x00-0x13; s32 +0x14; s16 +0x18..+0x26 (8 weapon +
 *         accessory); s16 +0x28..+0x2C (3); the rest of the block bytes
 *   +0x16B0 s32 area; +0x16B4 u8; +0x16E8/EC/F0 f32 pos; +0x16F4/F8/FC s32 ang; +0x1700 s16;
 *   +0x1704/08/0C f32 pos2; +0x1710/14/18 s32 ang2; +0x171C s16
 *   +0x2370 gGameFlags: 0xD58 bytes = 854 u32 words (every access in the DOL is a 4-byte one)
 *   +0x30C8 event block (0x120): ALL BYTES (symaccess.py shows a 4-byte access at +0x38; that row is false)
 *   +0x31E8 u16 place; +0x31EA u16 flags; +0x31EC u32 play seconds; +0x31F2 stamp: u16 year + 8 bytes
 *   +0x31FC u32 XOR checksum -- NOT swapped (host-order XOR of the BE image = the BE XOR's bytes). */
#include <stdint.h>
#include <string.h>

static void s16at(uint8_t* b, unsigned off) {
    uint8_t t = b[off];
    b[off] = b[off + 1];
    b[off + 1] = t;
}

static void s32at(uint8_t* b, unsigned off) {
    uint8_t t0 = b[off], t1 = b[off + 1];
    b[off] = b[off + 3];
    b[off + 1] = b[off + 2];
    b[off + 2] = t1;
    b[off + 3] = t0;
}

static void swap_party_block(uint8_t* b, unsigned base) {
    static const struct { unsigned off, n; } arr[8] = {
        {0x2C, 80}, {0x16C, 80}, {0x2AC, 80}, {0x3EC, 80}, {0x52C, 80}, {0x66C, 30}, {0x6E4, 40}, {0x784, 40},
    };
    unsigned i, k;
    for (i = 0x1C; i <= 0x22; i += 2) s16at(b, base + i);
    s32at(b, base + 0x24);
    s32at(b, base + 0x28);
    for (i = 0; i < 8; i++)
        for (k = 0; k < arr[i].n; k++) s16at(b, base + arr[i].off + k * 4);
}

void soa_saveblob_swap(void* payload) {
    uint8_t* d = payload;
    const unsigned c = 0x10;
    unsigned i, k;
    if (d == NULL) return;
    for (i = 0; i < 6; i++) {
        unsigned r = c + i * 0x5C;
        for (k = 0x10; k <= 0x22; k += 2) s16at(d, r + k);
        s32at(d, r + 0x24);
        s32at(d, r + 0x28);
        for (k = 0x3A; k <= 0x42; k += 2) s16at(d, r + k);
        for (k = 0x44; k <= 0x58; k += 4) s32at(d, r + k);
    }
    swap_party_block(d, c + 0x328);
    swap_party_block(d, c + 0xC48);
    s32at(d, c + 0x1568 + 0x14);
    for (k = 0x18; k <= 0x2C; k += 2) s16at(d, c + 0x1568 + k);

    s32at(d, 0x16B0);
    for (k = 0x16E8; k <= 0x16F0; k += 4) s32at(d, k);
    for (k = 0x16F4; k <= 0x16FC; k += 4) s32at(d, k);
    s16at(d, 0x1700);
    for (k = 0x1704; k <= 0x170C; k += 4) s32at(d, k);
    for (k = 0x1710; k <= 0x1718; k += 4) s32at(d, k);
    s16at(d, 0x171C);
    for (k = 0; k < 0xD58 / 4; k++) s32at(d, 0x2370 + k * 4);
    s16at(d, 0x31E8);
    s16at(d, 0x31EA);
    s32at(d, 0x31EC);
    s16at(d, 0x31F2);
}
