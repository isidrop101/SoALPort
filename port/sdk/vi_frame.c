/* VI on Aurora's frame loop.  The game drives its own loop and blocks in
 * VIWaitForRetrace once per field; here that is "present one frame": end the
 * Aurora frame, pump events, run retrace callbacks + alarms, begin the next.
 *
 * Environment (each explained at its function): SOA_FAST, SOA_FAST_UNTIL, SOA_FAST_MID, SOA_FAST_SPEED, SOA_SPEED_HOLD;
 * SOA_FPS_MODE, SOA_INTERP_HOLD; SOA_PAUSE_AT; the logs SOA_FPS=1 and SOA_DRAWLOG=1. */
#include <aurora/aurora.h>
#include <aurora/event.h>
#include <aurora/gfx.h>
#include <dolphin/gx.h>
#include <dolphin/vi.h>
#include <stdio.h>
#include <stdlib.h>
#include <time.h>

#include "gamestate.h"

void soa_os_tick_alarms(void);
void soa_pad_tick(void);
u32 soa_pad_frame(void);
void soa_pad_hold_picture(int k);
void soa_audio_shutdown(void);

static u32 s_retrace;
static VIRetraceCallback s_pre, s_post;
static void* s_next_fb;
static void* s_cur_fb;
static BOOL s_in_frame;

void soa_vi_begin_first_frame(void) { s_in_frame = aurora_begin_frame(); }

void soa_overlay_key(int sdl_scancode);
void soa_snapshot_key(int sdl_scancode);
void soa_snapshot_poll(void);
void soa_warp_key(int sdl_scancode);
void soa_warp_poll(void);
static void soa_fast_toggle(void);
void soa_overlay_draw(unsigned retrace, double secs);
int soa_escmenu_event(const SDL_Event* ev);
void soa_escmenu_draw(void);
void soa_tracker_draw(void);
void soa_loot_draw(void);  /* port/qol/host/loot_ui.cpp */
int soa_escmenu_vsync(void);
/* frame interpolation (interp.cpp): Esc > Video > Frame rate 30 / 60 / 90 / 120 */
int soa_escmenu_fps(void);
int soa_escmenu_refresh_hz(void);
void soa_interp_set_pictures(int n);
int soa_interp_frame_end(void);
void soa_interp_draw(int k);
void soa_interp_skip(void);
int soa_interp_recording(void);
/* the pause (P): see pause_loop */
void soa_interp_force_record(int on);
int soa_interp_have_last(void);
void soa_interp_replay_last(void);
void soa_audio_set_paused(int on); /* audio_pc.c */
void soa_pause_draw(void);         /* debug_overlay.cpp */
static int s_pause_req; /* P pressed: pause as soon as a recorded frame is on screen */
static int s_paused;    /* in pause_loop: the game clock does not move */
static void pause_toggle(void);

static void pump_events(void) {
    const AuroraEvent* ev = aurora_update();
    while (ev != NULL && ev->type != AURORA_NONE) {
        if (ev->type == AURORA_EXIT) {
            fprintf(stderr, "soa: window closed after %u retraces\n", s_retrace);
            soa_audio_shutdown();
            aurora_shutdown();
            exit(0);
        }
        if (ev->type == AURORA_SDL_EVENT && (ev->sdl.type == SDL_EVENT_KEY_DOWN || ev->sdl.type == SDL_EVENT_GAMEPAD_BUTTON_DOWN) &&
            soa_escmenu_event(&ev->sdl)) {
            /* the Esc menu (escmenu.cpp) took it: Esc / pad Back / F11, or any key while it is open */
        } else if (ev->type == AURORA_SDL_EVENT && ev->sdl.type == SDL_EVENT_KEY_DOWN && !ev->sdl.key.repeat) {
            if (ev->sdl.key.scancode == SDL_SCANCODE_SPACE) soa_fast_toggle();
            if (ev->sdl.key.scancode == SDL_SCANCODE_P) pause_toggle();
            soa_overlay_key(ev->sdl.key.scancode);
            soa_snapshot_key(ev->sdl.key.scancode);
            soa_warp_key(ev->sdl.key.scancode);
        }
        ++ev;
    }
}

