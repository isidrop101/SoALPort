/* Process entry for the PC port: bring Aurora up, open the disc, then
 * enter the game's own main (renamed soa_game_main by port/include/prelude.h).
 * Disc: argv[1], else $SOA_DISC.
 *   SOA_SCALE=N          opens the window at N x 640x480; SOA_SCALE_DEFAULT=N only where the Esc menu saved no size
 *   SOA_MSAA=1|2|4|8     anti-aliasing;  SOA_ANISO=N  anisotropic filtering
 *   SOA_BG_INPUT=0       no controller input while the window is not focused */
#include <aurora/aurora.h>
#include <aurora/dvd.h>
#include <dolphin/dvd.h>
#include <malloc.h>
#include <ucontext.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

extern uintptr_t OSBaseAddress; /* Aurora: MEM1 start (set by OSInit) */
extern char _end[];              /* end of the executable's .bss (ld) */

/* MEM1 and the executable's data must lie below 2 GB: a 4-byte slot holds the address, and the game also keeps it in s32
 * (port/README.md, "Pointers of 4 bytes").  Called once MEM1 exists (first retrace). */
void soa_check_low_mem(void) {
    uintptr_t mem1_end = OSBaseAddress + MEM1_DEFAULT_SIZE;
    if (OSBaseAddress == 0 || mem1_end > 0x7FFFFFFFull || (uintptr_t)_end > 0x7FFFFFFFull) {
        fprintf(stderr, "soa: FATAL: MEM1 %#lx..%#lx / .bss end %p must be below 2 GB "
                        "(port/README.md, \"Pointers of 4 bytes\")\n",
                (unsigned long)OSBaseAddress, (unsigned long)mem1_end, (void*)_end);
        abort();
    }
    fprintf(stderr, "soa: MEM1 %#lx..%#lx, .bss end %p: below 2 GB\n", (unsigned long)OSBaseAddress,
            (unsigned long)mem1_end, (void*)_end);
}

void soa_game_main(void);
void soa_vi_begin_first_frame(void);

static void log_cb(AuroraLogLevel level, const char* module, const char* msg, unsigned int len) {
    static const char* names[] = {"DEBUG", "INFO", "WARNING", "ERROR", "FATAL"};
    static const char card_status[] = "Failed to get status of file at idx: ";
    /* The game's save scan calls CARDGetStatus on all 127 directory slots, and
     * Aurora logs an ERROR for every empty one: noise, said once. */
    if (level == LOG_ERROR && strcmp(module, "aurora::card") == 0 && len >= sizeof(card_status) - 1 &&
        strncmp(msg, card_status, sizeof(card_status) - 1) == 0) {
        static int said;
        if (!said++)
            fprintf(stderr, "[aurora ERROR aurora::card] %s%.*s (one per empty card slot; the rest are not shown)\n",
                    card_status, (int)(len - (sizeof(card_status) - 1)), msg + sizeof(card_status) - 1);
        return;
    }
    fprintf(stderr, "[aurora %s %s] %s\n", names[level <= LOG_FATAL ? level : LOG_FATAL], module, msg);
    if (level == LOG_FATAL) {
        fflush(stderr);
        abort();
    }
}

/* The game runs on a stack carved from the low heap (below 4 GB, like MEM1), via
 * ucontext on the main thread: a game pointer to a local then also fits a 32-bit
 * slot (the resource code parks stack descriptors in disc ResEnt slots). */
#define SOA_GAME_STACK (16u * 1024 * 1024)
static ucontext_t s_host_ctx, s_game_ctx;

static void game_entry(void) {
    soa_game_main();
}

void soa_pad_setup(void);

#include "../qol/host/qol.h"
void soa_escmenu_config(AuroraConfig* cfg);

