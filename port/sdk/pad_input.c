/* PAD input on Aurora: keyboard defaults + a scripted pad for headless tests.
 *
 * The game's own pad layer (padInit/padUpdate) calls Aurora's PADInit/PADRead
 * unchanged.  Aurora reads an SDL gamepad as-is, but ships every keyboard key
 * unbound, so without this a keyboard-only player cannot press START.
 *
 * Keyboard (port 0, Dolphin's default GC layout), used only when Aurora has no
 * saved keyboard_bindings.dat in its user dir:
 *   A=X  B=Z  X=C  Y=S  Z=D  START=Enter  L=Q  R=W
 *   stick=arrows  C-stick=I/J/K/L  D-pad=T/F/G/H
 *
 * SOA_PAD_SCRIPT="frame:BTN[+BTN...][,frame:BTN...]" presses the buttons on
 * port 0 for 6 frames starting at that frame (a frame = one VIWaitForRetrace).
 * "BTN*N" holds N frames (default 6).  Names: A B X Y Z L R START UP DOWN LEFT RIGHT,
 * SU SD SL SR (main stick), TL TR (analog triggers).  Each press logs a line.
 *   e.g. SOA_PAD_SCRIPT="900:START,1000:A"
 * A range "FIRST-LAST/STEP:BTN" presses every STEP frames from FIRST
 * to LAST, e.g. "2600-9000/60:A" mashes A through dialogue.
 *
 * SOA_HOLD_AT="1012[,1100...]": at each listed frame,
 * right after that frame was presented, log "soa: hold frame N" and block the
 * game thread for SOA_HOLD_SEC seconds (default 3; SOA_HOLD_MS for less) so a screenshot can be taken
 * of exactly that frame (port/tools/run/shotat.sh).
 *
 * Entries 1000000+dt of both lists count from the event SOA_PAD_T0, entries 2000000+dt from SOA_TELE2 or SOA_BTL_T1CMD.
 *
 * Other variables, each explained at its function:
 *   SOA_PAD_T0, SOA_PAD_T0_TOL                        when the player stands at a place
 *   SOA_TELE, SOA_TELE2..4, SOA_TELEn_AREA, SOA_TELE_ABS   put the player somewhere
 *   SOA_EVENT, SOA_SAVEREQ                            run a script event, open the save screen
 *   SOA_BTL_KEYS                                      presses that wait for the battle's command ring
 *   SOA_POSLOG, SOA_FOGLOG, SOA_HOOKLOG, SOA_TASKLOG  logs: position, fog and light, script requests, tasks
 *   SOA_INTERP_HOLD=1                                 SOA_HOLD_AT also stops at the in-between pictures */
#define _GNU_SOURCE /* dladdr */
#include <SDL3/SDL_gamepad.h>
#include <SDL3/SDL_scancode.h>
#include <dolphin/pad.h>
#include <dolphin/vi.h>
#include <dlfcn.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define SCRIPT_MAX 8192
#define SCRIPT_HOLD 6

typedef struct ScriptPress {
    u32 frame;
    u16 buttons;
    u16 hold;
    s8 sx, sy; /* main stick, SU/SD/SL/SR in the button list */
    u8 tl, tr; /* analog triggers, TL/TR in the button list (the world-map ship climbs on them) */
} ScriptPress;

#define SCRIPT_T0_BASE 1000000u /* entries at BASE+dt run dt frames after the T0 event (SOA_PAD_T0=x,y,z) */

static ScriptPress s_script[SCRIPT_MAX];
static u32 s_t0;
static u32 s_t1;         /* second epoch, set when SOA_TELE2 fires; entries 2000000+dt run dt retraces after it */
static u32 s_area_frame; /* retrace at which fldAreaCur last changed */
static int s_area_id;    /* stage * 256 + letter */
#define SCRIPT_T1_BASE 2000000u
static int s_script_n;
static u32 s_frame;
/* the pad-script frame counter (one per PADRead frame), for SOA_BTL_TRACE */
u32 soa_pad_frame(void) { return s_frame; }