/* The retrace counter is a 60 Hz clock, as on the console: the game samples it at
 * the top of its loop (sysFrameStartRetrace) and spins in sysFrameFlip until at least one
 * retrace has passed, which only terminates if the count advances by itself. */
static u64 now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (u64)ts.tv_sec * 1000000000ull + (u64)ts.tv_nsec;
}

/* Fast mode: Space cycles the retrace clock
 * x1 -> mid -> fast -> x1, the two multipliers set in Esc > Speed (default x3 and x8, fractions allowed, e.g. x2.5 / x10).
 * The clock is game time: wall time
 * accumulated at the current speed, so changing speed never makes it jump.  The game paces
 * on retraces, so it runs up to that many times faster (bounded by how fast the host renders).
 * Speed hold: in the game states ticked in Esc > Speed (battle command choice, menus, save, map,
 * battle results ...) the Space speed drops to x1 -- input screens where a multiplier only makes the cursor race.  It
 * follows soa_state_stable() (a state must hold 5 retraces), so a one-frame flicker does not change the speed.
 * Vsync is off while Space speed is on, held or not (toggling it at every hold would hitch): the game draws one frame per
 * 2 retraces, so a 60 Hz present cap would hold x8 to x2.
 * SOA_FAST=1 starts in fast mode and disables the hold unless SOA_SPEED_HOLD=1;
 * SOA_FAST_UNTIL=<frame> goes back to x1 at that pad frame;
 * SOA_FAST_MID / SOA_FAST_SPEED override the two multipliers.
 * Not sped up: OSGetTime.  Audio and the DVD drive model follow the game's measured speed (audio_pc.c,
 * dvd_timing.c). */
static u64 s_t0;
static u64 s_wall_last, s_game_ns;
static int s_level;            /* Space: 0 = x1, 1 = mid, 2 = fast */
static double s_speed = 1.0;   /* the Space speed in force (1 while held) */
static int s_hold_off = -1;    /* SOA_FAST without SOA_SPEED_HOLD: no hold */

void soa_escmenu_speed(double* mid, double* fast); /* escmenu.cpp: the two Space multipliers */
int soa_escmenu_speed_hold(int state);             /* escmenu.cpp: 1 = x1 in that soa_state_t */

static u64 game_ns(void) {
    u64 w = now_ns();
    if (s_wall_last == 0) s_wall_last = w;
    if (s_paused) { /* the pause: wall time passes, game time does not */
        s_wall_last = w;
        return s_game_ns;
    }
    s_game_ns += (u64)((double)(w - s_wall_last) * s_speed);
    s_wall_last = w;
    return s_game_ns;
}

static double env_speed(const char* name, double dflt) {
    const char* e = getenv(name);
    return e && atof(e) > 1.0 ? atof(e) : dflt;
}

static double level_mult(int level) {
    double mid = 3.0, fast = 8.0;
    if (level == 0) return 1.0;
    soa_escmenu_speed(&mid, &fast);
    return level == 1 ? env_speed("SOA_FAST_MID", mid) : env_speed("SOA_FAST_SPEED", fast);
}

/* once per retrace: the Space level's multiplier, or x1 while the stable game state is a held one */
static void speed_update(void) {
    static int was_held;
    static long until = -2;
    double want;
    int held = 0;
    if (until == -2) until = getenv("SOA_FAST_UNTIL") != NULL ? atol(getenv("SOA_FAST_UNTIL")) : -1;
    if (until >= 0 && soa_pad_frame() >= (u32)until) {
        until = -1;
        s_level = 0;
        fprintf(stderr, "soa: speed x1 (SOA_FAST_UNTIL)\n");
    }
    want = level_mult(s_level);
    if (s_hold_off < 0) s_hold_off = getenv("SOA_FAST") != NULL && getenv("SOA_SPEED_HOLD") == NULL;
    if (want > 1.0 && !s_hold_off && soa_escmenu_speed_hold(soa_state_stable())) want = 1.0, held = 1;
    if (held != was_held) {
        fprintf(stderr, "soa: speed %s (%s)\n", held ? "held at x1" : "resumed", soa_state_name(soa_state_stable()));
        was_held = held;
    }
    if (want == s_speed) return;
    game_ns();
    s_speed = want;
}