int main(int argc, char* argv[]) {
    soa_qol_init(); /* port/qol: which options are on (Esc > QoL, SOA_QOL) */
    const char* disc = argc > 1 ? argv[1] : getenv("SOA_DISC");
    AuroraConfig cfg = {0};
    cfg.appName = "Skies of Arcadia Legends";
    cfg.logCallback = log_cb;
    cfg.logLevel = LOG_INFO;
    cfg.vsync = true;
    {
        /* Aurora renders at the window's pixel size (the window is resizable): SOA_SCALE=N
         * opens it at N x 640x480 (default 1, which the runs without a window rely on).  Without SOA_SCALE the Esc menu's
         * saved window size wins (soa_escmenu_config below), then SOA_SCALE_DEFAULT (play.sh: 2). */
        const char* sc = getenv("SOA_SCALE");
        if (sc == NULL) sc = getenv("SOA_SCALE_DEFAULT");
        int n = sc ? atoi(sc) : 1;
        if (n < 1 || n > 8) n = 1;
        cfg.windowWidth = 640 * n;
        cfg.windowHeight = 480 * n;
    }
    {
        /* SOA_MSAA=N (1/2/4/8): multisample anti-aliasing, off by default (Aurora's 1).
         * Texture anisotropy is Aurora's default 16x (SOA_ANISO=N overrides it). */
        const char* ms = getenv("SOA_MSAA");
        const char* an = getenv("SOA_ANISO");
        if (ms) cfg.msaa = (uint32_t)atoi(ms);
        if (an) cfg.maxTextureAnisotropy = (uint16_t)atoi(an);
    }
    soa_escmenu_config(&cfg); /* <user dir>/soa_settings.ini (port/sdk/escmenu.cpp); an env variable above still wins */
    /* headless runs (Xvfb) use Mesa's lavapipe: VK_ICD_FILENAMES=.../lvp_icd.x86_64.json */
    cfg.allowCpuAdapter = true;
    /* controller input also while the window is not focused.  Joystick only (SDL hint); the keyboard still needs focus.
     * SOA_BG_INPUT=0 turns it off. */
    {
        const char* bg = getenv("SOA_BG_INPUT");
        cfg.allowJoystickBackgroundEvents = !(bg && bg[0] == '0');
    }
    cfg.mem1Size = MEM1_DEFAULT_SIZE;
    cfg.mem2Size = ARAM_DEFAULT_SIZE;
    /* MEM1 below 4 GB: Aurora callocs MEM1 on Linux; with mmap off for
     * blocks up to 32 MB glibc serves it from the brk heap, which follows the
     * (non-PIE) executable in the low address space.  Every game heap is carved
     * out of MEM1, so a game pointer then fits the 32-bit slots of the disc
     * formats. */
    mallopt(M_MMAP_THRESHOLD, 32 * 1024 * 1024);
    aurora_initialize(argc, argv, &cfg);
    soa_pad_setup();
    if (!disc || !aurora_dvd_open(disc)) {
        fprintf(stderr, "soa: cannot open disc '%s' (pass the " SOA_VERSION " ISO/RVZ as argv[1] or $SOA_DISC)\n",
                disc ? disc : "(none)");
        aurora_shutdown(); /* else the open window hangs on exit ("not responding") */
        return 1;
    }
    if (memcmp(DVDGetCurrentDiskID(), SOA_VERSION, 6) != 0) { /* the program's tables and text are those of one version */
        fprintf(stderr, "soa: '%s' is %.6s, this build is for " SOA_VERSION "\n", disc, (const char*)DVDGetCurrentDiskID());
        aurora_shutdown();
        return 1;
    }
    fprintf(stderr, "soa: disc %s open, entering game main\n", disc);
    soa_vi_begin_first_frame();
    {
        void* stack = malloc(SOA_GAME_STACK);
        if (stack == NULL || (uintptr_t)stack + SOA_GAME_STACK > 0xFFFFFFFFull) {
            fprintf(stderr, "soa: FATAL: game stack %p not below 4 GB\n", stack);
            abort();
        }
        getcontext(&s_game_ctx);
        s_game_ctx.uc_stack.ss_sp = stack;
        s_game_ctx.uc_stack.ss_size = SOA_GAME_STACK;
        s_game_ctx.uc_link = &s_host_ctx;
        makecontext(&s_game_ctx, game_entry, 0);
        fprintf(stderr, "soa: game stack %p..%p\n", stack, (char*)stack + SOA_GAME_STACK);
        swapcontext(&s_host_ctx, &s_game_ctx);
    }
    fprintf(stderr, "soa: game main returned\n");
    aurora_shutdown();
    return 0;
}
