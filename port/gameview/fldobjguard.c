/* PC-only (B034): a guard on the object-id lookup through the registry's files.
 * Leaving an area can crash: the player's teardown looks up an object by its id (scptTskFreeObj -> fldObjGetTaskByNo), and the
 * record pointer of a file in fldObjRegList is invalid.  Why is not known.
 * --wrap=fldObjFindNoInFile: a file whose header is not a placement file's (count 1..0x4000, the records right after the
 * header) is skipped as "not found" and logged once with its registry node, so the log names the file.  A good file is searched
 * by the game's own code. */
#include "game/field/object/fld_obj_registry.h"
#include <stdint.h>
#include <stdio.h>

s32 __real_fldObjFindNoInFile(u32 id, FldObjFile* file, FldObjFind* out);

static int file_ok(FldObjFile* file) {
    uintptr_t f = (uintptr_t)file, r = (uintptr_t)NJP(FldObjRec, file->recs);
    return file->count > 0 && file->count <= 0x4000 && r >= f + sizeof(FldObjFile) && r <= f + 0x40;
}

s32 __wrap_fldObjFindNoInFile(u32 id, FldObjFile* file, FldObjFind* out) {
    static int s_logged;
    if (file != NULL && !file_ok(file)) {
        if (s_logged++ < 8) {
            FldObjReg* r = FldObjFindByFile(file);
            fprintf(stderr,
                    "soa: B034 fldObjFindNoInFile(%u): bad file %p (count %d, recs %p) reg %p id %d load %u keep %d "
                    "name '%.32s' -- skipped\n",
                    id, (void*)file, file->count, (void*)NJP(FldObjRec, file->recs), (void*)r, r ? r->id : -1,
                    r ? r->load : 0, r ? r->keep : 0, r ? r->name : "");
        }
        out->file = NULL;
        out->rec = NULL;
        out->obj = NULL;
        return 0;
    }
    return __real_fldObjFindNoInFile(id, file, out);
}