/* Space: x1 -> mid -> fast -> x1 (mid is skipped when it is not between 1 and fast). */
static void soa_fast_toggle(void) {
    double mid = level_mult(1), fast = level_mult(2);
    if (s_level == 0 && mid > 1.0 && mid < fast) s_level = 1;
    else if (s_level < 2) s_level = 2;
    else s_level = 0;
    speed_update();
    fprintf(stderr, "soa: speed x%g%s\n", level_mult(s_level), s_speed != level_mult(s_level) ? " (held at x1 here)" : "");
}

/* SOA_FAST=1: start straight at the fast speed. */
static void soa_fast_start(void) {
    s_level = 2;
    speed_update();
    fprintf(stderr, "soa: speed x%g\n", s_speed);
}

/* the speed in force (overlay); *level = the Space level, *held = 1 while a held state keeps it at x1 */
double soa_vi_speed_now(int* level, int* held) {
    if (level) *level = s_level;
    if (held) *held = s_level > 0 && s_speed == 1.0;
    return s_speed;
}
u32 soa_vi_fast(void) { return s_level > 0; } /* Space fast mode on (sdk/fasttext.c), held or not */

/* Applied from VIWaitForRetrace: the GPU surface exists by then (not at the first
 * clock read, which may precede aurora_initialize). */
static void sync_vsync(void) {
    static int applied = -1;
    int want = s_level == 0 && soa_escmenu_vsync(); /* the Esc menu's VSync setting */
    if (want != applied) {
        aurora_enable_vsync(want);
        applied = want;
    }
}

static u32 clock_retraces(void) {
    if (s_t0 == 0) {
        s_t0 = now_ns();
        if (getenv("SOA_FAST") != NULL) soa_fast_start();
    }
    return (u32)(game_ns() * 60 / 1000000000ull);
}

void soa_check_low_mem(void);

/* SOA_FPS=1: every 5 s print the presented-frame rate against the 60 Hz retrace
 * clock (the game's pacing runs on retraces; a slow renderer drops frames). */
static u32 s_presents; /* aurora_end_frame calls: with frame interpolation several per game frame */
static u64 s_pic_cost;  /* frame interpolation: recent cost of one picture, ns (below) */
static u32 s_pics_dropped;
static void fps_log(void) {
    static int on = -1;
    static u64 t_last;
    static u32 frames, presents;
    if (on < 0) on = getenv("SOA_FPS") != NULL;
    if (!on) return;
    ++frames;
    if (t_last == 0) t_last = now_ns(), presents = s_presents;
    if (now_ns() - t_last >= 5000000000ull) {
        double secs = (now_ns() - t_last) / 1e9;
        fprintf(stderr, "soa: fps %.1f, presented %.1f (retrace %u; in-betweens dropped %u, picture cost %.1f ms)\n", frames / secs,
                (s_presents - presents) / secs, clock_retraces(), s_pics_dropped, s_pic_cost / 1e6);
        s_pics_dropped = 0;
        frames = 0;
        presents = s_presents;
        t_last = now_ns();
    }
}

