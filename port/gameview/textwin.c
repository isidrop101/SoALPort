/* PC-only: keeps the hook on the message window's wait step reachable.
 *
 * fldTextTask calls fldTextStepWait inside one file, src/game/field/fld_text.c, and GNU ld's --wrap only rewrites calls from
 * other files.  sdk/fasttext.c (messages that advance by themselves in fast mode) would not be called.
 *
 * fldTextOpen is called from another file, so it is wrapped instead: the window task it creates gets soa_fldTextTask as its
 * function.  That runs step 4 through the wrap, as the game does it (`task->state = fldTextStepWait(ctx)`, then
 * `fldTextStep = task->state`), and every other step through the game's fldTextTask.
 *
 * wrapcheck: routed fldTextStepWait */
#include "game/field/object/fld_obj.h"
#include "game/field/fld_text.h"

FldTask* __real_fldTextOpen(void);
void fldTextTask(FldTask* task);
extern s16 fldTextStep;

s32 __wrap_fldTextStepWait(void* ctx);           /* sdk/fasttext.c */

static void soa_fldTextTask(FldTask* task) {
    FldTextCtx* ctx = (FldTextCtx*)task->work;

    switch (task->state) {
    case 4:
        task->state = __wrap_fldTextStepWait(ctx);
        break;
    default:
        fldTextTask(task);
        return;
    }
    fldTextStep = task->state;
}

FldTask* __wrap_fldTextOpen(void) {
    FldTask* t = __real_fldTextOpen();

    if (t != NULL && t->hdr_fn == (void (*)(void*))fldTextTask) {
        t->hdr_fn = (void (*)(void*))soa_fldTextTask;
    }
    return t;
}
