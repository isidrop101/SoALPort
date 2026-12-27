/* port/data/d2c_hand.h -- hand-written C TYPES for DOL data labels.
 *
 * TYPES ONLY, never values.  port/tools/data2c.py reads this header through clang's
 * AST: a `hand` row of port/data/types.tsv whose ctype column names a typedef here
 * (optionally with [N] suffixes) gets its layout from the typedef, and the generated
 * d2c_*.c files declare the label with this name.  data2c copies the header next to
 * its output (d2c_types.h includes it).  The GC oracle (`data2c.py check`) proves the
 * type reproduces the DOL bytes; what it cannot prove is that the game's C reads the
 * label through the same layout -- that is the `c-view-*` columns of
 * .reports/data2c_hazards.tsv and the src rows of .reports/data2c_srcfix.tsv.
 *
 * Rules: plain C types only (the header is compiled for powerpc-eabi AND x86_64, with
 * no project header in scope); natural layout, no packing; every struct must give the
 * SAME PC layout as the C struct the game reads the data through (same leaf sequence,
 * same nesting -- nesting changes tail padding on LP64).
 */
#ifndef D2C_HAND_H
#define D2C_HAND_H

/* Sprite list (SprList, include/game/gfx/gfx_sprite_list.h; 0x1C on GC / 0x28 on PC): a 2D sprite
 * batch drawn by sprListDrawMenuMld / sprListDrawSpritesAngFlat & co.  Reached through menu pointer
 * tables such as menuCrewIconWinTbl. */
typedef struct D2cSprList {
    void* uv;            /* 0x00 SpriteUV[] (or a resource handle table) */
    void* cells;         /* 0x04 SpriteCell[count] */
    unsigned int count;  /* 0x08 */
    float w;             /* 0x0C */
    float h;             /* 0x10 */
    float x;             /* 0x14 */
    float y;             /* 0x18 */
} D2cSprList;

/* A 32-bit disc-layout pointer slot (NJPTR, port/include/hooks/nj_ptr.h) in DOL data.
 * data2c emits a relocation on a d2c_njptr field as the target's address on GC and, on the
 * PC, as 0 plus a constructor that stores the target's 32-bit handle (the non-PIE image and
 * MEM1 are below 4 GB, SOA_MEM1_BASE 0).  Use it for Ninja structures the engine reads
 * through NJPTR (NJS_OBJECT / NJS_CNK_MODEL / texlists) that live in DOL data. */
typedef unsigned int d2c_njptr;

/* NJS_OBJECT (include/ninja/simple_light.h) + one trailing word: fldMovCloudObj, the field cloud
 * object fldMovStep draws (fld_move.c) and fldCloudObjOf(-1) hands the cloud script
 * (fld_sky_cloud_wipe.c FldCloudObj). */
typedef struct D2cNjObject38 {
    unsigned int evalflags;  /* 0x00 */
    d2c_njptr model;         /* 0x04 NJS_CNK_MODEL */
    float pos[3];            /* 0x08 */
    int ang[3];              /* 0x14 */
    float scl[3];            /* 0x20 */
    d2c_njptr child;         /* 0x2C */
    d2c_njptr sibling;       /* 0x30 */
    unsigned int tail;       /* 0x34 */
} D2cNjObject38;

/* NJS_CNK_MODEL (include/ninja/simple_light.h): fldCloudModel, the cloud object's model; its
 * vlist / plist are DOL-data chunk streams. */
typedef struct D2cNjCnkModel {
    d2c_njptr vlist;         /* 0x00 */
    d2c_njptr plist;         /* 0x04 */
    float center[3];         /* 0x08 */
    float r;                 /* 0x14 */
} D2cNjCnkModel;

/* A Ninja chunk POLYGON stream (plist) in DOL data: the engine reads it as u16 words
 * (njCnkNormalPlistU4a), so on the little-endian PC it must be emitted per halfword.
 * fldCloudPlist = the cloud model's plist. */
typedef unsigned short d2c_cnk16;