static void set_default_keys(void) {
    static const PADKeyButtonBinding buttons[] = {
        {SDL_SCANCODE_X, PAD_BUTTON_A},      {SDL_SCANCODE_Z, PAD_BUTTON_B},
        {SDL_SCANCODE_C, PAD_BUTTON_X},      {SDL_SCANCODE_S, PAD_BUTTON_Y},
        {SDL_SCANCODE_D, PAD_TRIGGER_Z},     {SDL_SCANCODE_RETURN, PAD_BUTTON_START},
        {SDL_SCANCODE_Q, PAD_TRIGGER_L},     {SDL_SCANCODE_W, PAD_TRIGGER_R},
        {SDL_SCANCODE_T, PAD_BUTTON_UP},     {SDL_SCANCODE_G, PAD_BUTTON_DOWN},
        {SDL_SCANCODE_F, PAD_BUTTON_LEFT},   {SDL_SCANCODE_H, PAD_BUTTON_RIGHT},
    };
    static const PADKeyAxisBinding axes[] = {
        {SDL_SCANCODE_RIGHT, PAD_AXIS_LEFT_X_POS, 0}, {SDL_SCANCODE_LEFT, PAD_AXIS_LEFT_X_NEG, 0},
        {SDL_SCANCODE_UP, PAD_AXIS_LEFT_Y_POS, 0},    {SDL_SCANCODE_DOWN, PAD_AXIS_LEFT_Y_NEG, 0},
        {SDL_SCANCODE_L, PAD_AXIS_RIGHT_X_POS, 0},    {SDL_SCANCODE_J, PAD_AXIS_RIGHT_X_NEG, 0},
        {SDL_SCANCODE_I, PAD_AXIS_RIGHT_Y_POS, 0},    {SDL_SCANCODE_K, PAD_AXIS_RIGHT_Y_NEG, 0},
        {SDL_SCANCODE_Q, PAD_AXIS_TRIGGER_L, 0},      {SDL_SCANCODE_W, PAD_AXIS_TRIGGER_R, 0},
    };
    u32 i;
    for (i = 0; i < sizeof(buttons) / sizeof(buttons[0]); i++) PADSetKeyButtonBinding(0, buttons[i]);
    for (i = 0; i < sizeof(axes) / sizeof(axes[0]); i++) PADSetKeyAxisBinding(0, axes[i]);
    PADSetKeyboardActive(0, TRUE);
}

static s8 s_parse_sx, s_parse_sy;
static u8 s_parse_tl, s_parse_tr;

static u16 button_bit(const char* name, size_t len) {
    static int mag;
    if (mag == 0) { const char* e = getenv("SOA_PAD_STICK"); mag = e != NULL ? atoi(e) : 60; if (mag < 10 || mag > 127) mag = 60; }
    if (len == 2 && name[0] == 'S') { /* SU SD SL SR = main stick up/down/left/right (60 = a walk) */
        if (name[1] == 'U') { s_parse_sy = mag; return 0; }
        if (name[1] == 'D') { s_parse_sy = -mag; return 0; }
        if (name[1] == 'L') { s_parse_sx = -mag; return 0; }
        if (name[1] == 'R') { s_parse_sx = mag; return 0; }
    }
    if (len == 2 && name[0] == 'T' && (name[1] == 'L' || name[1] == 'R')) { /* TL / TR = the analog trigger fully down (the ship's altitude, fldShipMove) */
        if (name[1] == 'L') s_parse_tl = 200;
        else s_parse_tr = 200;
        return 0;
    }
    static const struct { const char* name; u16 bit; } names[] = {
        {"A", PAD_BUTTON_A},   {"B", PAD_BUTTON_B},       {"X", PAD_BUTTON_X},
        {"Y", PAD_BUTTON_Y},   {"Z", PAD_TRIGGER_Z},      {"L", PAD_TRIGGER_L},
        {"R", PAD_TRIGGER_R},  {"START", PAD_BUTTON_START}, {"UP", PAD_BUTTON_UP},
        {"DOWN", PAD_BUTTON_DOWN}, {"LEFT", PAD_BUTTON_LEFT}, {"RIGHT", PAD_BUTTON_RIGHT},
    };
    u32 i;
    for (i = 0; i < sizeof(names) / sizeof(names[0]); i++) {
        if (strlen(names[i].name) == len && strncmp(names[i].name, name, len) == 0) return names[i].bit;
    }
    fprintf(stderr, "soa: SOA_PAD_SCRIPT: unknown button '%.*s'\n", (int)len, name);
    return 0;
}

static void parse_script(const char* s) {
    while (*s != '\0' && s_script_n < SCRIPT_MAX) {
        char* end;
        ScriptPress p;
        u32 last, step = 1;
        p.frame = (u32)strtoul(s, &end, 10);
        p.buttons = 0;
        s_parse_sx = s_parse_sy = 0;
        s_parse_tl = s_parse_tr = 0;
        p.hold = SCRIPT_HOLD;
        last = p.frame;
        if (*end == '-') {
            last = (u32)strtoul(end + 1, &end, 10);
            if (*end == '/') step = (u32)strtoul(end + 1, &end, 10);
            if (step == 0) step = 1;
        }
        if (*end != ':') {
            fprintf(stderr, "soa: SOA_PAD_SCRIPT: parse stopped at '%.16s'\n", s);
            break;
        }
        s = end + 1;
        for (;;) {
            size_t len = strcspn(s, "+,*");
            p.buttons |= button_bit(s, len);
            s += len;
            if (*s != '+') break;
            s++;
        }
        if (*s == '*') { /* "A*30" holds the press for 30 frames (human timing) */
            p.hold = (u16)strtoul(s + 1, &end, 10);
            s = end;
        }
        p.sx = s_parse_sx;
        p.sy = s_parse_sy;
        p.tl = s_parse_tl;
        p.tr = s_parse_tr;
        for (; p.frame <= last && s_script_n < SCRIPT_MAX; p.frame += step) s_script[s_script_n++] = p;
        if (*s == ',') s++;
    }
    if (*s != '\0' || s_script_n >= SCRIPT_MAX)
        fprintf(stderr, "soa: SOA_PAD_SCRIPT: TRUNCATED at %d presses (SCRIPT_MAX) -- rest ignored\n", s_script_n);
}

