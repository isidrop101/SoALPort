/* Sound output for the PC port: AxioDL musyx (MUSY_TARGET_PC) renders
 * 5 ms cycles (sndPCRender); a thread of our own feeds them to an SDL3 audio stream, at the game's
 * speed when the game is sped up (musyx's own SDL adapter is bound to real time).
 *
 * Thread model.  The game is single-threaded, but on the GameCube two things
 * interrupt it: the AI/DSP interrupt (MusyX's synth tick, which calls the game's
 * stream callback sndStreamWantData) and the DVD interrupt (read callbacks such as
 * the streamer's sndStreamDvdDone).  The game guards its shared sound state with
 * OSDisableInterrupts/OSRestoreInterrupts.  On PC those two "interrupts" are real
 * threads (the render thread, Aurora's DVD worker), so:
 *   - one process-wide RECURSIVE mutex stands for "interrupts disabled";
 *   - musyx takes it for every hwDisableIrq (all public snd* APIs), via
 *     sndPCSetSynchronization, and the render thread around each sndPCRender;
 *   - OSDisableInterrupts/OSEnableInterrupts/OSRestoreInterrupts take/drop it,
 *     with a per-thread "EE" flag so nested Disable/Restore pairs behave like the
 *     MSR[EE] bit (one acquisition per disabled period, Restore(level) honoured);
 *   - the game's async DVD read callbacks run under it (a trampoline around
 *     DVDReadAsyncPrio, linked with -Wl,--wrap), so a completion can never land
 *     inside a game critical section, as on hardware.
 * Rendering on the main thread, once per retrace, would need no locks, but the game
 * has load loops that never reach VIWaitForRetrace, and the music would starve in them.
 *
 * Environment:
 *   SOA_AUDIO=0          no output device (musyx still runs)
 *   SOA_AUDIO_RATE=N     mix rate (default: the device's own rate)
 *   SOA_AUDIO_WAV=path   also write everything rendered to a 16-bit WAV
 *   SOA_AUDIO_LOG=1      log every sound group push (failures are always logged) and each speed path change;
 *                        =2 also a line per second: nominal / measured game speed, audio ratio, path, mute, and each BGM
 *                        tempo change of mode 3
 *   SOA_AUDIO_SPEED_MODE=0|1|2|3  speed audio mode when the game is sped up (below); default 1
 * Tests:
 *   SOA_AUDIO_TEST_TONE=hz  replace the mix by a 1 s on / 1 s off sine in game time (port/tools/audiospeed.py tone)
 *   SOA_AUDIO_MODE_AT="s:mode,s:mode"  change the speed mode s seconds after start
 *   SOA_AUDIO_RATIO=r    force the audio ratio of modes 0 / 1 / 3 to r, for a host too slow to run the game that fast
 * Runs without a window use SDL's disk driver, never the real device: SDL_AUDIO_DRIVER=disk
 * SDL_AUDIO_DISK_OUTPUT_FILE=<file>. */
#include <SDL3/SDL.h>
#include <dolphin/dvd.h>
#include <dolphin/os.h>
#include <math.h>
#include <musyx/musyx.h>
#include <musyx/pc.h>
#include <pthread.h>
#include <stdatomic.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "gamestate.h"

/* ---- "interrupts disabled" = one recursive mutex ------------------------ */
static pthread_mutex_t s_irq;
static pthread_once_t s_irq_once = PTHREAD_ONCE_INIT;
static _Thread_local int t_irq_off; /* this thread's EE bit is clear */

static void irq_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&s_irq, &a);
    pthread_mutexattr_destroy(&a);
}

void soa_irq_enter(void) {
    pthread_once(&s_irq_once, irq_init);
    pthread_mutex_lock(&s_irq);
}

void soa_irq_leave(void) { pthread_mutex_unlock(&s_irq); }

BOOL OSDisableInterrupts(void) {
    if (t_irq_off)
        return FALSE;
    soa_irq_enter();
    t_irq_off = 1;
    return TRUE;
}

BOOL OSEnableInterrupts(void) {
    if (!t_irq_off)
        return TRUE;
    t_irq_off = 0;
    soa_irq_leave();
    return FALSE;
}

BOOL OSRestoreInterrupts(BOOL level) {
    return level ? OSEnableInterrupts() : OSDisableInterrupts();
}

/* ---- DVD read callbacks under the lock ----------------------------------- */
/* Side table: the game's callback per in-flight DVDFileInfo. */
#define SOA_DVD_SLOTS 64
static struct {
    DVDFileInfo* fi;
    DVDCallback cb;
} s_dvd[SOA_DVD_SLOTS];
static pthread_mutex_t s_dvd_lock = PTHREAD_MUTEX_INITIALIZER;

BOOL soa_dvd_read_raw(DVDFileInfo* fi, void* addr, s32 len, s32 off, DVDCallback cb, s32 prio); /* dvd_shadow.c */

static void dvd_trampoline(s32 result, DVDFileInfo* fi) {
    DVDCallback cb = NULL;
    pthread_mutex_lock(&s_dvd_lock);
    for (int i = 0; i < SOA_DVD_SLOTS; i++) {
        if (s_dvd[i].fi == fi) {
            cb = s_dvd[i].cb;
            s_dvd[i].fi = NULL;
            break;
        }
    }
    pthread_mutex_unlock(&s_dvd_lock);
    if (cb != NULL) {
        BOOL lvl = OSDisableInterrupts();
        cb(result, fi);
        OSRestoreInterrupts(lvl);
    }
}

