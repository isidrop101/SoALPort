/* Widescreen without stretching: Esc > Video > Aspect ratio.
 *
 * The game keeps its 640x480 logic and matrices; only what reaches Aurora changes.
 *   - VIConfigure: Aurora is told the frame buffer is W x 480, W = 480 x ratio (854 at 16:9).  With Aurora's aspect
 *     fit on, the window shows that ratio (black bars only when the window has another shape).
 *   - The game's 640-wide screen sits in the middle of W: every viewport / scissor / EFB copy rect moves right by
 *     off = (W - 640) / 2, so 2D, sub-viewports and render-to-texture stay 4:3 and unstretched (pillarbox).
 *   - A viewport (or scissor) spanning the whole 640 is widened to the whole W, and row 0 of the projection is divided
 *     by k = W / 640 while it is active: a perspective view sees more at the sides (Hor+), an orthographic one keeps
 *     the 640 pixels in the middle.  A 3D point and the 2D the game places on it with its own 4:3 maths (cursors,
 *     damage numbers) still meet, since both land at x_ndc / k.
 *   - 2D primitives are judged whole (GXBegin..GXEnd buffered): one spanning the whole 640 that is untextured (fades,
 *     flashes, cutscene bars, the z clear) or samples a wide EFB copy (below) is widened to W; everything else (menus,
 *     text, HUD) is clipped to the middle 640 like the 4:3 screen edge does, and textured 2D is never stretched.
 *   - EFB copies: a full-width source copies the whole W (emit_copy), so a full-screen effect that draws the copy back
 *     (the field's depth composite, blur) covers the sides too.
 * SOA_ASPECT=16:9 | 2.37 | window | stretch picks the mode for a run, over the saved setting.
 * SOA_WIDE_TRACE=<pad frame>[-<last frame>] logs that frame's primitives, EFB copies and texture loads (finding a pass left 4:3). */
#include <dolphin/gx.h>
#include <dolphin/mtx.h>
#include <dolphin/vi.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern GXRenderModeObj GXNtsc480IntDf; /* Aurora GXFrameBuffer.cpp */
void __real_VIConfigure(const GXRenderModeObj* rm);
void __real_GXSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz);
void __real_GXSetScissor(u32 left, u32 top, u32 wd, u32 ht);
void __real_GXSetTexCopySrc(u16 left, u16 top, u16 wd, u16 ht);
void __real_GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap);
void __real_GXSetProjection(const f32 mtx[4][4], GXProjectionType type);
void __real_GXLoadPosMtxImm(const f32 mtx[3][4], u32 id);
void __real_GXSetCurrentMtx(u32 id);
void __real_GXSetVtxDesc(GXAttr attr, GXAttrType type);
void __real_GXClearVtxDesc(void);
void __real_GXPosition3f32(f32 x, f32 y, f32 z);
void __real_GXPosition2f32(f32 x, f32 y);
void __real_GXBegin(GXPrimitive type, GXVtxFmt fmt, u16 n);
void __real_GXCopyTex(void* dest, GXBool clear);
void __real_GXLoadTexObj(GXTexObj* obj, GXTexMapID id);
void __real_GXSetTevOrder(GXTevStageID stage, GXTexCoordID coord, GXTexMapID map, GXChannelID color);
void __real_GXSetNumTevStages(u8 n);
unsigned soa_pad_frame(void); /* pad_input.c */

static GXRenderModeObj s_rm;  /* the game's last render mode (640 x 480) */
static int s_have_rm;
static int s_w0 = 640;        /* the game's frame buffer width */
static int s_off;             /* (W - 640) / 2, 0 = off */
static float s_k = 1.0f;      /* W / 640 */
static float s_ratio;         /* the ratio asked for, 0 = 4:3 */
static int s_fill;            /* Aurora's aspect fit is off: the picture fills the window (stretched) */

static struct { f32 l, t, w, h, n, f; } s_vp;
static int s_vp_set, s_vp_wide;
static struct { u32 l, t, w, h; } s_sc;
static int s_sc_set;
/* EFB copies: a full-width source copies the whole W (and the destination grows by k), so a full-screen effect that
 * draws the copy back over the screen covers the sides too; the copies' destinations are remembered (s_wide_dst) and
 * a texture map holding one lets textured edge vertices widen as well (s_wide_maps) */
static struct { u16 l, t, w, h; } s_cs;
static struct { u16 w, h; GXTexFmt fmt; GXBool mip; } s_cd;
static int s_cs_set, s_cd_set, s_cs_wide, s_copy_narrow;
static void* s_wide_dst[16];
static u32 s_wide_maps;              /* texture maps holding a wide copy */
static u16 s_map_w[8];               /* the width of the texture in each map */
static u8 s_tev_map[16], s_tev_n = 1; /* GXSetTevOrder's map per stage (0xFF none), GXSetNumTevStages */

/* a wide copy in a map that an active TEV stage samples (a copy left in another map from an earlier pass is not) */
static int wide_copy_sampled(void) {
    if (s_wide_maps == 0) return 0;
    for (int i = 0; i < s_tev_n && i < 16; i++)
        if (s_tev_map[i] < 8 && (s_wide_maps >> s_tev_map[i] & 1)) return 1;
    return 0;
}
/* every map the active TEV stages sample is magnified 4 x or more across a primitive px pixels wide whose texture
 * coordinates span uspan: a soft screen layer, already stretched, so widening it shows no stretch.  Of the script's
 * full-screen effSprite2D quads (-32 to 672) the grey panels and the fog widen; pictures and texts stay 4:3. */