/* NJS_TEXLIST / NJS_TEXNAME (include/ninja/texlist.h ResList / ResEnt) in DOL data: the
 * binder recGroupBind reads them through NJPTR slots.  uiBankTexList = the UI bank texlist
 * (src/game/gfx/gfx_ui_draw.c), uiBankTexName its one entry. */
typedef struct D2cNjTexList {
    d2c_njptr textures;      /* 0x00 NJS_TEXNAME[count] */
    unsigned int count;      /* 0x04 */
} D2cNjTexList;

typedef struct D2cNjTexName {
    d2c_njptr name;          /* 0x00 file name */
    unsigned int attr;       /* 0x04 */
    unsigned int texaddr;    /* 0x08 bound record handle (runtime) */
} D2cNjTexName;

/* scptSenninTextTail: text and script mixed, reached as `scptHakkenTextPool + 0xBD0..0xCD8`: a text, the
 * script fragments of a chest (tokens at +0x34 and +0xB0, where scptTREASURE sets the VM pc; u32 VALUES,
 * host order) and a warning text.  Without a hand type the asm directives make it u32[], which reverses
 * the text bytes on the PC. */
typedef struct D2cScptTreasureBlk {
    char head[0x34];                  /* 0x00 text */
    unsigned int tok[0xB8 / 4];       /* 0x34 script tokens */
    char tail[0x1C];                  /* 0xEC text */
} D2cScptTreasureBlk;

/* The shop screens' sprite data (0x802B6A18..0x802B8EBC, ShopSprDataBase + N:).  The code reaches every table
 * as `ShopSprDataBase + GC offset` (LBL_OFF), so each owner label must keep the GC layout on the PC: sprite records stay
 * u16/u16/f32 (host-order halves, not the BE words the asm directives guess) and a {list, count} set keeps a 4-byte
 * NJPTR slot (UiSpriteSet, include/game/gfx/ui_part.h; the drawers read it through NJP). */
typedef struct D2cUiSprite {
    unsigned short slot;     /* 0x00 */
    unsigned short sub;      /* 0x02 */
    float x;                 /* 0x04 */
    float y;                 /* 0x08 */
    float z;                 /* 0x0C */
    unsigned short handle;   /* 0x10 */
    unsigned short unk12;    /* 0x12 */
} D2cUiSprite;               /* 0x14 */

typedef struct D2cSpriteSet {
    d2c_njptr list;          /* 0x00 D2cUiSprite[] */
    unsigned int count;      /* 0x04 */
} D2cSpriteSet;

/* ShopDetailSpr3: 6 sprites, 4 sets, 7 sprites */
typedef struct D2cShopBlk7104 {
    D2cUiSprite a[6];
    D2cSpriteSet set[4];
    D2cUiSprite b[7];
} D2cShopBlk7104;
/* ShopSellTabSpr4: 3 sprites, 5 sets */
typedef struct D2cShopBlk72C8 {
    D2cUiSprite a[3];
    D2cSpriteSet set[5];
} D2cShopBlk72C8;
/* ShopSellDetailSpr1: 16 sprites, 4 sets */
typedef struct D2cShopBlk75C0 {
    D2cUiSprite a[16];
    D2cSpriteSet set[4];
} D2cShopBlk75C0;
/* lbl_802B7888: 12 bytes (text), 7 sets */
typedef struct D2cShopBlk7888 {
    unsigned char pad[12];
    D2cSpriteSet set[7];
} D2cShopBlk7888;
/* ShopShipRowSetTbl: 2 sets, 3 sprites */
typedef struct D2cShopShipRowSets {
    D2cSpriteSet set[2];
    D2cUiSprite spr[3];
} D2cShopShipRowSets;
/* ShopMoonStoneSpr5: 2 sprites, 6 sets, 1 sprite */
typedef struct D2cShopBlk7AF8 {
    D2cUiSprite a[2];
    D2cSpriteSet set[6];
    D2cUiSprite b[1];
} D2cShopBlk7AF8;

#endif