BOOL __wrap_DVDReadAsyncPrio(DVDFileInfo* fi, void* addr, s32 len, s32 off, DVDCallback cb, s32 prio) {
    int slot = -1;
    if (cb != NULL) {
        pthread_mutex_lock(&s_dvd_lock);
        for (int i = 0; i < SOA_DVD_SLOTS; i++) {
            if (s_dvd[i].fi == fi) { /* a stale entry for a reused DVDFileInfo */
                slot = i;
                break;
            }
            if (slot < 0 && s_dvd[i].fi == NULL)
                slot = i;
        }
        if (slot >= 0) {
            s_dvd[slot].fi = fi;
            s_dvd[slot].cb = cb;
        }
        pthread_mutex_unlock(&s_dvd_lock);
        if (slot < 0) /* table full: run unguarded rather than lose the read */
            fprintf(stderr, "soa: audio_pc: DVD trampoline table full, callback unguarded\n");
    }
    return soa_dvd_read_raw(fi, addr, len, off, slot >= 0 ? dvd_trampoline : cb, prio);
}

/* ---- the streamer's ADPCM coefficients are disc data ---------------------
 * sndStreamOpenLR (snd_driver.c) memcpy's the 16 coefficients straight out
 * of the big-endian `.dsp` header into SndStreamSrc.coef, and sndStreamBegin
 * hands that array to sndStreamADPCMParameter.  They are swapped here, at the one
 * door they all pass. */
void __real_sndStreamADPCMParameter(SND_STREAMID stid, SND_ADPCMSTREAM_INFO* info);

void __wrap_sndStreamADPCMParameter(SND_STREAMID stid, SND_ADPCMSTREAM_INFO* info) {
    SND_ADPCMSTREAM_INFO host;
    const u8* b = (const u8*)info;
    if (info == NULL) {
        __real_sndStreamADPCMParameter(stid, info);
        return;
    }
    for (int i = 0; i < 16; i++)
        (&host.coefTab[0][0])[i] = (s16)((b[2 * i] << 8) | b[2 * i + 1]);
    __real_sndStreamADPCMParameter(stid, &host);
}

/* ---- MusyX memory comes from the host, not the game's heap --------------
 * The game hands sndSetHooks an OSAllocClearFromHeap/OSFreeToHeap pair on the
 * main heap.  GC MusyX allocates a fixed block there at sndInit and keeps samples
 * in ARAM; AxioDL's PC musyx allocates per group push (materialised sections and
 * an uploaded copy of every referenced sample: ~5.5 MB for the boot banks alone),
 * too much for a MEM1 heap sized for the GameCube.  musyx memory never enters a
 * game pointer slot, so the host allocator is safe (and zeroed, like the game's hook). */
static void* soa_snd_malloc(size_t n) { return calloc(1, n ? n : 1); }

void __real_sndSetHooks(SND_HOOKS* hooks);

void __wrap_sndSetHooks(SND_HOOKS* hooks) {
    SND_HOOKS host = {soa_snd_malloc, free};
    (void)hooks;
    __real_sndSetHooks(&host);
}

/* ---- a sound group the PC musyx rejects is reported, not silently dropped -- */
bool __real_sndPushGroup(void* prj, u16 gid, void* samples, void* sdir, void* pool);

u32 __wrap_sndPushGroup(void* prj, u16 gid, void* samples, void* sdir, void* pool) {
    bool ok = __real_sndPushGroup(prj, gid, samples, sdir, pool);
    if (!ok || getenv("SOA_AUDIO_LOG") != NULL)
        fprintf(stderr, "soa: audio: sndPushGroup(gid %u) %s\n", gid, ok ? "ok" : "FAILED (group not decoded)");
    return ok;
}

/* ---- bool returns, read by the game as 32-bit ---------------------------
 * AxioDL musyx returns C `bool` where the GC SDK returned a BOOL (s32), and the
 * game's prototypes say u32/s32.  On x86-64 only %al carries a bool: clang emits
 * e.g. `cmp $-1,%eax; setne %al` for sndSeqGetValid, so an INVALID id comes back
 * as 0xFFFFFF00 = "valid" and the game never recycles its SE slots.  Each API the
 * game links is wrapped to return a clean 0/1 in the full register. */
#define SOA_BOOL_WRAP(name, params, args)                                      \
    bool __real_##name params;                                                 \
    u32 __wrap_##name params { return __real_##name args ? 1u : 0u; }
SOA_BOOL_WRAP(sndPopGroup, (void), ())
SOA_BOOL_WRAP(sndSeqGetValid, (SND_SEQID id), (id))
SOA_BOOL_WRAP(sndSeqSetMidiCtrl, (SND_SEQID id, u8 ch, u8 ctrl, u8 v), (id, ch, ctrl, v))
SOA_BOOL_WRAP(sndStreamActivate, (SND_STREAMID id), (id))
#undef SOA_BOOL_WRAP

/* ---- aux effect setup runs under the "interrupts disabled" lock -----------
 * sndAuxCallback{Prepare,UpdateSettings,Shutdown}* do not take hwDisableIrq, but
 * they free and re-allocate the delay lines the render thread's aux callback is
 * reading (ReverbHIModify = free + Create).  The render cycle holds the lock, so
 * taking it here serialises them.  The game's SE trigger calls
 * UpdateSettings on every sound effect with unchanged settings; the delay lines
 * are only rebuilt when a setting differs from the last one applied (a rebuild
 * also clears the reverb tail). */
bool __real_sndAuxCallbackPrepareReverbHI(SND_AUX_REVERBHI* p);
bool __real_sndAuxCallbackShutdownReverbHI(SND_AUX_REVERBHI* p);
bool __real_sndAuxCallbackUpdateSettingsReverbHI(SND_AUX_REVERBHI* p);
bool __real_sndAuxCallbackPrepareChorus(SND_AUX_CHORUS* p);
bool __real_sndAuxCallbackShutdownChorus(SND_AUX_CHORUS* p);

static struct {
    SND_AUX_REVERBHI* rev;
    float s[6];
    int valid;
} s_rv;

static void rv_snapshot(SND_AUX_REVERBHI* p) {
    s_rv.rev = p;
    s_rv.s[0] = p->coloration;
    s_rv.s[1] = p->time;
    s_rv.s[2] = p->mix;
    s_rv.s[3] = p->damping;
    s_rv.s[4] = p->preDelay;
    s_rv.s[5] = p->crosstalk;
}