static int soft_maps_only(f32 px, f32 uspan) {
    int any = 0;
    for (int i = 0; i < s_tev_n && i < 16; i++) {
        if (s_tev_map[i] >= 8) continue;
        if (uspan * (f32)s_map_w[s_tev_map[i]] * 4.0f > px) return 0;
        any = 1;
    }
    return any;
}
static void emit_copy(void);
static int trace_now(void);
static f32 s_proj[4][4];
static GXProjectionType s_proj_type;
static int s_proj_set, s_proj_sent_wide = -1, s_stretch;

/* 2D state: the vertex format has a texture coordinate; per matrix slot, a pixel-space 2D matrix (x scale 1,
 * y scale -1, as gfxMtxPixelToClip) and its x translation */
static u32 s_tex_attrs;
static u8 s_pix[10];
static f32 s_pix_tx[10];
static u32 s_cur_mtx;

static void emit_projection(void) {
    if (!s_proj_set) return;
    int wide = s_off > 0 && s_vp_wide && !s_stretch;
    if (!wide) {
        __real_GXSetProjection(s_proj, s_proj_type);
    } else {
        f32 m[4][4];
        memcpy(m, s_proj, sizeof m);
        for (int j = 0; j < 4; j++) m[0][j] /= s_k;
        __real_GXSetProjection(m, s_proj_type);
    }
    s_proj_sent_wide = wide;
}

static void emit_viewport(void) {
    if (!s_vp_set) return;
    int wide = s_off > 0 && fabsf(s_vp.l) < 0.5f && s_vp.w >= (f32)s_w0 - 0.5f;
    if (wide)
        __real_GXSetViewport(s_vp.l, s_vp.t, s_vp.w + 2.0f * s_off, s_vp.h, s_vp.n, s_vp.f);
    else
        __real_GXSetViewport(s_vp.l + (f32)s_off, s_vp.t, s_vp.w, s_vp.h, s_vp.n, s_vp.f);
    s_vp_wide = wide;
    if (s_proj_sent_wide != (s_off > 0 && s_vp_wide && !s_stretch)) emit_projection();
}

static int s_sc_center; /* the scissor last sent is the middle-640 one (2D, set_scissor_center) */
static void emit_scissor(void) {
    if (!s_sc_set) return;
    s_sc_center = 0;
    if (s_off > 0 && s_sc.l == 0 && s_sc.w >= (u32)s_w0)
        __real_GXSetScissor(0, s_sc.t, s_sc.w + 2u * s_off, s_sc.h);
    else
        __real_GXSetScissor(s_sc.l + (u32)s_off, s_sc.t, s_sc.w, s_sc.h);
}

static void emit_vi(void) {
    GXRenderModeObj rm = s_have_rm ? s_rm : GXNtsc480IntDf;
    int w0 = rm.fbWidth, w = w0;
    if (s_ratio > 0.0f) {
        w = (int)lroundf((float)rm.efbHeight * s_ratio);
        if (w < w0) w = w0;
        if ((w - w0) & 1) w++;
    }
    s_w0 = w0;
    s_off = (w - w0) / 2;
    s_k = (float)w / (float)w0;
    rm.fbWidth = (u16)w;
    __real_VIConfigure(&rm);
}

/* ---- API (escmenu.cpp, discovery.cpp) ---- */

/* ratio = width / height of the picture; <= 4:3 (or 0) is the original 4:3 */
void soa_wide_set_ratio(float ratio) {
    if (ratio < 4.0f / 3.0f + 0.001f) ratio = 0.0f;
    if (ratio > 6.0f) ratio = 6.0f;
    if (ratio == s_ratio) return;
    s_ratio = ratio;
    emit_vi();
    emit_viewport();
    emit_scissor();
    emit_projection();
    emit_copy();
}


/* the picture's frame buffer ratio as Aurora sees it (W / 480) */
float soa_wide_fb_ratio(void) { return (float)(s_w0 + 2 * s_off) / (s_have_rm ? (float)s_rm.efbHeight : 480.0f); }

/* 1 while the next full-screen EFB copies must stay the middle 4:3: a capture the game draws back as a 4:3 card
 * (the encounter transition, screenCaptureCopy in src/game/model/mdl_tex_record.c) */
void soa_wide_copy_narrow(int on) {
    s_copy_narrow = on != 0;
    emit_copy();
}

/* 1 while a full-screen draw should cover the whole width (stretched) */
void soa_wide_stretch(int on) {
    s_stretch = on != 0;
    if (s_proj_sent_wide != (s_off > 0 && s_vp_wide && !s_stretch)) emit_projection();
}

/* ---- wraps (port/CMakeLists.txt SOA_PORT_WRAPS) ---- */

void __wrap_VIConfigure(const GXRenderModeObj* rm) {
    if (rm != NULL) {
        s_rm = *rm;
        s_have_rm = 1;
    }
    emit_vi();
}

void __wrap_GXSetViewport(f32 left, f32 top, f32 wd, f32 ht, f32 nearz, f32 farz) {
    s_vp.l = left, s_vp.t = top, s_vp.w = wd, s_vp.h = ht, s_vp.n = nearz, s_vp.f = farz;
    s_vp_set = 1;
    emit_viewport();
}

void __wrap_GXSetScissor(u32 left, u32 top, u32 wd, u32 ht) {
    s_sc.l = left, s_sc.t = top, s_sc.w = wd, s_sc.h = ht;
    s_sc_set = 1;
    emit_scissor();
}

static void emit_copy(void) {
    if (s_cs_set) {
        s_cs_wide = s_off > 0 && s_cs.l == 0 && s_cs.w >= s_w0 && !s_copy_narrow;
        if (s_cs_wide) __real_GXSetTexCopySrc(0, s_cs.t, (u16)(s_cs.w + 2 * s_off), s_cs.h);
        else __real_GXSetTexCopySrc((u16)(s_cs.l + s_off), s_cs.t, s_cs.w, s_cs.h);
    }
    if (s_cd_set) {
        u16 w = s_cs_wide ? (u16)lroundf((float)s_cd.w * s_k) : s_cd.w;
        __real_GXSetTexCopyDst(w, s_cd.h, s_cd.fmt, s_cd.mip);
    }
}

