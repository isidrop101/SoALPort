/* override-of: src/game/data/fld_cloud_model.c blob 1c8c2f3d14181a0defe0f6cdf47efa0347b41bf6 */
/* PC: the model and the object keep 32-bit pointer slots (NJPTR), which the host cannot fill at compile time: their rows go into a copy
 * with real pointers, and a constructor stores the handles. */
#include "game/data/misc.h"

u16 fldCloudPlist[4790] = {
#include "fldCloudPlist.inc"
};

CloudVertexListData fldCloudVlist = {
#include "fldCloudVlist.inc"
};

static const struct {
    CloudVertexListData* vlist;
    u16* plist;
    f32 center[3];
    f32 r;
} cloudModel = {
#include "fldCloudModel.inc"
};

NjCnkModelData fldCloudModel;

static const struct {
    u32 evalflags;
    NjCnkModelData* model;
    f32 pos[3];
    s32 ang[3];
    f32 scl[3];
    void* child;
    void* sibling;
    f32 re;
} cloudObj = {
#include "fldMovCloudObj.inc"
};

NjObjectData fldMovCloudObj;

__attribute__((constructor)) static void cloudObjInit(void) {
    s32 i;

    fldCloudModel.vlist = cloudModel.vlist;
    fldCloudModel.plist = cloudModel.plist;
    fldCloudModel.r = cloudModel.r;
    fldMovCloudObj.evalflags = cloudObj.evalflags;
    fldMovCloudObj.model = cloudObj.model;
    fldMovCloudObj.child = cloudObj.child;
    fldMovCloudObj.sibling = cloudObj.sibling;
    fldMovCloudObj.re = cloudObj.re;
    for (i = 0; i < 3; i++) {
        fldCloudModel.center[i] = cloudModel.center[i];
        fldMovCloudObj.pos[i] = cloudObj.pos[i];
        fldMovCloudObj.ang[i] = cloudObj.ang[i];
        fldMovCloudObj.scl[i] = cloudObj.scl[i];
    }
}