u32 __wrap_sndAuxCallbackPrepareReverbHI(SND_AUX_REVERBHI* p) {
    bool r;
    soa_irq_enter();
    r = __real_sndAuxCallbackPrepareReverbHI(p);
    s_rv.valid = r;
    rv_snapshot(p);
    soa_irq_leave();
    return r ? 1u : 0u;
}

u32 __wrap_sndAuxCallbackShutdownReverbHI(SND_AUX_REVERBHI* p) {
    bool r;
    soa_irq_enter();
    s_rv.valid = 0;
    r = __real_sndAuxCallbackShutdownReverbHI(p);
    soa_irq_leave();
    return r ? 1u : 0u;
}

u32 __wrap_sndAuxCallbackUpdateSettingsReverbHI(SND_AUX_REVERBHI* p) {
    bool r = TRUE;
    soa_irq_enter();
    if (!(s_rv.valid && s_rv.rev == p && s_rv.s[0] == p->coloration && s_rv.s[1] == p->time &&
          s_rv.s[2] == p->mix && s_rv.s[3] == p->damping && s_rv.s[4] == p->preDelay &&
          s_rv.s[5] == p->crosstalk)) {
        r = __real_sndAuxCallbackUpdateSettingsReverbHI(p);
        /* Modify frees then Creates; a rejected setting leaves no delay lines */
        s_rv.valid = r;
        rv_snapshot(p);
        if (!r) /* lines were freed and not rebuilt: keep the render thread off them */
            p->tempDisableFX = TRUE;
    }
    soa_irq_leave();
    return r ? 1u : 0u;
}

u32 __wrap_sndAuxCallbackPrepareChorus(SND_AUX_CHORUS* p) {
    bool r;
    soa_irq_enter();
    r = __real_sndAuxCallbackPrepareChorus(p);
    soa_irq_leave();
    return r ? 1u : 0u;
}

u32 __wrap_sndAuxCallbackShutdownChorus(SND_AUX_CHORUS* p) {
    bool r;
    soa_irq_enter();
    r = __real_sndAuxCallbackShutdownChorus(p);
    soa_irq_leave();
    return r ? 1u : 0u;
}

/* ---- optional WAV capture of the rendered mix ---------------------------- */
static FILE* s_wav;
static u32 s_wav_rate, s_wav_ch, s_wav_bytes;

static void wav_header(void) {
    u8 h[44];
    u32 v;
#define PUT32(o, x) (v = (x), h[o] = v, h[o + 1] = v >> 8, h[o + 2] = v >> 16, h[o + 3] = v >> 24)
#define PUT16(o, x) (h[o] = (u8)(x), h[o + 1] = (u8)((x) >> 8))
    memcpy(h, "RIFF", 4);
    PUT32(4, 36 + s_wav_bytes);
    memcpy(h + 8, "WAVEfmt ", 8);
    PUT32(16, 16);
    PUT16(20, 1);
    PUT16(22, s_wav_ch);
    PUT32(24, s_wav_rate);
    PUT32(28, s_wav_rate * s_wav_ch * 2);
    PUT16(32, s_wav_ch * 2);
    PUT16(34, 16);
    memcpy(h + 36, "data", 4);
    PUT32(40, s_wav_bytes);
#undef PUT32
#undef PUT16
    fseek(s_wav, 0, SEEK_SET);
    fwrite(h, 1, sizeof(h), s_wav);
    fseek(s_wav, 0, SEEK_END);
}

/* ---- speed audio ----------------------------------------
 * The game's clock can be sped up (Space, port/sdk/vi_frame.c: the 60 Hz retrace clock = wall time x speed).  Left alone the
 * synth stays real-time and every sound drifts out of sync; a battle SE that the game waits on (btlEffCmdSeRequestTask state 3,
 * param flag 0x8000: sndStreamBusy(handle) until the sequence ends) takes S times longer than the rest of the battle.
 * Esc > Speed picks one of four (soa_audio_set_speed_mode; env SOA_AUDIO_SPEED_MODE):
 *   0 Speed up           the synth is rendered at the game's speed, the audio is resampled (pitch rises with the speed)
 *   1 Speed up, keep pitch   the same, then a time-stretch (Signalsmith, audio_stretch.cpp) brings the pitch back  [default]
 *   2 Only BGM           the synth stays real-time, so the BGM is untouched; sound effects and voices are muted while the
 *                        game runs faster than x1, and the game's waits on them are answered "finished" (sndStreamBusy
 *                        wrapper) in battle states
 *   3 Music at x1        mode 1 (the synth at the game's speed, then the pitch-keeping stretch), and the BGM sequence's tempo
 *                        is divided by the same ratio (sndSeqSpeed, 256 = the song's own tempo): the stretch speeds it back
 *                        up, so the music plays at its normal tempo and pitch while effects and voices follow the game.
 *                        Envelopes, vibrato and reverb tails are synth time, so they are still compressed: the music
 *                        sounds drier / shorter-noted as the speed rises (bgm_tempo_step)
 * Per 5 ms cycle the render thread does, under the "interrupts disabled" lock: render -> (band-limited resample | stretch |
 * nothing) -> master gain -> WAV capture -> the device's SDL stream, which is kept to <= 40 ms of WALL time queued.  At x1
 * (ratio exactly 1.0) the middle step is skipped.
 *
 * The ratio follows the game's ACTUAL rate, not the nominal multiplier: if the host cannot reach x8 the game lags its clock
 * and audio at x8 would run ahead.  soa_pad_frame() (one per VIWaitForRetrace) over wall time measures it; the nominal
 * speed (soa_vi_speed_now) is the ceiling and x1 the floor.  The ratio in force is ramped (~100 ms) so a speed hold at x1
 * (menus, battle commands) does not make the pitch jump. */