/* the second script epoch (entries 2000000+dt) can also start at a game event, e.g. the first battle effect command
 * SOA_BTL_T1CMD=<hex id> (btl_pc.c): a screenshot series of one move whatever the battle's length.  First call wins. */
void soa_pad_mark_t1(void) {
    if (s_t1 == 0) s_t1 = s_frame;
}

static void hold_tick(void) {
    static const char* list;
    static int init;
    const char* s;
    if (!init) {
        init = 1;
        list = getenv("SOA_HOLD_AT");
    }
    if (list == NULL) return;
    for (s = list; *s;) {
        char* end;
        unsigned long f = strtoul(s, &end, 10);
        if (end == s) break;
        /* entries 1000000+dt hold dt retraces after the SOA_PAD_T0 event */
        if (f >= SCRIPT_T1_BASE) f = (s_t1 != 0) ? (unsigned long)s_t1 + (f - SCRIPT_T1_BASE) : 0xFFFFFFFFul;
        else if (f >= SCRIPT_T0_BASE) f = (s_t0 != 0) ? (unsigned long)s_t0 + (f - SCRIPT_T0_BASE) : 0xFFFFFFFFul;
        if (f == s_frame) {
            const char* sec = getenv("SOA_HOLD_SEC");
            const char* ms = getenv("SOA_HOLD_MS"); /* sub-second holds, for a shot of every frame of a burst */
            fprintf(stderr, "soa: hold frame %u\n", s_frame);
            fflush(stderr);
            if (ms != NULL) usleep((unsigned)atoi(ms) * 1000u);
            else sleep(sec != NULL ? (unsigned)atoi(sec) : 3);
            return;
        }
        s = end;
        if (*s == ',') s++;
    }
}

/* SOA_INTERP_HOLD=1 (frame interpolation, vi_frame.c): also hold on the in-between pictures that lead up to each
 * SOA_HOLD_AT frame f (plain frame numbers only), logged "soa: hold frame f.k" so shotat.sh saves <prefix>_f.k.png */
void soa_pad_hold_picture(int k) {
    static int on = -1;
    const char* list = getenv("SOA_HOLD_AT");
    const char* s;
    if (on < 0) on = getenv("SOA_INTERP_HOLD") != NULL;
    if (!on || list == NULL) return;
    for (s = list; *s;) {
        char* end;
        unsigned long f = strtoul(s, &end, 10);
        if (end == s) break;
        if (f == s_frame + 1) { /* the in-betweens come before the frame's real picture, while the counter is still at f - 1 */
            const char* sec = getenv("SOA_HOLD_SEC");
            fprintf(stderr, "soa: hold frame %lu.%d\n", f, k);
            fflush(stderr);
            sleep(sec != NULL ? (unsigned)atoi(sec) : 3);
            return;
        }
        s = end;
        if (*s == ',') s++;
    }
}

/* after aurora_initialize, before the game runs: the game's own PADInit is then a no-op
 * and keeps these bindings */
void soa_pad_setup(void) {
    u32 n;
    const char* script = getenv("SOA_PAD_SCRIPT");
    PADInit();
    if (PADGetKeyButtonBindings(0, &n) == NULL) set_default_keys();
    if (script != NULL) parse_script(script);
}

/* Aurora maps Xbox pads by POSITION (SDL EAST = the Xbox "B" button -> GC X, WEST = the
 * Xbox "X" button -> GC B), so the Xbox "B" would open the menu (GC X) instead of cancelling.
 * Swap them to the printed labels (Xbox B = GC B = cancel, Xbox X = GC X) on Xbox-type pads whose
 * mapping is still the positional default (a custom mapping is left alone). */