void __wrap_GXSetTexCopySrc(u16 left, u16 top, u16 wd, u16 ht) {
    s_cs.l = left, s_cs.t = top, s_cs.w = wd, s_cs.h = ht;
    s_cs_set = 1;
    emit_copy();
}

void __wrap_GXSetTexCopyDst(u16 wd, u16 ht, GXTexFmt fmt, GXBool mipmap) {
    s_cd.w = wd, s_cd.h = ht, s_cd.fmt = fmt, s_cd.mip = mipmap;
    s_cd_set = 1;
    emit_copy();
}

void __wrap_GXSetProjection(const f32 mtx[4][4], GXProjectionType type) {
    memcpy(s_proj, mtx, sizeof s_proj);
    s_proj_type = type;
    s_proj_set = 1;
    emit_projection();
}

void __wrap_GXLoadPosMtxImm(const f32 mtx[3][4], u32 id) {
    u32 slot = id / 3;
    if (slot < 10) {
        s_pix[slot] = mtx[0][0] == 1.0f && mtx[0][1] == 0.0f && mtx[1][1] == -1.0f && mtx[1][0] == 0.0f;
        s_pix_tx[slot] = mtx[0][3];
    }
    __real_GXLoadPosMtxImm(mtx, id);
}

void __wrap_GXSetCurrentMtx(u32 id) {
    s_cur_mtx = id / 3;
    __real_GXSetCurrentMtx(id);
}

void __wrap_GXSetVtxDesc(GXAttr attr, GXAttrType type) {
    if (attr >= GX_VA_TEX0 && attr <= GX_VA_TEX7) {
        u32 bit = 1u << (attr - GX_VA_TEX0);
        s_tex_attrs = type == GX_NONE ? s_tex_attrs & ~bit : s_tex_attrs | bit;
    }
    __real_GXSetVtxDesc(attr, type);
}

void __wrap_GXClearVtxDesc(void) {
    s_tex_attrs = 0;
    __real_GXClearVtxDesc();
}

void __wrap_GXCopyTex(void* dest, GXBool clear) {
    if (trace_now())
        fprintf(stderr, "soa: wide copytex f%u %p clear=%d wide=%d\n", soa_pad_frame(), dest, clear, s_cs_wide);
    int free_slot = -1, found = -1;
    for (int i = 0; i < 16; i++) {
        if (s_wide_dst[i] == dest) found = i;
        else if (s_wide_dst[i] == NULL && free_slot < 0) free_slot = i;
    }
    if (s_cs_wide && found < 0) s_wide_dst[free_slot >= 0 ? free_slot : 0] = dest;
    if (!s_cs_wide && found >= 0) s_wide_dst[found] = NULL;
    __real_GXCopyTex(dest, clear);
}

void __wrap_GXLoadTexObj(GXTexObj* obj, GXTexMapID id) {
    void* data = GXGetTexObjData(obj);
    if (trace_now())
        fprintf(stderr, "soa: wide loadtex map%d %p %ux%u fmt %d\n", id, data, GXGetTexObjWidth(obj),
                GXGetTexObjHeight(obj), GXGetTexObjFmt(obj));
    if ((u32)id < 8) {
        int wide = 0;
        for (int i = 0; i < 16 && data != NULL; i++) wide |= s_wide_dst[i] == data;
        s_wide_maps = wide ? s_wide_maps | (1u << id) : s_wide_maps & ~(1u << id);
        s_map_w[id] = GXGetTexObjWidth(obj);
    }
    __real_GXLoadTexObj(obj, id);
}

void __wrap_GXSetTevOrder(GXTevStageID stage, GXTexCoordID coord, GXTexMapID map, GXChannelID color) {
    if ((u32)stage < 16) s_tev_map[stage] = (map & 0x100) || (u32)map >= 8 ? 0xFF : (u8)map; /* GX_TEX_DISABLE / NULL */
    __real_GXSetTevOrder(stage, coord, map, color);
}

void __wrap_GXSetNumTevStages(u8 n) {
    s_tev_n = n;
    __real_GXSetNumTevStages(n);
}

/* ---- 2D primitives ----
 * In a wide view an orthographic primitive is held from GXBegin to GXEnd (s_buf), so it can be judged whole:
 *   - it spans the whole 640 (bounding box from x <= 1 to x >= 639 in screen pixels) and is untextured, samples a
 *     wide EFB copy or only textures magnified 4 x or more (a fill, fog): a fade, a flash, a cutscene bar, the z
 *     clear, a full-screen composite -> its edge vertices move out to the W edges and it draws under the wide scissor;
 *   - anything else (menus, text, HUD, a panel parked off screen) draws clipped to the middle 640 (s_sc_center), as the
 *     4:3 screen edge clipped it.  Other textured 2D is never widened (no stretching).
 * Every immediate-mode call the game makes between GXBegin and GXEnd is wrapped (GXPosition3f32 ... GXParam1f32: the
 * list in port/CMakeLists.txt); one that is not would reach Aurora ahead of its GXBegin. */
enum { OP_P3F, OP_P2F, OP_P1X16, OP_N3F, OP_N1X16, OP_C1U32, OP_C1X16, OP_T2F, OP_T2S16, OP_T1X16, OP_PF32, OP_PU32,
       OP_PU16, OP_PU8 };