double soa_vi_speed_now(int* level, int* held); /* vi_frame.c, read only */
u32 soa_pad_frame(void);                         /* pad_input.c */
void sndStop(u32 id);                            /* the game's: BGM 1, voices 0x10/0x11, SE >= 0x100 */

void* soa_resample_new(int channels); /* audio_stretch.cpp */
void soa_resample_free(void* rs);
void soa_resample_reset(void* rs);
int soa_resample_process(void* rs, const s16* in, int n_in, double ratio, s16* out, int cap);
void* soa_stretch_new(int channels, int rate);
void soa_stretch_free(void* st);
void soa_stretch_reset(void* st);
void soa_stretch_process(void* st, const s16* in, int n_in, s16* out, int n_out);

static volatile int s_speed_mode = -1;
static atomic_int s_audio_paused; /* the pause (P, vi_frame.c): the synth is not rendered, so music / effects / voices stop where they are */
static volatile double s_ratio = 1.0; /* the ratio in force (audio thread), for soa_audio_ratio_now() */
static atomic_int s_mute_se, s_mute_str; /* mode 2: effects / voice streams are muted */
static int s_audio_log;


static double mono_s(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec + (double)ts.tv_nsec * 1e-9;
}

int soa_audio_speed_mode(void) {
    if (s_speed_mode < 0) {
        const char* e = getenv("SOA_AUDIO_SPEED_MODE");
        int m = e != NULL ? atoi(e) : 1;
        s_speed_mode = m < 0 ? 0 : m > 3 ? 3 : m;
    }
    return s_speed_mode;
}

static void set_speed_mode(int mode) { s_speed_mode = mode < 0 ? 0 : mode > 3 ? 3 : mode; }

/* Esc menu: 0 = speed up, 1 = speed up keeping the pitch (default), 2 = only the BGM, 3 = music at x1.  SOA_AUDIO_SPEED_MODE wins (headless
 * runs: the menu applies its saved setting at the first frame) */
void soa_audio_set_speed_mode(int mode) {
    if (getenv("SOA_AUDIO_SPEED_MODE") == NULL) set_speed_mode(mode);
}

void soa_audio_set_paused(int on) { atomic_store(&s_audio_paused, on != 0); }

/* the audio ratio in force (1.0 = real time), for a status line */
double soa_audio_ratio_now(void) { return s_ratio; }

/* The game's actual speed relative to real time, >= 1 and <= the nominal multiplier.  Also scales the modelled disc time
 * (dvd_timing.c).  Any thread. */
double soa_audio_game_rate(void) {
    static pthread_mutex_t lock = PTHREAD_MUTEX_INITIALIZER;
    static double meas = 1.0, w_t, prev_nom = 1.0;
    static u32 w_f;
    double nom = soa_vi_speed_now(NULL, NULL), r;
    if (nom <= 1.0001) {
        prev_nom = 1.0;
        return 1.0;
    }
    pthread_mutex_lock(&lock);
    {
        double t = mono_s();
        u32 f = soa_pad_frame();
        if (nom != prev_nom) { /* a new nominal speed: assume it until a window says otherwise */
            meas = nom;
            w_t = t;
            w_f = f;
        } else if (t - w_t >= 0.15) {
            /* the game runs one frame per >= 2 retraces: 30 per second at x1.  A window with NO frame is a load / a loop that never
             * reaches VIWaitForRetrace, not a slow game: the last measurement stands. */
            if (f != w_f) meas += ((double)(u32)(f - w_f) / (30.0 * (t - w_t)) - meas) * 0.5;
            w_t = t;
            w_f = f;
        }
        prev_nom = nom;
        r = meas < 1.0 ? 1.0 : meas > nom ? nom : meas;
    }
    pthread_mutex_unlock(&lock);
    return r;
}

/* ---- user volume (the Esc menu, port/sdk/escmenu.cpp) -------------------
 * Master: a gain on the final mix, applied to the cycle buffer before it is queued (and before the WAV capture).
 * Music / Effects / Voice: the game plays BGM and sound effects as MusyX sequences (sndSeqPlayEx + sndSeqVolume,
 * src/game/sound/) and voice as ADPCM streams (sndStreamMixParameterEx: only m01-m04 of the
 * streams are music, the rest is voice).  The volume the game asks for is remembered per handle and scaled by the
 * category's level; a slider change re-sends it.  A sequence is music when it is sndBgmHandle / sndBgmPushedHandle.
 * Levels are percent, 100 = the game unchanged.  Speed mode 2 forces effects and voices to 0 while sped up. */
extern u32 sndBgmHandle, sndBgmPushedHandle;
static int s_audio_inited; /* sndInit ran: the snd* APIs may be called */
static volatile int s_vol_master = 100, s_vol_music = 100, s_vol_se = 100, s_vol_voice = 100;

void __real_sndSeqVolume(u8 volume, u16 time, SND_SEQID seqId, u8 mode);
void __real_sndStreamMixParameterEx(SND_STREAMID stid, u8 vol, u8 pan, u8 span, u8 auxa, u8 auxb);

#define SOA_VOL_SLOTS 32
static struct {
    SND_SEQID id;
    u8 vol, mode, used;
} s_seqvol[SOA_VOL_SLOTS];
static struct {
    SND_STREAMID id;
    u8 vol, pan, span, auxa, auxb, used;
} s_strvol[8];

static int seq_level(SND_SEQID id) {
    if (id == sndBgmHandle || id == sndBgmPushedHandle) return s_vol_music;
    return atomic_load(&s_mute_se) ? 0 : s_vol_se;
}
static int str_level(void) { return atomic_load(&s_mute_str) ? 0 : s_vol_voice; }
static u8 scale_vol(u8 v, int pct) { return (u8)((v * pct + 50) / 100); }