/* Frame interpolation (interp.cpp; how it works: port/notes/graphics.md).  While it is on the game's GX stream
 * is recorded, and VIWaitForRetrace shows the frame as n pictures: n - 1 in-betweens, then the real frame, spaced
 * evenly over the game frame's two retraces (the real one when the frame's second retrace comes, where the game would
 * start its next frame; so the picture shows half a game frame later than at 30).  The window for them: the game's
 * sysFrameFlip spins until one retrace has passed since the frame's start before it calls VIWaitForRetrace, which
 * would leave a single retrace.  Once the frame is drawn (GXCopyDisp) VIGetRetraceCount answers that retrace at once, so the
 * spin ends and VIWaitForRetrace waits for the second retrace itself, presenting on the way; the game's frames still
 * start every two retraces.  An in-between is only drawn when, presented at its turn, it leaves the next picture the
 * time one picture costs (s_pic_cost: replay + overlays + aurora_end_frame + aurora_begin_frame, which waits for the
 * GPU), so a scene the machine cannot draw n times per game frame drops pictures instead of slowing the game, down to
 * 30 at worst.  While the game records it needs no Aurora frame (its commands only reach the recorder at the
 * frame's end), so aurora_begin_frame, which waits for the GPU to free a frame slot, is put off until the frame's
 * pictures start: the GPU draws the last real picture while the game runs.  Off while Space speed
 * runs, and for a frame after one that could not be shown (minimised window: it is dropped).
 * SOA_FPS_MODE=30|60|90|120 wins over the Esc menu's setting. */
static int s_flip;        /* GXCopyDisp came while recording: the game's frame is drawn */
static int s_begin_late;  /* recording: the Aurora frame begins at the next VIWaitForRetrace */
static u64 s_real_cost;   /* the last real picture's cost so far (its aurora_begin_frame is still to come) */
static u32 s_frame_start; /* the retrace count when the last VIWaitForRetrace returned (= the game's frame start) */

void __real_GXCopyDisp(void* dest, GXBool clear);
void __wrap_GXCopyDisp(void* dest, GXBool clear) {
    __real_GXCopyDisp(dest, clear);
    if (soa_interp_recording()) s_flip = 1;
}

static int interp_pictures(void) {
    static int env = -2;
    int fps;
    if (env == -2) {
        const char* e = getenv("SOA_FPS_MODE");
        env = e != NULL ? atoi(e) : -1;
    }
    fps = env > 0 ? env : soa_escmenu_fps();
    if (s_level != 0) return 1;
    if (soa_escmenu_vsync()) { /* VSync: no more pictures than the display shows (each present would wait for it) */
        int hz = soa_escmenu_refresh_hz();
        if (hz >= 50 && fps > hz + 5) fps = hz + 5;
    }
    return fps >= 115 ? 4 : fps >= 85 ? 3 : fps >= 55 ? 2 : 1;
}

static u64 retrace_game_ns(u32 r) { return ((u64)r * 1000000000ull + 59) / 60; }

static void pic_cost(u64 ns) { s_pic_cost = s_pic_cost == 0 ? ns : (s_pic_cost * 7 + ns) / 8; }

static void wait_game_ns(u64 t) {
    while (game_ns() < t) {
        struct timespec ts = {0, 250000};
        nanosleep(&ts, NULL);
    }
}

/* the ImGui windows on top of every picture */
static void draw_overlays(void) {
    soa_overlay_draw(clock_retraces(), (now_ns() - s_t0) / 1e9);
    soa_tracker_draw();     /* collectible tracker (F4): port/sdk/tracker.cpp */
    soa_loot_draw();        /* the loot booster's note for items past the result screen's 3 lines: port/qol/host/loot_ui.cpp */
    soa_escmenu_draw(); /* Esc menu: port/sdk/escmenu.cpp (last, so it is on top) */
}

/* The pause (P): the game is not run (this
 * function does not return), the game clock (game_ns) does not move, the synth is not rendered (audio_pc.c), so music,
 * effects, voices and every timer continue exactly where they were.  The window stays alive: events are pumped (P resumes,
 * Esc opens the menu, closing the window quits) and the last frame is redrawn from frame interpolation's recorder
 * (interp.cpp: P forces recording, so at 30 fps the pause starts one frame later, once a recorded frame is on screen).
 * Pad input is not read while paused: the game sees nothing pressed.
 * Test hook: SOA_PAUSE_AT=<pad frame>:<seconds> pauses there and resumes after that many seconds, logging
 * "soa: hold frame <frame>p" one second in (shotat.sh then grabs the paused picture as <prefix>_<frame>p.png). */