static void *s_label_fixed;
static void pad_label_mapping(void) {
    u32 n = 0, i;
    s32 idx = PADGetIndexForPort(0);
    struct SDL_Gamepad *g;
    PADButtonMapping *m;
    PADButtonMapping *mb = NULL, *mx = NULL;
    SDL_GamepadType t;
    if (idx < 0) return;
    g = PADGetSDLGamepadForIndex((u32)idx);
    if (g == NULL || g == s_label_fixed) return;
    s_label_fixed = g;
    t = SDL_GetGamepadType(g);
    if (t != SDL_GAMEPAD_TYPE_XBOX360 && t != SDL_GAMEPAD_TYPE_XBOXONE) return;
    m = PADGetButtonMappings(0, &n);
    if (m == NULL) return;
    for (i = 0; i < n; i++) {
        if (m[i].padButton == PAD_BUTTON_B) mb = &m[i];
        if (m[i].padButton == PAD_BUTTON_X) mx = &m[i];
    }
    if (mb != NULL && mx != NULL && mb->nativeButton == SDL_GAMEPAD_BUTTON_WEST &&
        mx->nativeButton == SDL_GAMEPAD_BUTTON_EAST) {
        mb->nativeButton = SDL_GAMEPAD_BUTTON_EAST;
        mx->nativeButton = SDL_GAMEPAD_BUTTON_WEST;
        fprintf(stderr, "soa: Xbox pad: B/X mapped by label (B = cancel)\n");
    }
}

/* SOA_PAD_T0=x,y,z -- T0 is the first retrace at which the field player entity (fldPlayerEnt, x/y/z at host
 * offsets 0x38/0x3C/0x40) stands at that position (+-0.01).  Script entries written as BASE+dt (1000000+dt) then run dt
 * retraces after T0 and the absolute entries stop: a replayable route that does not depend on the battle's length. */
extern void* fldPlayerEnt;
static void t0_poll(void) {
    static int init;
    static float want[3];
    static int enabled;
    static float tol = 0.01f; /* SOA_PAD_T0_TOL: a loaded save puts the player at a snapped ground height */
    const float* p;
    int i;
    if (s_t0 != 0) return;
    if (!init) {
        const char* e = getenv("SOA_PAD_T0");
        init = 1;
        if (e != NULL && sscanf(e, "%f,%f,%f", &want[0], &want[1], &want[2]) == 3) enabled = 1;
        if (getenv("SOA_PAD_T0_TOL") != NULL) tol = (float)atof(getenv("SOA_PAD_T0_TOL"));
    }
    if (!enabled || fldPlayerEnt == NULL) return;
    p = (const float*)((const unsigned char*)fldPlayerEnt + 0x38);
    for (i = 0; i < 3; i++) {
        float d = p[i] - want[i];
        if (d > tol || d < -tol) return;
    }
    s_t0 = s_frame;
    fprintf(stderr, "soa: pad script T0 at frame %u\n", s_frame);
}

/* SOA_TELE=x,y,z,yaw,delay -- delay retraces after T0 (SOA_PAD_T0) put the field player at x,y,z facing yaw
 * (a debug aid: skips the walk to a far room; both the position and the last-frame snapshot are set).
 * SOA_TELE_ABS=1: delay is an absolute retrace instead (for runs that load a save and have no T0). yaw is the game's
 * 16-bit angle, atan2(dx, dz) * 65536 / 360 for a move of (dx, dz). */
extern struct { int id, number; signed char letter; } fldAreaCur; /* FldArea's first fields */
static int s_tele_area[4]; /* SOA_TELEn_AREA: the delay counts from this area's load instead of from T0 */
static void tele_one(const char* name, int idx) {
    static int init[4], enabled[4], done[4], abs_mode;
    static float tx[4], ty[4], tz[4];
    static int tyaw[4], tdelay[4];
    unsigned char* e = fldPlayerEnt;
    u32 base = s_t0;
    if (done[idx] || e == NULL) return;
    if (!init[idx]) {
        const char* v = getenv(name);
        init[idx] = 1;
        if (v != NULL && sscanf(v, "%f,%f,%f,%d,%d", &tx[idx], &ty[idx], &tz[idx], &tyaw[idx], &tdelay[idx]) == 5) enabled[idx] = 1;
        {
            char an[32]; const char* a;
            snprintf(an, sizeof an, "%s_AREA", name);
            a = getenv(an); /* "a032a" / "032a" */
            if (a != NULL) { int st = 0; char l = 0; if (*a == 'a') a++; if (sscanf(a, "%3d%c", &st, &l) == 2) s_tele_area[idx] = st * 256 + (unsigned char)l; }
        }
        if (getenv("SOA_TELE_ABS") != NULL) abs_mode = 1; /* delay = an absolute retrace (a run that loads a save: no T0) */
    }
    if (abs_mode) base = 1;
    if (s_tele_area[idx] != 0) base = (s_area_id == s_tele_area[idx]) ? s_area_frame : 0;
    if (!enabled[idx] || base == 0 || s_frame < base + (u32)tdelay[idx]) return;
    done[idx] = 1;
    if (idx == 1) s_t1 = s_frame; /* SOA_TELE2 opens the second script epoch (entries 2000000+dt) */
    /* host FldEnt offsets (offsetof, the pointer slots widen it): x/y/z 0x38.., angY 0x48, lastX/Y/Z 0x120.. */
    *(float*)(e + 0x38) = *(float*)(e + 0x120) = tx[idx];
    *(float*)(e + 0x3C) = *(float*)(e + 0x124) = ty[idx];
    *(float*)(e + 0x40) = *(float*)(e + 0x128) = tz[idx];
    *(int*)(e + 0x48) = tyaw[idx];
    fprintf(stderr, "soa: %s to %.1f %.1f %.1f yaw %d at frame %u\n", name, tx[idx], ty[idx], tz[idx], tyaw[idx], s_frame);
}
/* SOA_TELE2 / SOA_TELE3 / SOA_TELE4 = further teleports in the same x,y,z,yaw,delay form (a later area of the same run). */
static void tele_poll(void) {
    int aid = fldAreaCur.number * 256 + (unsigned char)fldAreaCur.letter;
    if (aid != s_area_id) { s_area_id = aid; s_area_frame = s_frame; }
    tele_one("SOA_TELE", 0);
    tele_one("SOA_TELE2", 1);
    tele_one("SOA_TELE3", 2);
    tele_one("SOA_TELE4", 3);
}