void __wrap_sndSeqVolume(u8 volume, u16 time, SND_SEQID seqId, u8 mode) {
    int i, slot = -1;
    soa_irq_enter(); /* the audio thread re-sends these tables when the speed mute changes */
    for (i = 0; i < SOA_VOL_SLOTS; i++) {
        if (s_seqvol[i].used && s_seqvol[i].id == seqId) {
            slot = i;
            break;
        }
        if (slot < 0 && !s_seqvol[i].used) slot = i;
    }
    if (slot < 0) slot = (int)(seqId % SOA_VOL_SLOTS); /* full: recycle */
    s_seqvol[slot].id = seqId;
    s_seqvol[slot].vol = volume;
    s_seqvol[slot].mode = mode;
    s_seqvol[slot].used = 1;
    __real_sndSeqVolume(scale_vol(volume, seq_level(seqId)), time, seqId, mode);
    soa_irq_leave();
}

void __wrap_sndStreamMixParameterEx(SND_STREAMID stid, u8 vol, u8 pan, u8 span, u8 auxa, u8 auxb) {
    int i, slot = -1;
    soa_irq_enter();
    for (i = 0; i < 8; i++) {
        if (s_strvol[i].used && s_strvol[i].id == stid) {
            slot = i;
            break;
        }
        if (slot < 0 && !s_strvol[i].used) slot = i;
    }
    if (slot < 0) slot = (int)(stid % 8);
    s_strvol[slot].id = stid;
    s_strvol[slot].vol = vol;
    s_strvol[slot].pan = pan;
    s_strvol[slot].span = span;
    s_strvol[slot].auxa = auxa;
    s_strvol[slot].auxb = auxb;
    s_strvol[slot].used = 1;
    __real_sndStreamMixParameterEx(stid, scale_vol(vol, str_level()), pan, span, auxa, auxb);
    soa_irq_leave();
}

/* Re-sends the remembered volumes: only to sequences still valid and not fading out (a CONTINUE would cancel the
 * game's STOP / PAUSE / MUTE), over 100 ms.  Any thread. */
static void resend_levels(int seq, int str) {
    int i;
    if (!s_audio_inited) return;
    soa_irq_enter();
    if (seq)
        for (i = 0; i < SOA_VOL_SLOTS; i++) {
            if (!s_seqvol[i].used) continue;
            if (!sndSeqGetValid(s_seqvol[i].id)) {
                s_seqvol[i].used = 0;
                continue;
            }
            if ((s_seqvol[i].mode & SND_SEQVOL_MODEMASK) == SND_SEQVOL_CONTINUE)
                __real_sndSeqVolume(scale_vol(s_seqvol[i].vol, seq_level(s_seqvol[i].id)), 100, s_seqvol[i].id, SND_SEQVOL_CONTINUE);
        }
    if (str)
        for (i = 0; i < 8; i++)
            if (s_strvol[i].used)
                __real_sndStreamMixParameterEx(s_strvol[i].id, scale_vol(s_strvol[i].vol, str_level()), s_strvol[i].pan,
                                               s_strvol[i].span, s_strvol[i].auxa, s_strvol[i].auxb);
    soa_irq_leave();
}

/* Game thread (the Esc menu draws from VIWaitForRetrace). */
void soa_audio_set_volumes(int master, int music, int se, int voice) {
    int seq = music != s_vol_music || se != s_vol_se, str = voice != s_vol_voice;
    s_vol_master = master;
    s_vol_music = music;
    s_vol_se = se;
    s_vol_voice = voice;
    resend_levels(seq, str);
}

/* Mode 3 (audio thread, once per cycle): the BGM sequence's tempo = 256 / ratio, so the stretch that follows brings it
 * back to its own tempo.  256 (the song's tempo: the game never sets one) in every other mode, at x1 and while a skip
 * runs.  A sequence that stops being the BGM (pushed for a battle, replaced) gets 256 back. */
static void bgm_tempo_step(int mode, double ratio) {
    static SND_SEQID applied_id = SND_ID_ERROR;
    static u16 applied_spd = 256;
    SND_SEQID id = sndBgmHandle;
    u16 spd = 256;
    if (!s_audio_inited) return;
    if (mode == 3 && ratio > 1.0) {
        double v = 256.0 / ratio + 0.5;
        spd = (u16)(v < 1.0 ? 1.0 : v);
    }
    if (id == applied_id && spd == applied_spd) return;
    soa_irq_enter();
    if (applied_id != SND_ID_ERROR && applied_id != id && applied_spd != 256 && sndSeqGetValid(applied_id))
        sndSeqSpeed(applied_id, 256);
    if (id != SND_ID_ERROR && sndSeqGetValid(id)) sndSeqSpeed(id, spd);
    soa_irq_leave();
    if (s_audio_log >= 2 && spd != applied_spd) fprintf(stderr, "soa: audio: BGM %08x tempo %u/256 (ratio %.3f)\n", (unsigned)id, spd, ratio);
    applied_id = id;
    applied_spd = spd;
}

/* Mode 2's mute: effects while the game is sped up; voices too, except in the states that stream music (boot / title /
 * attract / ending: m01-m04 are ADPCM streams like the voices, and the stream API does not say which is which). */
static int music_stream_state(void) {
    switch (soa_state_stable()) {
    case SOA_ST_BOOT:
    case SOA_ST_ATTRACT:
    case SOA_ST_TITLE:
    case SOA_ST_FILE_LOAD:
    case SOA_ST_ENDING:
        return 1;
    default:
        return 0;
    }
}

static int battle_state(void) {
    switch (soa_state_stable()) {
    case SOA_ST_BATTLE_INTRO:
    case SOA_ST_BATTLE_COMMAND:
    case SOA_ST_BATTLE_TURN:
    case SOA_ST_BATTLE_RESULTS:
    case SOA_ST_SHIPBATTLE_INTRO:
    case SOA_ST_SHIPBATTLE_COMMAND:
    case SOA_ST_SHIPBATTLE_TURN:
    case SOA_ST_SHIPBATTLE_EVENT:
    case SOA_ST_SHIPBATTLE_RESULTS:
        return 1;
    default:
        return 0;
    }
}

