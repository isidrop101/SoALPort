/* Discoveries (PC only): a compass "??" that points at them.
 * The game spins the compass only while the ship is INSIDE a discovery's box (fldHakkenSkyFlags bit 0
 * -> fldCompassSetCommand(9)).  This draws a "??" sprite (qq_texture) on the compass ring pointing at the nearest discovery
 * not found yet, from up to the range set in Esc > Tracker, the way the enemy-ship "!!" points (fld_act_manship.c: angle
 * = angY - atan2(dx, dz) + 0x4000 BAMS, the 24 x 24 icon's corner at (557, 373) + 56 * (cos, sin) on the 640x480 screen,
 * fldCompassDraw).  It blinks faster as the ship gets closer; a small arrow says "go up / down" when the ship is
 * over or under it.  Hidden while the compass already spins.
 * The discoveries are read live: --wrap on their three act functions (fldAct_fldHakken / fldAct_fldHakken2 /
 * fldAct_fldManshipD, called through the object class table) snapshots each live one (port/gameview/discview.c reads
 * the game structures), so moving ones are covered.  A discovery whose flag 0xB54 + i is set is skipped, and so is
 * one that the story has not opened yet (soa_tracker_disc_open; the table needs SOAL_TOOLS).
 * The counts and the list in the tracker box are in tracker.cpp.
 * SOA_DISC_RANGE=<units> forces the range, SOA_DISC_LOG=1 logs the nearest one once a second. */
#include <aurora/aurora.h>
#include <aurora/imgui.h>

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>

#include "gamestate.h"
#include "tracker.h"

namespace aurora::window {
AuroraWindowSize get_window_size();
}

extern "C" {
typedef struct SoaDiscSnap {
    float x, y, z;
    float w, h;
    int idx;
    int kind;
} SoaDiscSnap;
int soa_gv_task_state(void* task);
void soa_wide_game_rect(float win_w, float win_h, float* x, float* y, float* w, float* h); /* widescreen.c */
int soa_wide_hud_right_dx(void);                                                          /* widescreen.c */
int soa_gv_disc_snap(void* task, int kind, SoaDiscSnap* out);
int soa_gv_player(float* xyz, int* angY);
unsigned soa_pad_frame(void);
int soa_tracker_disc_open(int idx); /* tracker.cpp */
extern unsigned gGameFlags[];
extern int fldHakkenSkyFlags;

void __real_fldAct_fldHakken(void* task);
void __real_fldAct_fldHakken2(void* task);
void __real_fldAct_fldManshipD(void* task);
}

