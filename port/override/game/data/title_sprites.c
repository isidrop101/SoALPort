/* override-of: src/game/data/title_sprites.c blob 80f4e93734bf0258f514265a0c00e6a2f0f7eb15 */
/* The title screen's sprites and states: what the columns are is in system.h, the rows come from your main.dol at build time
 * (tools/gamedata/dol_data.py of the decomp). */
#include "game/data/system.h"
#include "title_sprites_ext.inc"

/* nothing names some of these tables, the code reaches them from the one before: keep the linker from dropping them */
#pragma force_active on

#ifndef VERSION_GEAJ8P
/* PC: the title code reaches the lists by their place in one bank (TitleSprBank) that starts at titleSprites, so they stay one object. */
/* The label NAME inside WHOLE: the code may say it by its name or by its distance from the first one. */
#define PART(type, member, name, at) \
    _Static_assert(__builtin_offsetof(type, member) == at, #name); \
    __asm__(".globl " #name "\n.set " #name ", whole + " #at)

typedef struct Whole {
    SpriteUvData m0[13];
    SpriteOneData m1;
    SpriteOneData m2;
    SpriteCellData m3[1];
    SpriteListData m4;
    SpriteOneData m5;
    SpriteCellData m6[1];
    SpriteListData m7;
    SpriteCellData m8[1];
    SpriteListData m9;
    SpriteCellData m10[1];
    SpriteListData m11;
    SpriteOneData m12;
    SpriteOneData m13;
    SpriteCellData m14[1];
    SpriteListData m15;
    SpriteOneData m16;
    SpriteOneData m17;
    SpriteOneData m18;
} Whole;

__attribute__((used)) static Whole whole = {
    {
#include "titleSprites.inc"
    },
    {
#include "titleSprS104.inc"
    },
    {
#include "titleSprS154.inc"
    },
    {
#include "titleSprItemsCell.inc"
    },
    {
#include "titleSprItems.inc"
    },
    {
#include "titleSprS1F4.inc"
    },
    {
#include "titleMenuNewGameCell.inc"
    },
    {
#include "titleMenuNewGame.inc"
    },
    {
#include "titleMenuNewGameDescCell.inc"
    },
    {
#include "titleMenuNewGameDesc.inc"
    },
    {
#include "titleMenuLoadDescCell.inc"
    },
    {
#include "titleMenuLoadDesc.inc"
    },
    {
#include "titleSprS334.inc"
    },
    {
#include "titleSprS384.inc"
    },
    {
#include "titleMenuLoadCell.inc"
    },
    {
#include "titleMenuLoad.inc"
    },
    {
#include "titleSprS424.inc"
    },
    {
#include "titleSprS474.inc"
    },
    {
#include "titleSprS4C4.inc"
    },
};

PART(Whole, m0, titleSprites, 0x0);
PART(Whole, m1, titleSprS104, 0x108);
PART(Whole, m2, titleSprS154, 0x168);
PART(Whole, m3, titleSprItemsCell, 0x1c8);
PART(Whole, m4, titleSprItems, 0x200);
PART(Whole, m5, titleSprS1F4, 0x228);
PART(Whole, m6, titleMenuNewGameCell, 0x288);
PART(Whole, m7, titleMenuNewGame, 0x2c0);
PART(Whole, m8, titleMenuNewGameDescCell, 0x2e8);
PART(Whole, m9, titleMenuNewGameDesc, 0x320);
PART(Whole, m10, titleMenuLoadDescCell, 0x348);
PART(Whole, m11, titleMenuLoadDesc, 0x380);
PART(Whole, m12, titleSprS334, 0x3a8);
PART(Whole, m13, titleSprS384, 0x408);
PART(Whole, m14, titleMenuLoadCell, 0x468);
PART(Whole, m15, titleMenuLoad, 0x4a0);
PART(Whole, m16, titleSprS424, 0x4c8);
PART(Whole, m17, titleSprS474, 0x528);
PART(Whole, m18, titleSprS4C4, 0x588);

#else
SpriteUvData titleSprites[13] = {
#include "titleSprites.inc"
};

SpriteCellData titleSprS104Cell[1] = {
#include "titleSprS104Cell.inc"
};

SpriteListData titleSprS104List = {
#include "titleSprS104List.inc"
};

SpriteCellData titleSprItemsCell[1] = {
#include "titleSprItemsCell.inc"
};

SpriteListData titleSprItems = {
#include "titleSprItems.inc"
};

SpriteCellData titleSprS1F4Cell[1] = {
#include "titleSprS1F4Cell.inc"
};

SpriteListData titleSprS1F4List = {
#include "titleSprS1F4List.inc"
};

SpriteCellData titleMenuNewGameCell[1] = {
#include "titleMenuNewGameCell.inc"
};

SpriteListData titleMenuNewGame = {
#include "titleMenuNewGame.inc"
};

SpriteCellData titleMenuNewGameDescCell[1] = {
#include "titleMenuNewGameDescCell.inc"
};

SpriteListData titleMenuNewGameDesc = {
#include "titleMenuNewGameDesc.inc"
};

SpriteCellData titleMenuLoadDescCell[1] = {
#include "titleMenuLoadDescCell.inc"
};

SpriteListData titleMenuLoadDesc = {
#include "titleMenuLoadDesc.inc"
};

SpriteCellData titleMenuLoadCell[1] = {
#include "titleMenuLoadCell.inc"
};

SpriteListData titleMenuLoad = {
#include "titleMenuLoad.inc"
};
#endif

SpriteUvData titleSprWarnUv[2] = {
#include "titleSprWarnUv.inc"
};

SpriteCellData titleSprWarnFontCell[1] = {
#include "titleSprWarnFontCell.inc"
};

SpriteListData titleSprWarnFont = {
#include "titleSprWarnFont.inc"
};

SpriteCellData titleSprWarnArqCell[1] = {
#include "titleSprWarnArqCell.inc"
};

SpriteListData titleSprWarnArq = {
#include "titleSprWarnArq.inc"
};

#ifndef VERSION_GEAJ8P
SpriteUvData titleSprU5DC[1] = {
#include "titleSprU5DC.inc"
};

SpriteOneData titleSprS5F0 = {
#include "titleSprS5F0.inc"
};
#endif

SpriteUvData titleSprU640[1] = {
#include "titleSprU640.inc"
};

#ifdef VERSION_GEAJ8P
SpriteCellData titleSprS654Cell[1] = {
#include "titleSprS654Cell.inc"
};

SpriteListData titleSprS654List = {
#include "titleSprS654List.inc"
};
#else
SpriteOneData titleSprS654 = {
#include "titleSprS654.inc"
};
#endif

FlatVtxData titleWarnBackdrop[4] = {
#include "titleWarnBackdrop.inc"
};

TitleLightData titleSkyLight[4] = {
#include "titleSkyLight.inc"
};

void (*titleStates[19])(void) = {
#include "titleStates.inc"
};

#pragma force_active reset
