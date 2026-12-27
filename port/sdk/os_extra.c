/* OS gaps Aurora does not implement (port/tools/api_gap.py): interrupts, alarms,
 * IPL font (stubbed), sound mode, reset, misc. */
#include <dolphin/os.h>
#include <dolphin/os/OSAlarm.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

/* ---- interrupts: OSDisable/Enable/RestoreInterrupts live in audio_pc.c (a
 * recursive lock shared with the MusyX render thread and DVD callbacks). */

/* ---- alarms: side table (the game's OSAlarm storage is sized for the GC
 * layout, so nothing is written into it).  Ticked once per VIWaitForRetrace. */
typedef struct {
    OSAlarm* alarm;
    OSAlarmHandler handler;
    OSTime fire, period;
} SoaAlarm;
static SoaAlarm s_alarms[16];

void OSCreateAlarm(OSAlarm* alarm) { (void)alarm; }

static SoaAlarm* slot(OSAlarm* a, int make) {
    SoaAlarm* free_ = NULL;
    for (int i = 0; i < 16; i++) {
        if (s_alarms[i].alarm == a) return &s_alarms[i];
        if (!s_alarms[i].alarm && !free_) free_ = &s_alarms[i];
    }
    if (make && free_) { free_->alarm = a; return free_; }
    if (make) { fprintf(stderr, "soa: alarm table full\n"); abort(); }
    return NULL;
}

void OSSetPeriodicAlarm(OSAlarm* alarm, OSTime start, OSTime period, OSAlarmHandler handler) {
    SoaAlarm* s = slot(alarm, 1);
    s->handler = handler;
    s->fire = start + period;
    s->period = period;
}

void OSSetAlarm(OSAlarm* alarm, OSTime tick, OSAlarmHandler handler) {
    SoaAlarm* s = slot(alarm, 1);
    s->handler = handler;
    s->fire = OSGetTime() + tick;
    s->period = 0;
}

void OSCancelAlarm(OSAlarm* alarm) {
    SoaAlarm* s = slot(alarm, 0);
    if (s) memset(s, 0, sizeof *s);
}

void soa_os_tick_alarms(void) {
    OSTime now = OSGetTime();
    for (int i = 0; i < 16; i++) {
        SoaAlarm* s = &s_alarms[i];
        if (!s->alarm || !s->handler || now < s->fire) continue;
        OSAlarmHandler h = s->handler;
        OSAlarm* a = s->alarm;
        if (s->period > 0) {
            while (s->fire <= now) s->fire += s->period;
        } else {
            memset(s, 0, sizeof *s);
        }
        {   /* an alarm is an interrupt on hardware: run it with "interrupts off" */
            BOOL lvl = OSDisableInterrupts();
            h(a, NULL);
            OSRestoreInterrupts(lvl);
        }
    }
}

/* ---- IPL font: stubbed (the BIOS font is not on the disc). -------------- */
u16 OSGetFontEncode(void) { return 0; /* OS_FONT_ENCODE_ANSI */ }
u32 OSLoadFont(OSFontHeader* fontData, void* tmp) {
    (void)tmp;
    static int warned;
    if (!warned++) fprintf(stderr, "soa: OSLoadFont stubbed (no IPL font on PC yet)\n");
    if (fontData) memset(fontData, 0, sizeof *fontData);
    return 0;
}
char* OSGetFontTexel(const char* string, void* image, s32 pos, s32 stride, s32* width) {
    (void)image; (void)pos; (void)stride;
    if (width) *width = 0;
    return (char*)(string && *string ? string + 1 : string);
}

/* ---- misc ---------------------------------------------------------------- */
static u32 s_sound_mode = 1; /* OS_SOUND_MODE_STEREO */
u32 OSGetSoundMode(void) { return s_sound_mode; }

/* The Japanese version only asks for bit 28, a development kit (gp_check.c): a retail console has it clear. */
u32 OSGetConsoleType(void) { return 1; }

/* The language of a European console: the European version asks for it at boot and after a reset (0 English, 1 German, 2 French,
 * 3 Spanish, include/game/sys/sot.h).  The Esc menu's Language tab sets it; SOA_LANGUAGE=0..3 wins. */
static u8 s_language;
void soa_os_set_language(int language) { s_language = (u8)(language >= 0 && language <= 3 ? language : 0); }
u8 OSGetLanguage(void) {
    const char* e = getenv("SOA_LANGUAGE");
    return e != NULL && e[0] >= '0' && e[0] <= '3' ? (u8)(e[0] - '0') : s_language;
}
void OSSetSoundMode(u32 mode) { s_sound_mode = mode; }
/* The console's reset button: Esc > Quit > "Reset to title" (escmenu.cpp) presses it for one read.  The game's own
 * soft reset follows: sysPumpResetButton (post-retrace callback) sees the release, sysCheckDiscReset (or a latch while
 * the card is busy) ends the frame loop, sysShutdown + a warm sysReset bring up the title (the game-over path). */
static int s_reset_press;
void soa_os_press_reset(void) { s_reset_press = 1; }
BOOL OSGetResetButtonState(void) {
    BOOL r = s_reset_press;
    s_reset_press = 0;
    return r;
}
void OSResetSystem(int reset, u32 resetCode, BOOL forceMenu) {
    fprintf(stderr, "soa: OSResetSystem(%d, 0x%x, %d) -> exit\n", reset, resetCode, forceMenu);
    exit(0);
}
u32 OSGetConsoleSimulatedMemSize(void) { return 24u * 1024 * 1024; }
u32 OSGetStackPointer(void) {
    /* Only sysPanic (game/sys/main.c) uses it, to walk the PPC back chain: the host stack has none, so the walk gets
     * no frame and prints the message only. */
    return 0;
}
void PPCSync(void) {}

/* __OSCurrHeap (the SDK's current-heap variable, read by the game's own
 * region-B copy of OSAlloc) is region-C data: DATA2C emits it, and without
 * DATA2C gen_stubs' placeholder defines it.  Either way Aurora's OSAlloc.cpp
 * (same function names as the game's copy) is not pulled into the link. */

/* OS_BUS_CLOCK lives in GC low memory (0x800000F8); game code reads it through
 * mwcc absolute-address declarations (AT_ADDRESS, neutralised on PC by
 * port/include/dolphin/hw_regs.h) to scale OSTime.  Aurora's OSGetTime ticks
 * at OS_BUS_CLOCK / 4 with the same constant. */
u32 BusClock = OS_BUS_CLOCK;

/* OSReport / OSVReport: Aurora compiles its own out (#if 0 in OSReport.cpp), and the
 * game calls OSReport from OSCheckHeap & co.  Plain stderr. */
#include <stdarg.h>
#include <stdio.h>
void OSVReport(const char* msg, va_list list) { vfprintf(stderr, msg, list); }
void OSReport(const char* msg, ...) {
    va_list args;
    va_start(args, msg);
    OSVReport(msg, args);
    va_end(args);
}

/* OSFatal: the GC version reprograms VI and draws the message
 * on a red screen, then spins forever.  On PC: print the message (sysPanic's "msg file:line"
 * text) plus a host backtrace, then abort. */
#include <execinfo.h>
void OSFatal(GXColor fg, GXColor bg, const char* msg) {
    void* bt[32];
    int n;
    (void)fg;
    (void)bg;
    fprintf(stderr, "\nsoa: OSFatal: %s\n", msg != NULL ? msg : "(null)");
    n = backtrace(bt, 32);
    backtrace_symbols_fd(bt, n, 2);
    fflush(stderr);
    abort();
}