/* SOA_POSLOG=n prints the field player's position every n retraces (soa: pos frame x y z yaw). */
static void pos_poll(void) {
    static int init, every;
    const unsigned char* e = fldPlayerEnt;
    if (!init) {
        const char* v = getenv("SOA_POSLOG");
        init = 1;
        every = v != NULL ? atoi(v) : 0;
    }
    if (every > 0) { /* log every area change too (the dvd shadow only names areas without an .ect) */
        static int last_stage = -1, last_letter = -1;
        if (fldAreaCur.number != last_stage || fldAreaCur.letter != last_letter) {
            last_stage = fldAreaCur.number; last_letter = fldAreaCur.letter;
            fprintf(stderr, "soa: area a%03d%c frame %u\n", last_stage, last_letter, s_frame);
        }
    }
    if (every <= 0 || e == NULL || s_frame % (u32)every != 0) return;
    fprintf(stderr, "soa: pos %u %.3f %.3f %.3f %d\n", s_frame, *(const float*)(e + 0x38), *(const float*)(e + 0x3C),
            *(const float*)(e + 0x40), *(const int*)(e + 0x48));
}


/* SOA_FOGLOG=<first frame> prints, every retrace, the field fog / light state that decides how dark the screen is
 * (fldFogCur = what fldFogApply sends to GXSetFog, fldFogReq = what the area actors request, sysLights[2] = the ambient
 * the Lightch actor blends) plus the ship position: a per-frame flicker shows up as a value that alternates. */
extern unsigned char fldFogCur[], fldFogReq[], sysLights[];
static void foglog_poll(void) {
    static int init;
    static unsigned on;
    const unsigned char* e = fldPlayerEnt;
    const unsigned *c = (const unsigned*)fldFogCur, *r = (const unsigned*)fldFogReq;
    const float *cf = (const float*)fldFogCur, *rf = (const float*)fldFogReq, *l = (const float*)(sysLights + 2 * 0x28);
    if (!init) { init = 1; on = getenv("SOA_FOGLOG") != NULL ? (unsigned)atoi(getenv("SOA_FOGLOG")) + 1 : 0; }
    if (on == 0 || s_frame < on - 1 || e == NULL) return;
    fprintf(stderr, "soa: fog %u pos %.1f %.1f cur %08x %.2f %.2f %.2f %.2f req %08x %.2f %.2f amb %.3f %.3f %.3f\n", s_frame,
            *(const float*)(e + 0x38), *(const float*)(e + 0x40), c[4], cf[6], cf[7], cf[8], cf[9], r[4], rf[6], rf[8], l[7], l[8], l[9]);
}

/* SOA_SAVEREQ=n requests the field save screen at absolute retrace n, exactly as a save-point script does
 * (saveScreenReqScript: saveScreenReq = 1), so a headless run needs no walk to the save circle. */
extern void saveScreenReqScript(void);
static void savereq_poll(void) {
    static int init, done;
    static u32 at;
    if (done) return;
    if (!init) {
        const char* v = getenv("SOA_SAVEREQ");
        init = 1;
        at = v != NULL ? (u32)strtoul(v, NULL, 10) : 0;
    }
    if (at == 0 || s_frame < at || fldPlayerEnt == NULL) return;
    done = 1;
    saveScreenReqScript();
    fprintf(stderr, "soa: SOA_SAVEREQ at frame %u\n", s_frame);
}