typedef struct {
    u32 op;
    union {
        f32 f[3];
        u32 u[3];
        s16 h[2];
    } a;
} BufOp;
static BufOp* s_buf;
static u32 s_buf_n, s_buf_cap;
static int s_buffering, s_buf_pix_ok;
static f32 s_buf_minx, s_buf_maxx;
static f32 s_buf_minu, s_buf_maxu; /* the first texture coordinate's s range (GXTexCoord2f32 only; else unknown) */
static int s_buf_u_ok;
static GXPrimitive s_buf_type;
static GXVtxFmt s_buf_fmt;
static u16 s_buf_count;

void __real_GXEnd(void);
void __real_GXPosition1x16(u16 i);
void __real_GXNormal3f32(f32 x, f32 y, f32 z);
void __real_GXNormal1x16(u16 i);
void __real_GXColor1u32(u32 c);
void __real_GXColor1x16(u16 i);
void __real_GXTexCoord2f32(f32 s, f32 t);
void __real_GXTexCoord2s16(s16 s, s16 t);
void __real_GXTexCoord1x16(u16 i);
void __real_GXParam1f32(const f32 x);
void __real_GXParam1u32(const u32 x);
void __real_GXParam1u16(const u16 x);
void __real_GXParam1u8(const u8 x);

static BufOp* buf_push(u32 op) {
    if (s_buf_n == s_buf_cap) {
        u32 cap = s_buf_cap ? s_buf_cap * 2 : 1024;
        BufOp* nb = (BufOp*)realloc(s_buf, cap * sizeof(BufOp));
        if (nb == NULL) abort();
        s_buf = nb;
        s_buf_cap = cap;
    }
    BufOp* o = &s_buf[s_buf_n++];
    o->op = op;
    return o;
}

static void buf_pos(f32 x) {
    if (!s_buf_pix_ok) return;
    f32 sx = x + s_pix_tx[s_cur_mtx] + 0.5f * (f32)s_w0; /* the screen pixel (the ortho is centred) */
    if (sx < s_buf_minx) s_buf_minx = sx;
    if (sx > s_buf_maxx) s_buf_maxx = sx;
}

static int s_sc_dx; /* the HUD shift the middle-640 scissor was sent with */
static void set_scissor_center(int center, int dx) {
    if (!s_sc_set || (center == s_sc_center && (!center || dx == s_sc_dx))) return;
    if (!center) {
        emit_scissor();
        return;
    }
    s32 l = (s32)s_sc.l, r = (s32)(s_sc.l + s_sc.w);
    if (l < 0) l = 0;
    if (r > s_w0) r = s_w0;
    if (r < l) r = l;
    __real_GXSetScissor((u32)(l + s_off + dx), s_sc.t, (u32)(r - l), s_sc.h);
    s_sc_center = 1;
    s_sc_dx = dx;
}

/* ---- HUD at the screen edges (Esc > Video) ----
 * While a HUD piece known to sit at a side draws (s_hud_mode, set around its task or draw function: tasSetTask and the
 * minimap wraps below), its 2D primitives move out by off, so it keeps its distance to the picture's edge instead of to
 * the 4:3 edge.  HUD_COLS spreads the battle's party panels (columns 150 px apart) evenly over the width. */
enum { HUD_NONE, HUD_LEFT, HUD_RIGHT, HUD_COLS, HUD_SHIFT };
static int s_hud_on, s_hud_mode;
static int s_hud_shift; /* HUD_SHIFT: the x shift in pixels (the place-name plate) */
void soa_wide_set_hud_edges(int on) { s_hud_on = on != 0; }
/* how far a right-edge HUD piece moved, in game pixels (discovery.cpp's "??" on the compass) */
int soa_wide_hud_right_dx(void) { return s_hud_on ? s_off : 0; }

static int hud_dx(f32 minx, f32 maxx) {
    if (!s_hud_on || s_hud_mode == HUD_NONE) return 0;
    if (s_hud_mode == HUD_LEFT) return -s_off;
    if (s_hud_mode == HUD_RIGHT) return s_off;
    if (s_hud_mode == HUD_SHIFT) return s_hud_shift;
    int col = (int)floorf((0.5f * (minx + maxx) - 15.0f) / 150.0f);
    if (col < 0) col = 0;
    if (col > 3) col = 3;
    return (int)lroundf((float)s_off * ((float)col * (2.0f / 3.0f) - 1.0f));
}

/* Display lists (the field's map and models: njDlBegin records, gfxLayerFlushAll replays through njDlCall).  While one
 * is recorded, Aurora writes the GX calls into the list, so what the wraps emit then never reaches the GPU: the scissor
 * and projection the GPU really has are the ones from before GXBeginDisplayList.  A replay draws under whatever scissor
 * the last 2D primitive left (the middle 640), so it gets the game's own scissor
 * first, and afterwards the GPU holds whatever the list set. */
static struct { int sc_center, sc_dx, proj_wide; } s_dl_save;
void __real_GXBeginDisplayList(void* list, u32 size);
u32 __real_GXEndDisplayList(void);
void __wrap_GXBeginDisplayList(void* list, u32 size) {
    s_dl_save.sc_center = s_sc_center, s_dl_save.sc_dx = s_sc_dx, s_dl_save.proj_wide = s_proj_sent_wide;
    __real_GXBeginDisplayList(list, size);
}
u32 __wrap_GXEndDisplayList(void) {
    u32 n = __real_GXEndDisplayList();
    s_sc_center = s_dl_save.sc_center, s_sc_dx = s_dl_save.sc_dx, s_proj_sent_wide = s_dl_save.proj_wide;
    if (s_proj_sent_wide != (s_off > 0 && s_vp_wide && !s_stretch)) emit_projection();
    return n;
}
/* around every GXCallDisplayList */
static void wide_call_dl(int after) {
    if (s_off == 0) return;
    if (!after) {
        if (s_sc_center) emit_scissor(); /* the game's scissor (wide when it is full width) */
    } else {
        s_sc_center = 0;
    }
}

