/* Game-state detector: what is the game doing right now?  READ-ONLY: it looks at game globals once per retrace
 * (soa_state_poll, from VIWaitForRetrace) and never changes behaviour.
 *
 *   soa_state_t s = soa_state_now();          // this retrace's raw state (no debounce)
 *   soa_state_t t = soa_state_stable();       // the last state that held for >= SOA_STATE_STABLE retraces (the speed holds use it)
 *   const char* n = soa_state_name(s);        // "BATTLE_COMMAND"
 *   const soa_state_info_t* i = soa_state_info();  // raw inputs + detail text + age
 *
 * Env: SOA_STATE_LOG=0 silences the stderr change log; =2 also prints the raw inputs on every change. */
#ifndef SOA_GAMESTATE_H
#define SOA_GAMESTATE_H

#ifdef __cplusplus
extern "C" {
#endif

typedef enum soa_state {
    SOA_ST_UNKNOWN = 0,   /* fallback: the raw inputs are logged */
    SOA_ST_BOOT,          /* start-up, warning/logo pages */
    SOA_ST_ATTRACT,       /* attract movie / title scene intro */
    SOA_ST_TITLE,         /* press start, title menu, new game start */
    SOA_ST_FILE_LOAD,     /* title: load / file select */
    SOA_ST_FIELD_WALK,    /* on foot, the player has control */
    SOA_ST_WORLDMAP_SAIL, /* world map (area 99), the ship is under control */
    SOA_ST_EVENT,         /* script event / cutscene */
    SOA_ST_EVENT_DIALOGUE,/* script event with a message window open */
    SOA_ST_MENU_X,        /* X main menu and its pages */
    SOA_ST_MENU_START,    /* START quick menu / Map screen */
    SOA_ST_SHOP,          /* shop / bounty screens */
    SOA_ST_SAVE,          /* save screen */
    SOA_ST_TRANSITION,    /* area load / leave / fade, battle entry movie */
    SOA_ST_BATTLE_INTRO,  /* battle loading and intro, before the first command */
    SOA_ST_BATTLE_COMMAND,/* player choosing actions */
    SOA_ST_BATTLE_TURN,   /* round planning + turn playing out */
    SOA_ST_BATTLE_RESULTS,/* victory pose, then the exp / gold / level-up screens (field state 4 after the battle) */
    SOA_ST_GAMEOVER,      /* defeat, then the GAME OVER scene (area 90) */
    SOA_ST_SHIPBATTLE_INTRO,   /* ship battle, before the first command window */
    SOA_ST_SHIPBATTLE_COMMAND, /* ship battle, player choosing */
    SOA_ST_SHIPBATTLE_TURN,    /* ship battle, the turn clock runs */
    SOA_ST_SHIPBATTLE_EVENT,   /* ship battle, a script runs between turns / around the fight */
    SOA_ST_SHIPBATTLE_RESULTS, /* after a ship battle: the result screens (field state 4) */
    SOA_ST_ENDING,        /* ending / credits (sys mode 9) */
    SOA_ST_COUNT
} soa_state_t;

#define SOA_STATE_STABLE 5 /* retraces a state must hold to count as stable */

typedef struct soa_state_info {
    soa_state_t state, prev;     /* this retrace / the state before the last change */
    soa_state_t stable;          /* last state that held >= SOA_STATE_STABLE retraces */
    unsigned age;                /* retraces in `state` so far */
    int mode;                    /* sysModeCur: 0/2 boot, 3 title, 6 field, 7 battle, 9 ending */
    int fstate;                  /* field state machine (gGameState[6]) */
    int tstate;                  /* title state (gGameState[3]) */
    int area, letter;            /* fldAreaCur.number / letter ('a'..), 0 before the first area */
    int bmain, bphase, bsub;     /* battle main state / phase / sub-state (valid in mode 7) */
    int event;                   /* gGameFlags[0x21] bit 31: a script runs */
    char detail[64];             /* short human text: "btl m5 p1 s1", "title 11", "qmenu" ... */
} soa_state_info_t;

void soa_state_poll(void);                 /* once per retrace (vi_frame.c) */
soa_state_t soa_state_now(void);
soa_state_t soa_state_stable(void);
const char* soa_state_name(soa_state_t s);
const soa_state_info_t* soa_state_info(void);
/* not in battle and a script event runs */
int soa_state_event_running(void);
/* one line for the debug overlay: "BATTLE_COMMAND (btl m5 p1) a103a" */
int soa_state_overlay_text(char* buf, int n);

#ifdef __cplusplus
}
#endif
#endif