static unsigned s_pause_test_frame, s_pause_test_ms;
static void pause_toggle(void) {
    s_pause_req = !s_pause_req;
    soa_interp_force_record(s_pause_req);
}

static void pause_loop(void) {
    fprintf(stderr, "soa: paused (frame %u)\n", soa_pad_frame());
    s_paused = 1;
    soa_audio_set_paused(1);
    u64 t_start = now_ns();
    int test_shot = s_pause_test_ms != 0;
    while (s_pause_req) {
        u64 t0 = now_ns();
        if (s_pause_test_ms != 0) {
            if (test_shot && t0 - t_start > 1000000000ull) {
                fprintf(stderr, "soa: hold frame %up\n", s_pause_test_frame);
                test_shot = 0;
            }
            if (t0 - t_start > (u64)s_pause_test_ms * 1000000ull) {
                s_pause_test_ms = 0;
                pause_toggle();
                break;
            }
        }
        if (aurora_begin_frame()) {
            soa_interp_replay_last();
            draw_overlays();
            soa_pause_draw();
            aurora_end_frame();
        }
        pump_events();
        if (now_ns() - t0 < 16000000ull) { /* ~60 pictures a second when VSync does not pace them */
            struct timespec ts = {0, (long)(16000000ull - (now_ns() - t0))};
            nanosleep(&ts, NULL);
        }
    }
    soa_interp_force_record(0);
    soa_audio_set_paused(0);
    s_paused = 0;
    game_ns(); /* resync the wall clock: the pause is not game time */
    fprintf(stderr, "soa: resumed\n");
}