extern void __real_GXCallDisplayList(const void* list, u32 nbytes);
void __wrap_GXCallDisplayList(const void* list, u32 nbytes) {
    wide_call_dl(0);
    __real_GXCallDisplayList(list, nbytes);
    wide_call_dl(1);
}

/* SOA_WIDE_TRACE=<pad frame>: log every primitive of that frame (projection, viewport, textured, matrix, the 2D span) */
static int s_trace = -2, s_trace_end;
static int trace_now(void) {
    if (s_trace == -2) {
        const char* e = getenv("SOA_WIDE_TRACE");
        s_trace = e ? atoi(e) : -1;
        s_trace_end = s_trace;
        if (e != NULL && strchr(e, '-') != NULL) s_trace_end = atoi(strchr(e, '-') + 1); /* "<first>-<last>" */
    }
    return s_trace >= 0 && soa_pad_frame() >= (unsigned)s_trace && soa_pad_frame() <= (unsigned)s_trace_end;
}

void __wrap_GXBegin(GXPrimitive type, GXVtxFmt fmt, u16 n) {
    if (trace_now())
        fprintf(stderr, "soa: wide prim %02x n=%u %s vpwide=%d vp=%.0f,%.0f,%.0f,%.0f tex=%x mtx=%u pix=%d tx=%.1f\n", type, n,
                s_proj_type == GX_ORTHOGRAPHIC ? "ortho" : "persp", s_vp_wide, s_vp.l, s_vp.t, s_vp.w, s_vp.h, s_tex_attrs,
                s_cur_mtx, s_cur_mtx < 10 ? s_pix[s_cur_mtx] : -1, s_cur_mtx < 10 ? s_pix_tx[s_cur_mtx] : 0.0f);
    if (s_off > 0 && s_vp_wide && s_proj_type == GX_ORTHOGRAPHIC && !s_stretch) {
        s_buffering = 1;
        s_buf_n = 0;
        s_buf_type = type, s_buf_fmt = fmt, s_buf_count = n;
        s_buf_pix_ok = s_cur_mtx < 10 && s_pix[s_cur_mtx] && fabsf(s_proj[0][3]) <= 1e-4f;
        s_buf_minx = 1e30f, s_buf_maxx = -1e30f;
        s_buf_minu = 1e30f, s_buf_maxu = -1e30f, s_buf_u_ok = 1;
        return;
    }
    set_scissor_center(0, 0);
    __real_GXBegin(type, fmt, n);
}

/* Full-screen script sprites (effSprite2DDraw, s_spr2d) that stay 4:3 (event pictures on a black surround, texts)
 * draw their overscan (the game's quads run -32..672) and then each side
 * once more from the quad's edge out to the W edge with every texture coordinate at that edge's s: the picture's
 * outer column, so a black surround fills the sides black and a transparent one adds nothing; the picture itself is
 * not stretched.  Only a plain quad (every vertex on its left or right edge, one s per edge) is extended. */
static int s_spr2d;
static int s_in_effrender; /* inside fldAct_effRender (the screen-effect task) */
static int s_wave;         /* inside effWaveDraw: the strip's columns are placed over the whole W (end of the file) */
enum { REPLAY_MAIN, REPLAY_LEFT, REPLAY_RIGHT };
static void buf_replay(int mode, f32 tx, int dx, int full, f32 ul, f32 ur) {
    int left = 0; /* the side of the last vertex position (REPLAY_LEFT / _RIGHT) */
    __real_GXBegin(s_buf_type, s_buf_fmt, s_buf_count);
    for (u32 i = 0; i < s_buf_n; i++) {
        BufOp* o = &s_buf[i];
        switch (o->op) {
        case OP_P3F:
        case OP_P2F: {
            f32 x = o->a.f[0] + (f32)dx;
            f32 sx = x + tx;
            left = sx <= s_buf_minx + 0.5f;
            if (full && s_wave) {
                x = sx * s_k - (f32)s_off - tx; /* every column of the strip: the capture's u follows x (see effWaveDraw below) */
            } else if (full) {
                if (sx <= 1.0f) x -= (f32)s_off;
                else if (sx >= (f32)s_w0 - 1.0f) x += (f32)s_off;
            } else if (mode == REPLAY_LEFT) {
                x = (left ? -(f32)s_off : s_buf_minx) - tx;
            } else if (mode == REPLAY_RIGHT) {
                x = (left ? s_buf_maxx : (f32)(s_w0 + s_off)) - tx;
            }
            if (o->op == OP_P3F) __real_GXPosition3f32(x, o->a.f[1], o->a.f[2]);
            else __real_GXPosition2f32(x, o->a.f[1]);
            break;
        }
        case OP_P1X16: __real_GXPosition1x16((u16)o->a.u[0]); break;
        case OP_N3F: __real_GXNormal3f32(o->a.f[0], o->a.f[1], o->a.f[2]); break;
        case OP_N1X16: __real_GXNormal1x16((u16)o->a.u[0]); break;
        case OP_C1U32: __real_GXColor1u32(o->a.u[0]); break;
        case OP_C1X16: __real_GXColor1x16((u16)o->a.u[0]); break;
        case OP_T2F:
            __real_GXTexCoord2f32(mode == REPLAY_LEFT ? ul : mode == REPLAY_RIGHT ? ur : o->a.f[0], o->a.f[1]);
            break;
        case OP_T2S16: __real_GXTexCoord2s16(o->a.h[0], o->a.h[1]); break;
        case OP_T1X16: __real_GXTexCoord1x16((u16)o->a.u[0]); break;
        case OP_PF32: __real_GXParam1f32(o->a.f[0]); break;
        case OP_PU32: __real_GXParam1u32(o->a.u[0]); break;
        case OP_PU16: __real_GXParam1u16((u16)o->a.u[0]); break;
        case OP_PU8: __real_GXParam1u8((u8)o->a.u[0]); break;
        }
    }
    __real_GXEnd();
}

