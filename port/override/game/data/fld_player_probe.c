/* override-of: src/game/data/fld_player_probe.c blob 45bdde2e01e0a5f8e6e9d62c4f2011455d13bcc0 */
/* PC: fld_player_actions.c reaches the texts by their distance from the vector (LBL_OFF), so the two stay one object. */
#include "game/data/field.h"

/* The label NAME inside WHOLE: the code may say it by its name or by its distance from the first one. */
#define PART(type, member, name, at) \
    _Static_assert(__builtin_offsetof(type, member) == at, #name); \
    __asm__(".globl " #name "\n.set " #name ", whole + " #at)

typedef struct Whole {
    VecData m0;
    _Alignas(4) char m1[92];
} Whole;

__attribute__((used)) static const Whole whole = {
    {
#include "fldPlProbeZeroVec.inc"
    },
    {
#include "fldTamaueStrPool.inc"
    },
};

PART(Whole, m0, fldPlProbeZeroVec, 0x0);
PART(Whole, m1, fldTamaueStrPool, 0xC);