/* SOA_EVENT="frame:id[,frame:id...]" runs the field script event M<id> at absolute retrace `frame`, what pressing A
 * on / walking into the placed body with that object id does (fldEventPick: scptEventEnabled + scptRunEventNo + camera input off).
 * Headless tours of every NPC / sign / chest / door of an area without placing the player.  A disabled event (flag condition) is
 * logged and skipped; while a script is already running (scptRunEventNo refuses) the entry waits for the next retrace. */
extern int scptEventEnabled(int no);
extern int soa_state_event_running(void);
extern void* scptRunEventNo(int no);
extern int fldCamInputOff;
static void event_poll(void) {
    static int init, n, next;
    static u32 at[256];
    static int id[256];
    if (!init) {
        const char* v = getenv("SOA_EVENT");
        init = 1;
        while (v != NULL && *v != '\0' && n < 256) {
            char* end;
            u32 f = (u32)strtoul(v, &end, 10);
            if (*end != ':') break;
            v = end + 1;
            id[n] = (int)strtol(v, &end, 10);
            at[n++] = f;
            if (*end != ',') break;
            v = end + 1;
        }
    }
    if (next >= n || fldPlayerEnt == NULL || s_frame < at[next]) return;
    if (soa_state_event_running()) return; /* the enabled test must see the flags that the running script leaves */
    if (!scptEventEnabled(id[next])) {
        fprintf(stderr, "soa: SOA_EVENT %d at frame %u: not enabled\n", id[next], s_frame);
    } else if (scptRunEventNo(id[next]) == NULL) {
        return; /* a script is running: retry next retrace */
    } else {
        fldCamInputOff = 1;
        fprintf(stderr, "soa: SOA_EVENT %d at frame %u\n", id[next], s_frame);
    }
    next++;
}

/* SOA_HOOKLOG=1 logs the life of every actor-message hook (script hook kind 6 = what scptMsgPost posts for a motion / move /
 * face / camera request) so a cutscene that sits waiting on an NPC shows WHICH request it waits for and for how long:
 *   soa: hook+ verb=32 id=30010 frame=5619
 *   soa: hook- verb=32 id=30010 frame=5619..5951 (332 retraces)
 * The scan mirrors the host ScptHook layout (scpt_hook.c: three u32 + a pointer) and scptHookTbl. */
typedef struct HlHook { unsigned kind, id, key; void* cmd; } HlHook;
extern struct { HlHook* list; HlHook* add; short max, count, addCount, total; } scptHookTbl;
extern float fadeLevel, screenIdleDimLevel;
extern unsigned char fldCamView[];
extern int fadeDir, fadeBusy;
static void hooklog_poll(void) {
    static int init, mode;
    static int last_fade = -1, last_dir = -1;
    static struct { HlHook h; u32 born; int live; } seen[256];
    int i, j;
    if (!init) {
        const char* v = getenv("SOA_HOOKLOG");
        init = 1;
        mode = v != NULL ? atoi(v) : 0;
    }
    if (mode <= 0 || scptHookTbl.list == NULL) return;
    if (mode >= 2 && s_frame % 10 == 0) { /* SOA_HOOKLOG=2: the field camera (host ViewCtl: two pointers at 8/0x10, so eye +0x18, BAMS angles +0x24, fov +0x58) */
        const unsigned char* c = fldCamView;
        fprintf(stderr, "soa: cam frame=%u mode=%u eye=%.1f,%.1f,%.1f ang=%d,%d,%d fov=%.1f fade=%.2f/%d/%d dim=%.2f\n", s_frame, *(const unsigned*)c,
                *(const float*)(c + 0x18), *(const float*)(c + 0x1C), *(const float*)(c + 0x20), *(const int*)(c + 0x24),
                *(const int*)(c + 0x28), *(const int*)(c + 0x2C), *(const float*)(c + 0x58), fadeLevel, fadeDir, fadeBusy, screenIdleDimLevel);
    }
    { /* the screen fade overlay (fadeTick: level 1 = black), logged per 0.1 step and on a direction change */
        int b = (int)(fadeLevel * 10.0f);
        if (b != last_fade || fadeDir != last_dir) {
            fprintf(stderr, "soa: fade level=%.2f dir=%d busy=%d frame=%u retrace=%u\n", fadeLevel, fadeDir, fadeBusy, s_frame, VIGetRetraceCount());
            last_fade = b; last_dir = fadeDir;
        }
    }
    for (i = 0; i < 256; i++) seen[i].live = seen[i].live ? 2 : 0; /* 2 = alive last retrace, 1 = confirmed this retrace */
    for (j = 0; j < scptHookTbl.count; j++) {
        const HlHook* h = &scptHookTbl.list[j];
        int slot = -1;
        if (h->kind != 6) continue;
        for (i = 0; i < 256; i++) {
            if (seen[i].live && seen[i].h.id == h->id && seen[i].h.key == h->key && seen[i].h.cmd == h->cmd) { slot = i; break; }
        }
        if (slot >= 0) { seen[slot].live = 1; continue; }
        for (i = 0; i < 256 && seen[i].live; i++) {}
        if (i == 256) continue;
        seen[i].h = *h; seen[i].born = s_frame; seen[i].live = 1;
        fprintf(stderr, "soa: hook+ verb=%u id=%u frame=%u\n", h->key >> 16, h->id, s_frame);
    }
    for (i = 0; i < 256; i++) {
        if (seen[i].live == 2) {
            fprintf(stderr, "soa: hook- verb=%u id=%u frame=%u..%u (%u retraces)\n", seen[i].h.key >> 16, seen[i].h.id,
                    seen[i].born, s_frame, s_frame - seen[i].born);
            seen[i].live = 0;
        }
    }
}