void VIWaitForRetrace(void) {
    static int checked;
    u32 start, target;
    u64 real_cost = 0;
    int n, k;
    fps_log();
    soa_state_poll(); /* port/sdk/gamestate.c, read-only; first so the overlay sees this retrace's state */
    start = clock_retraces();
    speed_update();  /* Space speed, held at x1 in the states ticked in Esc > Speed */
    if (!checked) {
        checked = 1;
        soa_check_low_mem();
    }
    sync_vsync();
    if (s_begin_late) { /* a recorded frame: its Aurora frame begins now */
        u64 t0 = now_ns();
        s_begin_late = 0;
        s_in_frame = aurora_begin_frame();
        if (s_in_frame && s_real_cost != 0) pic_cost(s_real_cost + now_ns() - t0);
        s_real_cost = 0;
    }
    soa_interp_set_pictures(s_in_frame ? interp_pictures() : 1);
    n = soa_interp_frame_end(); /* 0: the frame drew live; else its pictures, the last one the real frame */
    target = start + 1;
    if (n > 0 && s_flip && target < s_frame_start + 2) target = s_frame_start + 2;
    if (s_in_frame) {
        static int hold_all = -1; /* SOA_INTERP_HOLD (screenshots of in-betweens): a hold must not drop the next ones */
        if (hold_all < 0) hold_all = getenv("SOA_INTERP_HOLD") != NULL;
        const u64 end_ns = retrace_game_ns(target), step = retrace_game_ns(2) / (u64)(n > 0 ? n : 1);
        for (k = 1; k < n && s_in_frame; k++) { /* the in-betweens, each at its turn */
            const u64 slot = end_ns - (u64)(n - k) * step, now = game_ns();
            u64 t0, t1;
            if ((now + s_pic_cost > slot ? now + s_pic_cost : slot) + s_pic_cost > slot + step + step / 4 && !hold_all) {
                s_pics_dropped++; /* no time for it and the next picture */
                continue;
            }
            t0 = now_ns();
            soa_interp_draw(k);
            draw_overlays();
            t1 = now_ns();
            wait_game_ns(slot);
            t0 += now_ns() - t1; /* the wait is not cost */
            aurora_end_frame();
            ++s_presents;
            s_in_frame = aurora_begin_frame();
            pic_cost(now_ns() - t0);
            soa_pad_hold_picture(k); /* SOA_INTERP_HOLD=1: screenshots of the in-betweens (pad_input.c) */
        }
    }
    if (s_in_frame) {
        u64 t0 = now_ns(), t1;
        soa_interp_draw(n); /* the real frame (nothing when it drew live) */
        draw_overlays();
        t1 = now_ns();
        if (n > 0) wait_game_ns(retrace_game_ns(target));
        t0 = now_ns() - (t1 - t0);
        aurora_end_frame();
        real_cost = n > 0 ? now_ns() - t0 : 0; /* + aurora_begin_frame, below */
        ++s_presents;
        { /* SOA_DRAWLOG=1 prints the draw-call counts of every presented frame (a frame that draws nothing / far less than its
           * neighbours is a black frame: no screenshot needed); retrace = the 60 Hz game clock, the game runs one frame per 2 of them */
            static int dl = -1;
            if (dl < 0) dl = getenv("SOA_DRAWLOG") != NULL;
            if (dl) {
                const AuroraStats* st = aurora_get_stats();
                fprintf(stderr, "soa: draws frame=%u retrace=%u calls=%u merged=%u pipes queued=%u created=%u\n", (unsigned)soa_pad_frame(), clock_retraces(),
                        st->drawCallCount, st->mergedDrawCallCount, st->queuedPipelines, st->createdPipelines);
            }
        }
    } else {
        soa_interp_skip(); /* not shown (minimised): the recorded frame is dropped, the next one draws live */
    }
    pump_events();
    {
        static int pt = -1;
        if (pt < 0) {
            const char* e = getenv("SOA_PAUSE_AT");
            double sec = 0;
            pt = e != NULL && sscanf(e, "%u:%lf", &s_pause_test_frame, &sec) == 2;
            s_pause_test_ms = pt ? (unsigned)(sec * 1000.0) : 0;
        }
        if (pt && s_pause_test_ms != 0 && !s_pause_req && soa_pad_frame() >= s_pause_test_frame) {
            pt = 0;
            pause_toggle();
        }
    }
    if (s_pause_req && soa_interp_have_last()) pause_loop();
    soa_pad_tick();
    soa_warp_poll(); /* F2 / SOA_WARP: port/sdk/warp.c */
    soa_snapshot_poll(); /* F1 / SOA_SNAP_AT: port/sdk/snapshot.c */
    /* block until the next retrace, like the SDK's VIWaitForRetrace */
    while (clock_retraces() < target) {
        struct timespec ts = {0, 500000};
        nanosleep(&ts, NULL);
    }
    s_retrace = clock_retraces();
    s_frame_start = s_retrace;
    s_flip = 0;
    if (s_pre) s_pre(s_retrace);
    s_cur_fb = s_next_fb;
    soa_os_tick_alarms();
    if (s_post) s_post(s_retrace);
    if (soa_interp_recording()) { /* the next frame only records: its Aurora frame begins when its pictures do */
        s_in_frame = 0;
        s_begin_late = 1;
        s_real_cost = real_cost;
    } else {
        u64 t0 = now_ns();
        s_in_frame = aurora_begin_frame();
        if (real_cost) pic_cost(real_cost + now_ns() - t0);
    }
}

u32 VIGetRetraceCount(void) {
    u32 t = clock_retraces();
    if (s_flip && t < s_frame_start + 1) t = s_frame_start + 1; /* frame interpolation: sysFrameFlip's spin ends (above) */
    if (t > s_retrace) s_retrace = t;
    return s_retrace;
}
u32 VIGetNextField(void) { return s_retrace & 1; }
void* VIGetNextFrameBuffer(void) { return s_next_fb; }
void* VIGetCurrentFrameBuffer(void) { return s_cur_fb; }
void VISetNextFrameBuffer(void* fb) { s_next_fb = fb; }
void VISetBlack(BOOL black) { (void)black; }

VIRetraceCallback VISetPreRetraceCallback(VIRetraceCallback cb) {
    VIRetraceCallback old = s_pre;
    s_pre = cb;
    return old;
}

VIRetraceCallback VISetPostRetraceCallback(VIRetraceCallback cb) {
    VIRetraceCallback old = s_post;
    s_post = cb;
    return old;
}