namespace {

struct Live {
    void* task;
    unsigned stamp;
    SoaDiscSnap s;
};
constexpr int k_live = 96;
Live s_live[k_live];

bool found(int idx) {
    int f = 0xB54 + idx;
    return (gGameFlags[f >> 5] & (1u << (f & 31))) != 0;
}

void snap(void* task, int kind) {
    SoaDiscSnap s;
    if (!soa_gv_disc_snap(task, kind, &s)) return;
    unsigned now = soa_pad_frame();
    int slot = -1, oldest = 0;
    for (int i = 0; i < k_live; i++) {
        if (s_live[i].task == task) {
            slot = i;
            break;
        }
        if (s_live[i].stamp < s_live[oldest].stamp) oldest = i;
    }
    if (slot < 0) slot = oldest;
    s_live[slot] = Live{task, now, s};
}

/* the 640x480 game screen inside the ImGui viewport: stretched, or 4:3 in the middle of the picture (pillarboxed when
 * the aspect ratio is wide, widescreen.c) */
ImVec2 game_to_screen(float gx, float gy, float* scale) {
    const ImGuiViewport* vp = ImGui::GetMainViewport();
    float rx, ry, rw, rh;
    soa_wide_game_rect(vp->Size.x, vp->Size.y, &rx, &ry, &rw, &rh);
    rx += vp->Pos.x;
    ry += vp->Pos.y;
    *scale = rh / 480.0f;
    return ImVec2(rx + gx * rw / 640.0f, ry + gy * rh / 480.0f);
}

/* the "??" sprite, after the enemy-ship "!!" icon: two bold question marks, gold with a dark outline, 24 x 24 pixel art
 * (built here, no game data), stored at 4x so the linear filter only softens the block edges */
ImTextureID qq_texture() {
    static ImTextureID tex;
    if (tex) return tex;
    static const char* glyph[14] = {
        "..#####..", ".#######.", "###...###", "###...###", "......###", ".....###.", "....###..",
        "...###...", "...###...", "...###...", ".........", "...###...", "...###...", "...###...",
    };
    enum { N = 24, K = 4 };
    unsigned char fill[N][N] = {}; /* 0 none, 1 fill, 2 outline */
    for (int g = 0; g < 2; g++)
        for (int y = 0; y < 14; y++)
            for (int x = 0; x < 9; x++)
                if (glyph[y][x] == '#') fill[5 + y][2 + g * 11 + x] = 1;
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            if (fill[y][x] != 0) continue;
            for (int dy = -1; dy <= 1 && fill[y][x] == 0; dy++)
                for (int dx = -1; dx <= 1; dx++) {
                    int yy = y + dy, xx = x + dx;
                    if (yy >= 0 && yy < N && xx >= 0 && xx < N && fill[yy][xx] == 1) {
                        fill[y][x] = 2;
                        break;
                    }
                }
        }
    static unsigned char px[N * K][N * K][4];
    for (int y = 0; y < N; y++)
        for (int x = 0; x < N; x++) {
            unsigned char c[4] = {0, 0, 0, 0};
            if (fill[y][x] == 2) {
                c[0] = 50, c[1] = 24, c[2] = 0, c[3] = 235;
            } else if (fill[y][x] == 1) {
                float t = (float)(y - 5) / 13.0f; /* yellow at the top, orange at the bottom */
                c[0] = 255, c[1] = (unsigned char)(240 - 80 * t), c[2] = (unsigned char)(110 - 80 * t), c[3] = 255;
                if (fill[y - 1][x] == 2 && (fill[y][x - 1] == 2 || y < 7)) c[1] = 255, c[2] = 220; /* top-edge highlight */
            }
            for (int j = 0; j < K; j++)
                for (int i = 0; i < K; i++) memcpy(px[y * K + j][x * K + i], c, 4);
        }
    tex = aurora_imgui_add_texture(N * K, N * K, px);
    return tex;
}

} // namespace

extern "C" void __wrap_fldAct_fldHakken(void* task) {
    int st = soa_gv_task_state(task);
    __real_fldAct_fldHakken(task);
    if (st == 1) snap(task, 0); /* 1 = not found yet; 0xFF retires (and frees) the task */
}

extern "C" void __wrap_fldAct_fldHakken2(void* task) {
    int st = soa_gv_task_state(task);
    __real_fldAct_fldHakken2(task);
    if (st == 1) snap(task, 1);
}

extern "C" void __wrap_fldAct_fldManshipD(void* task) {
    int st = soa_gv_task_state(task);
    __real_fldAct_fldManshipD(task);
    if (st != 0 && st != 0xFF) snap(task, 2);
}