/* SOA_TASKLOG="f1,f2.." prints the task scheduler's list at those retraces (the host TaskHdr: fn, next, parent, ..., flags
 * +0x18, state +0x19), "soa: task f=<frame> <fn> fl=<flags> st=<state> par=<parent fn>", to compare a frame that draws with one that does
 * not.  Names come from dladdr (the exe is linked -rdynamic). */
typedef struct HlTask { void (*fn)(void*); struct HlTask *next, *parent, *up; int size, w14; unsigned char flags, state; } HlTask;
extern unsigned char taskSys[];
static const char* hl_name(void* p, char* buf, size_t n) {
    Dl_info di;
    if (p != NULL && dladdr(p, &di) && di.dli_sname != NULL) return di.dli_sname;
    snprintf(buf, n, "%p", p);
    return buf;
}
static void tasklog_poll(void) {
    static int init, n;
    static u32 at[64];
    int i;
    if (!init) {
        const char* v = getenv("SOA_TASKLOG");
        init = 1;
        while (v != NULL && *v != '\0' && n < 64) {
            char* end;
            at[n++] = (u32)strtoul(v, &end, 10);
            if (*end != ',') break;
            v = end + 1;
        }
    }
    for (i = 0; i < n; i++) {
        if (at[i] == s_frame) {
            const HlTask* t = ((const HlTask*)(taskSys + 16))->next;
            int cnt = 0;
            char b1[32], b2[32];
            for (; t != NULL && cnt < 600; t = t->next, cnt++)
                fprintf(stderr, "soa: task f=%u %s fl=%02x st=%02x par=%s\n", s_frame, hl_name((void*)t->fn, b1, sizeof b1), t->flags,
                        t->state, t->parent != NULL ? hl_name((void*)t->parent->fn, b2, sizeof b2) : "-");
            fprintf(stderr, "soa: task f=%u (%d tasks)\n", s_frame, cnt);
        }
    }
}

/* SOA_BTL_KEYS="@DOWN,A,A,A,@A,A:90,..." -- a button script that waits for the GAME instead of the retrace counter (a slow host
 * shifts every battle phase by hundreds of retraces, so a SOA_PAD_SCRIPT of absolute frames lands on the wrong menu).
 * Each token is [@]BUTTON[:gap]: a press of 3 retraces, then `gap` retraces (default 40) before the next token may press; an '@' token
 * also waits until the battle command ring is up (soa_btl_ring_ready: btlCmdMenuTask in its input state).  Tokens run in order and
 * stop when the list ends; unlike SOA_PAD_SCRIPT they are not tied to a frame, so they can span several turns. */
extern int soa_btl_ring_ready(void);
static u16 btl_keys_tick(void) {
    static int init, n, idx, wait_ring[256], gap[256];
    static u16 bit[256];
    static u32 next_at, press_until;
    static u16 cur;
    if (!init) {
        const char* s = getenv("SOA_BTL_KEYS");
        init = 1;
        while (s != NULL && *s != '\0' && n < 256) {
            size_t len = strcspn(s, ",:");
            wait_ring[n] = (*s == '@');
            bit[n] = button_bit(s + wait_ring[n], len - wait_ring[n]);
            s += len;
            gap[n] = 40;
            if (*s == ':') gap[n] = (int)strtol(s + 1, (char**)&s, 10);
            n++;
            if (*s == ',') s++;
        }
    }
    if (s_frame < press_until) return cur;
    cur = 0;
    if (idx >= n || s_frame < next_at) return 0;
    if (wait_ring[idx] && !soa_btl_ring_ready()) return 0;
    cur = bit[idx];
    press_until = s_frame + 3;
    next_at = s_frame + gap[idx];
    fprintf(stderr, "soa: btl key %d (0x%04x) at retrace %u\n", idx, cur, s_frame);
    idx++;
    return cur;
}

extern void soa_heapwalk_poll(u32 frame);
extern void soa_mempoison_poll(void);