/* ---- the game's waits on a sound ------------------------------------------
 * sndStreamBusy answers SE handles (id >= 0x100) with sndSeqGetValid = REAL time.  Fine while the synth runs at game speed;
 * in mode 2 an SE the game waits on (battle magic / specials, btlEffCmdSeRequestTask) outlasts the battle by the
 * speed factor.  So, in a battle state, while the game is faster than x1: stop the SE and say "finished".  Only in battle:
 * the field emitters (snd_emitter.c) restart a sound whenever it reports finished, so a global answer
 * would retrigger them every frame.  Every caller is outside snd_driver.c, so --wrap sees them. */
s32 __real_sndStreamBusy(u32 id);

/* SOA_AUDIO_LOG=1: how long the game waited on each SE it polled, in game frames and wall time (the 0x8000 waits of battle
 * magic / specials: a wait that lasts the same number of frames at every speed is a synth that follows the game). */
static void busy_trace(u32 id, s32 busy) {
    static struct {
        u32 id, f0;
        double t0;
    } w[8];
    static int next;
    int i;
    if (!s_audio_log || id < 0x100) return;
    for (i = 0; i < 8; i++)
        if (w[i].id == id) break;
    if (i == 8) {
        if (!busy) return;
        i = next++ & 7;
        w[i].id = id;
        w[i].f0 = soa_pad_frame();
        w[i].t0 = mono_s();
        return;
    }
    if (busy) return;
    fprintf(stderr, "soa: audio: SE wait id 0x%X: %u game frames, %.2f s wall, nominal x%.2f, mode %d\n", id, soa_pad_frame() - w[i].f0,
            mono_s() - w[i].t0, soa_vi_speed_now(NULL, NULL), soa_audio_speed_mode());
    w[i].id = 0;
}

s32 __wrap_sndStreamBusy(u32 id) {
    int se = id >= 0x100;
    s32 b;
    if (se && soa_audio_speed_mode() == 2 && soa_vi_speed_now(NULL, NULL) > 1.0001 && battle_state()) {
        b = __real_sndStreamBusy(id);
        if (b != 0) {
            sndStop(id);
            if (s_audio_log)
                fprintf(stderr, "soa: audio: SE wait id 0x%X answered done and stopped (frame %u, nominal x%.2f, mode %d)\n", id,
                        soa_pad_frame(), soa_vi_speed_now(NULL, NULL), soa_audio_speed_mode());
        }
        return 0;
    }
    b = __real_sndStreamBusy(id);
    busy_trace(id, b);
    return b;
}

/* ---- the render thread ------------------------------------------------------ */
static SDL_AudioStream* s_dev;  /* the device stream (SDL_OpenAudioDeviceStream) */
static void* s_resamp;          /* mode 0 */
static void* s_stretch;         /* mode 1 */
static pthread_t s_thread;
static atomic_int s_run;
static int s_thread_on;
static u32 s_mix_rate, s_mix_ch;
static size_t s_fade_left;         /* frames of fade-in left after a path change */

enum { PATH_DRY, PATH_RESAMPLE, PATH_STRETCH };

static void post_output(s16* out, size_t frames) {
    size_t k, n = frames * s_mix_ch;
    int g = s_vol_master;
    if (s_fade_left) {
        size_t f;
        for (f = 0; f < frames && s_fade_left; f++) {
            float gf = 1.0f - (float)s_fade_left / 128.0f;
            s_fade_left--;
            for (k = 0; k < s_mix_ch; k++) out[f * s_mix_ch + k] = (s16)((float)out[f * s_mix_ch + k] * gf);
        }
    }
    if (g != 100)
        for (k = 0; k < n; k++) out[k] = (s16)((s32)out[k] * g / 100);
    if (s_wav) {
        static u32 since;
        s_wav_bytes += (u32)fwrite(out, 1, frames * s_wav_ch * sizeof(s16), s_wav);
        since += (u32)frames;
        if (since >= s_wav_rate) { /* every second: keep the header current */
            since = 0;
            wav_header();
            fflush(s_wav);
        }
    }
    if (!SDL_PutAudioStreamData(s_dev, out, (int)(frames * s_mix_ch * sizeof(s16)))) atomic_store(&s_run, 0);
}