/* tracker.cpp, every presented frame */
extern "C" void soa_disc_compass_draw(void) {
    static int forced = -2, logon = -1;
    if (forced == -2) {
        const char* e = getenv("SOA_DISC_RANGE");
        forced = e ? atoi(e) : -1;
        logon = getenv("SOA_DISC_LOG") != nullptr;
    }
    int range = forced >= 0 ? forced : soa_escmenu_trk_opts()->disc_range;
    if (range <= 0) return;
    const soa_state_info_t* st = soa_state_info();
    if (st->state != SOA_ST_WORLDMAP_SAIL || st->area != 99) return;
    float p[3];
    int ang;
    if (!soa_gv_player(p, &ang)) return;

    unsigned now = soa_pad_frame();
    const Live* best = nullptr;
    float bd = 0, bdx = 0, bdz = 0, bdy = 0;
    for (const Live& l : s_live) {
        if (l.task == nullptr || now - l.stamp > 4 || found(l.s.idx) || !soa_tracker_disc_open(l.s.idx)) continue;
        float dx = p[0] - l.s.x, dz = p[2] - l.s.z, dy = p[1] - l.s.y;
        if (dx < -8400.0f) dx += 16800.0f; /* the world wraps (fldmanship) */
        else if (dx > 8400.0f) dx -= 16800.0f;
        if (dz < -7200.0f) dz += 14400.0f;
        else if (dz > 7200.0f) dz -= 14400.0f;
        float d = std::fmax(std::fabs(dx), std::fabs(dz)) - l.s.w; /* to the box edge */
        if (d < 0) d = 0;
        if (d > (float)range) continue;
        if (best == nullptr || d < bd) {
            best = &l;
            bd = d;
            bdx = dx;
            bdz = dz;
            bdy = dy;
        }
    }
    if (logon) {
        static unsigned last;
        if (now - last >= 60) {
            last = now;
            if (best) fprintf(stderr, "soa: disc nearest #%d kind %d at (%.1f, %.1f, %.1f) dist %.0f dy %.0f (box %.0f/%.0f)\n", best->s.idx, best->s.kind, best->s.x, best->s.y, best->s.z, bd, bdy, best->s.w, best->s.h);
        }
    }
    if (best == nullptr || (fldHakkenSkyFlags & 2) != 0) return; /* nothing near / the compass already spins */

    /* the game's angle: angY - atan2(dx, dz) + 0x4000 (BAMS), the icon on the ring */
    int r = ang - ((bdx == 0 && bdz == 0) ? 0 : (int)(10430.378f * std::atan2(bdx, bdz))) + 0x4000;
    float rad = (float)r * (6.2831853f / 65536.0f);
    float sc;
    /* (557, 373) + 56 * (cos, sin) is the quad's top-left corner (fldDrawScreenQuad): the centre is 12 further */
    /* widescreen: the compass sits at the right edge (HUD at the edges) */
    ImVec2 c = game_to_screen((float)soa_wide_hud_right_dx() + 569.0f + 56.0f * std::cos(rad), 385.0f + 56.0f * std::sin(rad), &sc);

    /* blink: faster when closer (the enemy-ship beep runs every dist/7 frames) */
    float period = bd / 120.0f;
    if (period < 6) period = 6;
    if (period > 60) period = 60;
    float ph = std::fmod((float)now, period) / period;
    float a = ph < 0.6f ? 1.0f : 0.25f;

    ImDrawList* dl = ImGui::GetForegroundDrawList();
    ImTextureID tex = qq_texture();
    float half = 12.0f * sc; /* the "!!" quad is 24 x 24 game pixels */
    ImU32 tint = IM_COL32(255, 255, 255, (int)(255 * a));
    dl->AddImage(tex, ImVec2(c.x - half, c.y - half), ImVec2(c.x + half, c.y + half), ImVec2(0, 0), ImVec2(1, 1), tint);
    /* altitude: the ship is above / below the box -> an arrow towards it, beside the sprite */
    if (std::fabs(bdy) > best->s.h) {
        float s = 4.0f * sc, x = c.x + half + 1.0f * sc, y = c.y;
        ImU32 col = IM_COL32(255, 205, 60, (int)(255 * a)), edge = IM_COL32(60, 30, 0, (int)(230 * a));
        ImVec2 p0, p1, p2;
        if (bdy > 0) { /* ship above: go down */
            p0 = ImVec2(x, y - s * 0.6f), p1 = ImVec2(x + 2 * s, y - s * 0.6f), p2 = ImVec2(x + s, y + s);
        } else {
            p0 = ImVec2(x, y + s * 0.6f), p1 = ImVec2(x + 2 * s, y + s * 0.6f), p2 = ImVec2(x + s, y - s);
        }
        dl->AddTriangleFilled(p0, p1, p2, col);
        dl->AddTriangle(p0, p1, p2, edge, 1.0f * sc);
    }
}