/* once per retrace, before the game's next PADRead */
void soa_pad_tick(void) {
    PADStatus st;
    u16 buttons = 0;
    s8 sx = 0, sy = 0;
    u8 tl = 0, tr = 0;
    int i;
    s_frame++;
    pad_label_mapping();
    hold_tick();
    pos_poll();
    foglog_poll();
    savereq_poll();
    event_poll();
    hooklog_poll();
    tasklog_poll();
    soa_heapwalk_poll(s_frame); /* SOA_HEAP_CHECK=1 (heapwalk.c) */
    soa_mempoison_poll();       /* SOA_MEM_POISON=1 verifies the quarantine (gameview/mempoison.c) */
    {
        static int keys_down;
        u16 k = btl_keys_tick();
        if (k != 0) { /* the battle key driver owns the pad while it presses (it is only set for a battle test) */
            PADStatus ks;
            memset(&ks, 0, sizeof(ks));
            ks.button = k;
            PADSetVirtualStatus(0, &ks);
            keys_down = 1;
            return;
        }
        if (keys_down) {
            keys_down = 0;
            PADClearVirtualStatus(0);
        }
    }
    if (s_script_n == 0) return;
    t0_poll();
    tele_poll();
    for (i = 0; i < s_script_n; i++) {
        u32 start = s_script[i].frame;
        if (start >= SCRIPT_T1_BASE) {
            if (s_t1 == 0) continue;
            start = s_t1 + (start - SCRIPT_T1_BASE);
        } else if (s_t1 != 0) {
            continue; /* the second epoch replaces the T0 / absolute entries */
        } else if (start >= SCRIPT_T0_BASE) {
            if (s_t0 == 0) continue;
            start = s_t0 + (start - SCRIPT_T0_BASE);
        } else if (s_t0 != 0) {
            continue; /* absolute entries stop once the T0 event has happened */
        }
        if (s_frame >= start && s_frame < start + s_script[i].hold) {
            if (s_frame == start) fprintf(stderr, "soa: pad script frame %u: 0x%04x\n", s_frame, s_script[i].buttons);
            buttons |= s_script[i].buttons;
            if (s_script[i].sx) sx = s_script[i].sx;
            if (s_script[i].sy) sy = s_script[i].sy;
            if (s_script[i].tl) tl = s_script[i].tl;
            if (s_script[i].tr) tr = s_script[i].tr;
        }
    }
    if (buttons == 0 && sx == 0 && sy == 0 && tl == 0 && tr == 0) {
        PADClearVirtualStatus(0);
        return;
    }
    memset(&st, 0, sizeof(st));
    st.button = buttons;
    st.stickX = sx;
    st.stickY = sy;
    st.triggerLeft = tl;
    st.triggerRight = tr;
    PADSetVirtualStatus(0, &st);
}

/* the game's PADStatus is the GC 12-byte record (PADStatus[4] = 0x30, two such
 * blocks sit back to back in padInit's context); Aurora's has a TARGET_PC `extButton`
 * (16 bytes), so PADRead/PADClampCircle on the game's array would write 0x40 bytes and wipe the
 * previous frame's buttons in the next block: every held button would look freshly pressed.
 * Linked with --wrap=PADRead --wrap=PADClampCircle: go through a local Aurora array and
 * copy the 12 GC bytes of each port (the fields up to `err` have the same offsets). */
u32 __real_PADRead(PADStatus* status);
void __real_PADClampCircle(PADStatus* status);
int soa_escmenu_open(void); /* port/sdk/escmenu.cpp */

#define GC_PADSTATUS_SIZE 12

u32 __wrap_PADRead(PADStatus* gc) {
    PADStatus tmp[PAD_CHANMAX];
    u32 r = __real_PADRead(tmp);
    int i;
    if (soa_escmenu_open()) /* the Esc menu has the keyboard / pad: the game sees every port idle (err kept) */
        for (i = 0; i < PAD_CHANMAX; i++) {
            s8 err = tmp[i].err;
            memset(&tmp[i], 0, sizeof(tmp[i]));
            tmp[i].err = err;
        }
    for (i = 0; i < PAD_CHANMAX; i++) memcpy((char*)gc + i * GC_PADSTATUS_SIZE, &tmp[i], GC_PADSTATUS_SIZE);
    return r;
}

void __wrap_PADClampCircle(PADStatus* gc) {
    PADStatus tmp[PAD_CHANMAX];
    int i;
    memset(tmp, 0, sizeof(tmp));
    for (i = 0; i < PAD_CHANMAX; i++) memcpy(&tmp[i], (char*)gc + i * GC_PADSTATUS_SIZE, GC_PADSTATUS_SIZE);
    __real_PADClampCircle(tmp);
    for (i = 0; i < PAD_CHANMAX; i++) memcpy((char*)gc + i * GC_PADSTATUS_SIZE, &tmp[i], GC_PADSTATUS_SIZE);
}
