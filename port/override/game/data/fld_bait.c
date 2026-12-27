/* override-of: src/game/data/fld_bait.c blob 03e9ca00eeb01a8b5341c88721d40a7f1d5b3b2f */
/* PC: fld_act_bait.c copies the five tables out of one record that starts at esaVibTbl, so they stay one object. */
#include "game/data/field.h"

/* The label NAME inside WHOLE: the code may say it by its name or by its distance from the first one. */
#define PART(type, member, name, at) \
    _Static_assert(__builtin_offsetof(type, member) == at, #name); \
    __asm__(".globl " #name "\n.set " #name ", whole + " #at)

typedef struct Whole {
    _Alignas(4) s16 m0[15];
    _Alignas(4) SpriteFrameData m1[15];
    _Alignas(4) s16 m2[5];
    _Alignas(4) s16 m3[5];
    _Alignas(4) s16 m4[5];
} Whole;

__attribute__((used)) static const Whole whole = {
    {
#include "esaVibTbl.inc"
    },
    {
#include "esaVibFrameTbl.inc"
    },
    {
#include "esaVibDuration.inc"
    },
    {
#include "esaVibPeriod.inc"
    },
    {
#include "esaVibStrength.inc"
    },
};

PART(Whole, m0, esaVibTbl, 0x0);
PART(Whole, m1, esaVibFrameTbl, 0x20);
PART(Whole, m2, esaVibDuration, 0x14C);
PART(Whole, m3, esaVibPeriod, 0x158);
PART(Whole, m4, esaVibStrength, 0x164);