/* the buffered primitive is a plain quad: every position on the left or right edge of its span, one s per edge
 * (*ul / *ur; a texture coordinate follows its vertex's position) */
static int buf_edge_quad(f32 tx, f32* ul, f32* ur) {
    int side = -1, have_l = 0, have_r = 0;
    for (u32 i = 0; i < s_buf_n; i++) {
        BufOp* o = &s_buf[i];
        if (o->op == OP_P3F || o->op == OP_P2F) {
            f32 sx = o->a.f[0] + tx;
            if (sx <= s_buf_minx + 0.5f) side = 0;
            else if (sx >= s_buf_maxx - 0.5f) side = 1;
            else return 0;
        } else if (o->op == OP_T2F && side >= 0) {
            f32* u = side == 0 ? ul : ur;
            int* have = side == 0 ? &have_l : &have_r;
            if (*have && fabsf(*u - o->a.f[0]) > 1e-4f) return 0;
            *u = o->a.f[0], *have = 1;
        }
    }
    return have_l && have_r;
}

void __wrap_GXEnd(void) {
    if (!s_buffering) {
        __real_GXEnd();
        return;
    }
    s_buffering = 0;
    int span = s_buf_pix_ok && s_buf_minx <= 1.0f && s_buf_maxx >= (f32)s_w0 - 1.0f;
    int full = span && (s_tex_attrs == 0 || wide_copy_sampled() ||
                        (s_buf_u_ok && s_buf_maxu >= s_buf_minu &&
                         soft_maps_only(s_buf_maxx - s_buf_minx, s_buf_maxu - s_buf_minu)));
    int dx = !full && s_buf_pix_ok ? hud_dx(s_buf_minx, s_buf_maxx) : 0;
    f32 tx = s_buf_pix_ok ? s_pix_tx[s_cur_mtx] + 0.5f * (f32)s_w0 : 0.0f;
    f32 ul = 0.0f, ur = 0.0f;
    int edge = !full && span && s_spr2d && s_tex_attrs != 0 && dx == 0 && buf_edge_quad(tx, &ul, &ur);
    if (trace_now())
        fprintf(stderr, "soa: wide   2D span %.1f..%.1f -> %s hud %d\n", s_buf_minx, s_buf_maxx,
                full ? "wide" : edge ? "4:3 + edges" : "4:3", dx);
    set_scissor_center(!full && !edge, dx);
    buf_replay(REPLAY_MAIN, tx, dx, full, 0.0f, 0.0f);
    if (edge) {
        buf_replay(REPLAY_LEFT, tx, 0, 0, ul, ur);
        buf_replay(REPLAY_RIGHT, tx, 0, 0, ul, ur);
    }
}

void __wrap_GXPosition3f32(f32 x, f32 y, f32 z) {
    if (!s_buffering) {
        __real_GXPosition3f32(x, y, z);
        return;
    }
    BufOp* o = buf_push(OP_P3F);
    o->a.f[0] = x, o->a.f[1] = y, o->a.f[2] = z;
    buf_pos(x);
}
void __wrap_GXPosition2f32(f32 x, f32 y) {
    if (!s_buffering) {
        __real_GXPosition2f32(x, y);
        return;
    }
    BufOp* o = buf_push(OP_P2F);
    o->a.f[0] = x, o->a.f[1] = y;
    buf_pos(x);
}
#define BUF_WRAP1(name, OP, T, field)                                                                                   \
    void __wrap_##name(T v) {                                                                                          \
        if (!s_buffering) {                                                                                            \
            __real_##name(v);                                                                                          \
            return;                                                                                                    \
        }                                                                                                              \
        buf_push(OP)->a.field[0] = v;                                                                                  \
    }
BUF_WRAP1(GXPosition1x16, OP_P1X16, u16, u)
BUF_WRAP1(GXNormal1x16, OP_N1X16, u16, u)
BUF_WRAP1(GXColor1u32, OP_C1U32, u32, u)
BUF_WRAP1(GXColor1x16, OP_C1X16, u16, u)
BUF_WRAP1(GXTexCoord1x16, OP_T1X16, u16, u)
BUF_WRAP1(GXParam1f32, OP_PF32, const f32, f)
BUF_WRAP1(GXParam1u32, OP_PU32, const u32, u)
BUF_WRAP1(GXParam1u16, OP_PU16, const u16, u)
BUF_WRAP1(GXParam1u8, OP_PU8, const u8, u)
#undef BUF_WRAP1
void __wrap_GXNormal3f32(f32 x, f32 y, f32 z) {
    if (!s_buffering) {
        __real_GXNormal3f32(x, y, z);
        return;
    }
    BufOp* o = buf_push(OP_N3F);
    o->a.f[0] = x, o->a.f[1] = y, o->a.f[2] = z;
}
void __wrap_GXTexCoord2f32(f32 s_, f32 t) {
    if (!s_buffering) {
        __real_GXTexCoord2f32(s_, t);
        return;
    }
    BufOp* o = buf_push(OP_T2F);
    o->a.f[0] = s_, o->a.f[1] = t;
    if (s_ < s_buf_minu) s_buf_minu = s_;
    if (s_ > s_buf_maxu) s_buf_maxu = s_;
}
void __wrap_GXTexCoord2s16(s16 s_, s16 t) {
    if (!s_buffering) {
        __real_GXTexCoord2s16(s_, t);
        return;
    }
    BufOp* o = buf_push(OP_T2S16);
    o->a.h[0] = s_, o->a.h[1] = t;
    s_buf_u_ok = 0;
}