static void* audio_thread(void* unused) {
    s16 buf[480 * 8], out[480 * 8 * 2]; /* SAL_PC_MAX_FRAMES x SAL_PC_MAX_CHANNELS (96 kHz / 200, 8 ch) */
    SND_PC_RENDER_INFO info = sndPCGetRenderInfo();
    size_t frames = (info.mixRate + 199) / 200;
    int ch = (int)info.channels, path = PATH_DRY, mute = 0, mode;
    int cycle_bytes = (int)(frames * (size_t)ch * sizeof(s16));
    double cur = 1.0, t_prev = mono_s(), t_log = t_prev, t_want_mute = 0, acc = 0.0;
    int log_cycles = 0;
    double tone_hz = getenv("SOA_AUDIO_TEST_TONE") != NULL ? atof(getenv("SOA_AUDIO_TEST_TONE")) : 0.0;
    /* test hook: SOA_AUDIO_RATIO=r forces the ratio of modes 0 / 1 / 3 (a tempo measurement where the host cannot run the game
     * that fast; the sound is then out of step with the game) */
    double force_ratio = getenv("SOA_AUDIO_RATIO") != NULL ? atof(getenv("SOA_AUDIO_RATIO")) : 0.0;
    u64 tone_pos = 0;
    double t_cpu = 0.0, t_start = t_prev, mode_at[8][2];
    int mode_at_n = 0, mode_at_i = 0;
    (void)unused;
    if (getenv("SOA_AUDIO_MODE_AT") != NULL) { /* "seconds:mode,..." after the render thread starts (tests of a mode change while playing) */
        const char* q = getenv("SOA_AUDIO_MODE_AT");
        while (mode_at_n < 8 && sscanf(q, "%lf:%lf", &mode_at[mode_at_n][0], &mode_at[mode_at_n][1]) == 2) {
            mode_at_n++;
            if ((q = strchr(q, ',')) == NULL) break;
            q++;
        }
    }
    SDL_SetCurrentThreadPriority(SDL_THREAD_PRIORITY_HIGH);
    while (atomic_load(&s_run)) {
        double now = mono_s(), dt = now - t_prev, nom = soa_vi_speed_now(NULL, NULL), target;
        int queued, want_mute, mute_str, np;
        t_prev = now;
        if (dt > 0.1) dt = 0.1;
        if (atomic_load(&s_audio_paused)) { /* paused: nothing rendered, the device plays the queue out then silence */
            SDL_Delay(5);
            continue;
        }
        if (mode_at_n > 0 && now - t_start >= mode_at[mode_at_i][0]) { /* test hook: SOA_AUDIO_MODE_AT="10:2,20:0" */
            set_speed_mode((int)mode_at[mode_at_i][1]);
            fprintf(stderr, "soa: audio: speed mode -> %d (test schedule)\n", (int)mode_at[mode_at_i][1]);
            if (++mode_at_i >= mode_at_n) mode_at_n = 0;
        }
        mode = soa_audio_speed_mode();
        /* mode 2 mutes effects while the game runs faster than x1 (unmute only after 150 ms at x1: no flapping) */
        want_mute = mode == 2 && nom > 1.0001;
        if (want_mute) t_want_mute = now;
        mute = want_mute || (atomic_load(&s_mute_se) && now - t_want_mute < 0.15);
        mute_str = mute && !music_stream_state();
        if (mute != atomic_load(&s_mute_se) || mute_str != atomic_load(&s_mute_str)) {
            int cse = mute != atomic_load(&s_mute_se), cstr = mute_str != atomic_load(&s_mute_str);
            atomic_store(&s_mute_se, mute);
            atomic_store(&s_mute_str, mute_str);
            resend_levels(cse, cstr);
        }
        /* the ratio: the game's actual rate (modes 0, 1 and 3), 1 in mode 2 and while a skip runs */
        target = mode == 2 ? 1.0 : force_ratio >= 1.0 ? force_ratio : soa_audio_game_rate();
        cur += (target - cur) * (1.0 - exp(-dt / 0.04));
        if (fabs(cur - target) < 0.004 * target) cur = target;
        s_ratio = cur;
        np = cur == 1.0 ? PATH_DRY : mode == 1 || mode == 3 ? PATH_STRETCH : PATH_RESAMPLE;
        bgm_tempo_step(mode, cur);
        queued = SDL_GetAudioStreamQueued(s_dev);
        if (queued < 0) break;
        if (queued >= cycle_bytes * 8) { /* <= 40 ms of WALL time queued */
            SDL_Delay(1);
            continue;
        }
        if (np != path) {
            if (np == PATH_STRETCH) soa_stretch_reset(s_stretch), acc = 0.0;
            if (np == PATH_RESAMPLE) soa_resample_reset(s_resamp);
            s_fade_left = 128;
            if (s_audio_log) fprintf(stderr, "soa: audio: path %d -> %d (ratio %.3f, mode %d)\n", path, np, cur, mode);
            path = np;
        }
        {
            bool ok;
            soa_irq_enter();
            ok = sndPCRender(buf, frames);
            soa_irq_leave();
            if (!ok) break;
        }
        if (tone_hz > 0.0) { /* test hook: a 1 s on / 1 s off sine in GAME time instead of the mix */
            size_t k;
            int c;
            for (k = 0; k < frames; k++, tone_pos++) {
                double t = (double)tone_pos / (double)s_mix_rate;
                s16 v = fmod(t, 2.0) < 1.0 ? (s16)(8000.0 * sin(6.283185307179586 * tone_hz * t)) : 0;
                for (c = 0; c < ch; c++) buf[k * (size_t)ch + (size_t)c] = v;
            }
        }
        if (path == PATH_DRY) {
            post_output(buf, frames);
        } else if (path == PATH_RESAMPLE) {
            int n = soa_resample_process(s_resamp, buf, (int)frames, cur, out, (int)(sizeof(out) / ((size_t)ch * sizeof(s16))));
            if (n > 0) post_output(out, (size_t)n);
        } else {
            int n_out;
            acc += (double)frames / cur;
            n_out = (int)acc;
            if (n_out < 1) n_out = 1;
            acc -= n_out;
            if (n_out > (int)sizeof(out) / (ch * (int)sizeof(s16))) n_out = (int)sizeof(out) / (ch * (int)sizeof(s16));
            soa_stretch_process(s_stretch, buf, (int)frames, out, n_out);
            post_output(out, (size_t)n_out);
        }
        log_cycles++;
        if (s_audio_log >= 2 && now - t_log >= 1.0) {
            struct timespec cts;
            double cpu;
            clock_gettime(CLOCK_THREAD_CPUTIME_ID, &cts);
            cpu = (double)cts.tv_sec + (double)cts.tv_nsec * 1e-9;
            fprintf(stderr, "soa: audio: nominal x%.2f game x%.2f ratio %.3f mode %d path %d cycles/s %.0f cpu %.0f%% mute %d/%d\n", nom,
                    soa_audio_game_rate(), cur, mode, path, log_cycles / (now - t_log), 100.0 * (cpu - t_cpu) / (now - t_log),
                    atomic_load(&s_mute_se), atomic_load(&s_mute_str));
            t_cpu = cpu;
            t_log = now;
            log_cycles = 0;
        }
    }
    atomic_store(&s_run, 0);
    return NULL;
}

/* Opens the device paused, before sndInit: the mix rate / layout from SOA_AUDIO_RATE or the
 * device, handed to sndPCConfigure. */