/* The chunk-model frustum reject (njCnkClipModel.c) tests the side planes sysFrustum[2] (639 - cx) and [3] (-cx):
 * widened by (k - 1) x 320 for the call only, or models pop in at the 4:3 edges.  The two values also build
 * gfxMtxFrustum, so they are never left changed.  Particle and smoke tests against a literal 640 (eff_particle.c
 * EFF_ON_SCREEN, eff_render.c effGrumDraw ...) still cull at the 4:3 edges. */
extern f32 sysFrustum[6];
extern f32 sysViewport[12];
struct NJS_CNK_MODEL;
s32 __real_njCnkClipModel(struct NJS_CNK_MODEL* model);
s32 __wrap_njCnkClipModel(struct NJS_CNK_MODEL* model) {
    if (s_off == 0 || !s_vp_wide) return __real_njCnkClipModel(model);
    f32 r = sysFrustum[2], l = sysFrustum[3], d = (s_k - 1.0f) * 0.5f * sysViewport[10];
    sysFrustum[2] = r + d;
    sysFrustum[3] = l - d;
    s32 out = __real_njCnkClipModel(model);
    sysFrustum[2] = r;
    sysFrustum[3] = l;
    return out;
}

/* Esc > Video "Stretch 4:3 to the window": Aurora's aspect fit off (escmenu.cpp sets both) */
void soa_wide_set_fill(int on) { s_fill = on != 0; }

/* The 640x480 game picture inside a window of win_w x win_h (ImGui overlays: discovery.cpp) */
void soa_wide_game_rect(float win_w, float win_h, float* x, float* y, float* w, float* h) {
    if (s_fill || win_w <= 0.0f || win_h <= 0.0f) {
        *x = 0.0f, *y = 0.0f, *w = win_w, *h = win_h;
        return;
    }
    float fr = soa_wide_fb_ratio(), pw = win_w, ph = win_h;
    if (win_w / win_h > fr) pw = win_h * fr;
    else ph = win_w / fr;
    *h = ph;
    *w = ph * (float)s_w0 / (s_have_rm ? (float)s_rm.efbHeight : 480.0f);
    *x = (win_w - *w) * 0.5f;
    *y = (win_h - ph) * 0.5f;
}

/* The HUD pieces anchored to a side (not the battle's item / skill list, btlCmdListTask: its names are drawn later by
 * the text layer, so the frame would move without them; it stays in the middle).  Battle HUD tasks are registered with tasSetTask from their own TU (no wrap can
 * reach the task function), so the registration swaps in a trampoline that sets the mode around the real task; the
 * field minimap actor fldAct_kmap is reached through the field actor table (another TU), so it is wrapped. */
typedef void (*SoaTaskFn)(void*);
void* __real_tasSetTask(void* parent, SoaTaskFn fn);
void btlRingMenuTask(void*);
void btlPartyPanelTask(void*);
void fldAltimMain(void*);
void fldCompassMain(void*);

/* Text is only queued while a HUD piece draws (sysTextPrintf & co.); sysTextFlush draws the queue later, one
 * sysTextDrawNode per string.  The strings queued inside a HUD scope are tagged with its mode (and shift), and
 * drawn with it, so a label moves with its frame. */
typedef struct SysText { /* include/game/gfx/sys_text.h (not on this library's include path): the queue link */
    u8 attr[0x28];
    s32 keepPos;
    struct SysText* next;
} SysText;
extern s32 sysTextCount;
extern SysText* sysTextHead;
extern SysText* sysTextTail;
typedef struct { SysText* tail; s32 count; } TextMark;
static struct { SysText* t; s16 mode, shift; } s_text_tag[64];
static int s_text_tag_n;

static TextMark text_mark(void) {
    TextMark m = {sysTextTail, sysTextCount};
    return m;
}
static void text_tag_since(TextMark m, int mode, int shift) {
    if (s_off == 0 || !s_hud_on || sysTextCount <= m.count || mode == HUD_NONE) return;
    SysText* t = m.count > 0 ? m.tail->next : sysTextHead;
    for (; t != NULL && s_text_tag_n < 64; t = t == sysTextTail ? NULL : t->next) {
        s_text_tag[s_text_tag_n].t = t;
        s_text_tag[s_text_tag_n].mode = (s16)mode;
        s_text_tag[s_text_tag_n].shift = (s16)shift;
        s_text_tag_n++;
    }
}
void __real_sysTextFlush(void);
void __wrap_sysTextFlush(void) {
    __real_sysTextFlush();
    s_text_tag_n = 0;
}
void __real_sysTextDrawNode(SysText* t);
void __wrap_sysTextDrawNode(SysText* t) {
    for (int i = 0; i < s_text_tag_n; i++) {
        if (s_text_tag[i].t != t) continue;
        int m = s_hud_mode, sh = s_hud_shift;
        s_hud_mode = s_text_tag[i].mode, s_hud_shift = s_text_tag[i].shift;
        __real_sysTextDrawNode(t);
        s_hud_mode = m, s_hud_shift = sh;
        return;
    }
    __real_sysTextDrawNode(t);
}

/* the world map's altimeter (fldAltimTask) at the left edge, the compass (fldCompassTask) at the right */
#define HUD_TASK(name, mode)                                                                                           \
    static void hud_##name(void* task) {                                                                               \
        int m = s_hud_mode;                                                                                            \
        TextMark tm = text_mark();                                                                                     \
        s_hud_mode = mode;                                                                                             \
        name(task);                                                                                                    \
        s_hud_mode = m;                                                                                                \
        text_tag_since(tm, mode, 0);                                                                                   \
    }
HUD_TASK(btlRingMenuTask, HUD_LEFT)
HUD_TASK(btlPartyPanelTask, HUD_COLS)
HUD_TASK(fldAltimMain, HUD_LEFT)
HUD_TASK(fldCompassMain, HUD_RIGHT)
#undef HUD_TASK

void* __wrap_tasSetTask(void* parent, SoaTaskFn fn) {
    if (fn == btlRingMenuTask) fn = hud_btlRingMenuTask;
    else if (fn == btlPartyPanelTask) fn = hud_btlPartyPanelTask;
    else if (fn == fldAltimMain) fn = hud_fldAltimMain;
    else if (fn == fldCompassMain) fn = hud_fldCompassMain;
    return __real_tasSetTask(parent, fn);
}

/* The place-name plate (fldPlaceNameUpdate from fldAct_fldName) follows its place's projected x
 * (fldPlaceNameFade: x - 104, clamped to 0..430, so it stays on the 4:3 screen).  The wide clamp is -off..430 + off:
 * the plate and its text (queued, tagged) shift by the difference, and follow a place into the side areas. */
#define PLATE_DX 104.0f    /* the plate's x is the place's x - 104 (literals of fld_map_place_name.c) */
#define PLATE_MAX_X 430.0f /* its highest x */
static int s_plate;
void __real_XformProject(f32 (*m)[4], const Vec* src, Vec* dst);
void __wrap_XformProject(f32 (*m)[4], const Vec* src, Vec* dst) {
    __real_XformProject(m, src, dst);
    if (!s_plate) return;
    f32 raw = dst->x - PLATE_DX, hi = PLATE_MAX_X;
    f32 c = raw < 0.0f ? 0.0f : raw > hi ? hi : raw;
    f32 w = raw < (f32)-s_off ? (f32)-s_off : raw > hi + (f32)s_off ? hi + (f32)s_off : raw;
    s_hud_shift = (int)lroundf(w - c);
}
s32 __real_fldPlaceNameUpdate(void* obj);
s32 __wrap_fldPlaceNameUpdate(void* obj) {
    if (s_off == 0 || !s_hud_on) return __real_fldPlaceNameUpdate(obj);
    int m = s_hud_mode, sh = s_hud_shift;
    TextMark tm = text_mark();
    s_plate = 1;
    s_hud_mode = HUD_SHIFT;
    s_hud_shift = 0;
    s32 r = __real_fldPlaceNameUpdate(obj);
    int shift = s_hud_shift;
    if (trace_now()) fprintf(stderr, "soa: wide plate shift %d\n", shift);
    s_plate = 0;
    s_hud_mode = m, s_hud_shift = sh;
    text_tag_since(tm, HUD_SHIFT, shift);
    return r;
}

/* The field's screen filter (fldAct_fldSfilter: the world map's sand / haze layer, a 482-vertex textured strip over
 * the whole 640) is a soft overlay: stretched over the whole width, or the sides stay clear. */
struct EffSpr2D;
void __real_effSprite2DDraw(struct EffSpr2D* sp, s32 tri, s32 flag, s32 mode, f32 z);
void __wrap_effSprite2DDraw(struct EffSpr2D* sp, s32 tri, s32 flag, s32 mode, f32 z) {
    s_spr2d = 1;
    __real_effSprite2DDraw(sp, tri, flag, mode, z);
    s_spr2d = 0;
}

void __real_fldAct_fldSfilter(void* task);
void __wrap_fldAct_fldSfilter(void* task) {
    if (s_off == 0) {
        __real_fldAct_fldSfilter(task);
        return;
    }
    soa_wide_stretch(1);
    __real_fldAct_fldSfilter(task);
    soa_wide_stretch(0);
}

/* The field minimap: the whole actor draws on the right edge.  fldAct_kmap is reached through the
 * field actor table (another file), so its wrap holds; it also moves the fldKmapSetMark marker quad, which is drawn
 * in minimap coordinates (fldKmapProject) and so belongs with the map. */
void __real_fldAct_kmap(void* task);
void __wrap_fldAct_kmap(void* task) {
    int m = s_hud_mode;
    s_hud_mode = HUD_RIGHT;
    __real_fldAct_kmap(task);
    s_hud_mode = m;
}

/* The underwater / shimmer screen wave (scptScreenWave types 0-3, B046).  fldAct_effRender's
 * display-list pass takes a screen capture (screenCaptureCopy) and effWaveDraw redraws it as a strip of columns (or rows)
 * over the 640x480 screen, its u following the column's x (u = x / 1024) or, for the rows, running 0..0.625 along each row.
 * A 4:3 capture would leave the sides without the effect, so the capture of that pass is the whole W
 * (soa_wide_wave_capture, asked by screenCaptureCopy) and the strip is laid out over the whole W: every column x -> x * k - off,
 * so the capture's u (0.625 = the whole texture after the port's 1.6 x correction) still lands where it was copied from.
 * Only the wave's own pass: the zoom / grid passes (pass 1) and the encounter capture keep the 4:3 capture, since the
 * grid's cells are single quads that cannot span the width; effWave.vtx is NULL for them (effScreenFxStart frees it). */
extern struct { void* vtx; } effWave;
void __real_fldAct_effRender(void* task);
void __wrap_fldAct_effRender(void* task) {
    s_in_effrender = 1;
    __real_fldAct_effRender(task);
    s_in_effrender = 0;
}
void __real_effWaveDraw(void);
void __wrap_effWaveDraw(void) {
    s_wave = 1;
    __real_effWaveDraw();
    s_wave = 0;
}
int soa_wide_wave_capture(void) { return s_off > 0 && s_in_effrender && effWave.vtx != NULL; }