static int audio_open(const SND_PC_CONFIG* preferred, SND_PC_CONFIG* obtained) {
    SND_PC_CONFIG sel = *preferred;
    SDL_AudioSpec device, input;
    if (sel.mixRate && (sel.mixRate < 8000 || sel.mixRate > 96000)) return 0;
    if (!SDL_InitSubSystem(SDL_INIT_AUDIO)) return 0;
    s_dev = SDL_OpenAudioDeviceStream(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, NULL, NULL, NULL);
    if (!s_dev) {
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
        return 0;
    }
    if (!SDL_GetAudioDeviceFormat(SDL_GetAudioStreamDevice(s_dev), &device, NULL)) goto fail;
    if (!sel.mixRate) sel.mixRate = (u32)(device.freq < 8000 ? 8000 : device.freq > 96000 ? 96000 : device.freq);
    if (!sel.channels) sel.channels = device.channels == 4 || device.channels == 6 || device.channels == 8 ? (u32)device.channels : 2;
    input = (SDL_AudioSpec){SDL_AUDIO_S16, (int)sel.channels, (int)sel.mixRate};
    if (!SDL_SetAudioStreamFormat(s_dev, &input, NULL) || !sndPCConfigure(&sel)) goto fail;
    *obtained = sel;
    s_mix_rate = sel.mixRate;
    s_mix_ch = sel.channels;
    return 1;
fail:
    SDL_DestroyAudioStream(s_dev);
    s_dev = NULL;
    SDL_QuitSubSystem(SDL_INIT_AUDIO);
    return 0;
}

static int audio_start(void) {
    if (s_thread_on) return 0;
    s_resamp = soa_resample_new((int)s_mix_ch);
    s_stretch = soa_stretch_new((int)s_mix_ch, (int)s_mix_rate);
    if (!s_resamp || !s_stretch) return 0;
    atomic_store(&s_run, 1);
    if (pthread_create(&s_thread, NULL, audio_thread, NULL) != 0) return 0;
    s_thread_on = 1;
    SDL_ResumeAudioStreamDevice(s_dev);
    return 1;
}

/* joins the render thread and closes the device: before SDL_Quit, and before sndQuit (the thread calls sndPCRender) */
static void audio_stop(void) {
    atomic_store(&s_run, 0);
    if (s_thread_on) {
        pthread_join(s_thread, NULL);
        s_thread_on = 0;
    }
    if (s_resamp) soa_resample_free(s_resamp), s_resamp = NULL;
    if (s_stretch) soa_stretch_free(s_stretch), s_stretch = NULL;
    if (s_dev) {
        SDL_DestroyAudioStream(s_dev);
        s_dev = NULL;
        SDL_QuitSubSystem(SDL_INIT_AUDIO);
    }
    s_ratio = 1.0;
    atomic_store(&s_mute_se, 0);
    atomic_store(&s_mute_str, 0);
}

/* ---- sndInit / sndQuit wrappers: open, start and stop the device --------- */
s32 __real_sndInit(u8 voices, u8 music, u8 sfx, u8 studios, u32 flags, u32 aramSize);
void __real_sndQuit(void);
static int s_audio_on;

s32 __wrap_sndInit(u8 voices, u8 music, u8 sfx, u8 studios, u32 flags, u32 aramSize) {
    s32 rc;
    const char* e = getenv("SOA_AUDIO");
    const char* wav = getenv("SOA_AUDIO_WAV");
    SND_PC_CONFIG want = {0, 2}, got = {0, 0};

    sndPCSetSynchronization(soa_irq_enter, soa_irq_leave);
    if ((e = getenv("SOA_AUDIO_RATE")) != NULL)
        want.mixRate = (u32)atoi(e);
    if ((e = getenv("SOA_AUDIO_LOG")) != NULL)
        s_audio_log = atoi(e) > 1 ? 2 : 1;
    soa_audio_speed_mode();
    e = getenv("SOA_AUDIO");
    if (e == NULL || strcmp(e, "0") != 0) {
        if (audio_open(&want, &got)) {
            s_audio_on = 1;
        } else {
            fprintf(stderr, "soa: audio: no output device; sound is rendered nowhere\n");
        }
    }
    if (!s_audio_on) {
        got.mixRate = want.mixRate ? want.mixRate : 32000;
        got.channels = 2;
        sndPCConfigure(&got);
    }
    rc = __real_sndInit(voices, music, sfx, studios, flags, aramSize);
    if (wav != NULL && *wav != '\0' && (s_wav = fopen(wav, "wb")) != NULL) {
        s_wav_rate = got.mixRate;
        s_wav_ch = got.channels;
        wav_header();
    }
    s_audio_inited = 1;
    if (s_audio_on && !audio_start()) {
        fprintf(stderr, "soa: audio: starting the render thread failed\n");
        audio_stop();
        s_audio_on = 0;
    }
    fprintf(stderr, "soa: audio: sndInit(voices %u, music %u, sfx %u, studios %u, aram 0x%X) -> %s, %u Hz, %u ch%s, speed mode %d\n",
            voices, music, sfx, studios, aramSize, s_audio_on ? "SDL3 stream" : "no device", got.mixRate,
            got.channels, s_wav ? ", WAV capture on" : "", soa_audio_speed_mode());
    return rc;
}

void __wrap_sndQuit(void) {
    audio_stop(); /* the render thread first: it calls into musyx */
    s_audio_inited = 0;
    memset(s_seqvol, 0, sizeof(s_seqvol));
    memset(s_strvol, 0, sizeof(s_strvol));
    __real_sndQuit();
    s_audio_on = 0;
    if (s_wav) {
        wav_header();
        fclose(s_wav);
        s_wav = NULL;
    }
}

/* Window closed: stop and join the render thread and destroy its stream
 * BEFORE aurora_shutdown() runs SDL_Quit, or the thread polls a freed stream. */
void soa_audio_shutdown(void) {
    if (s_audio_on) {
        audio_stop();
        s_audio_on = 0;
    }
}
