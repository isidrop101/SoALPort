/* F1 "snapshot save": write the CURRENT game state to a .gci for a save editor.
 * A PC-only debugging aid; not a game save
 * (the file is not meant to be loaded by the game -- it carries no banner).
 *
 *   F1                      take a snapshot now (Aurora key event, see vi_frame.c pump_events)
 *   SOA_SNAP_AT=f1[,f2..]   snapshot when the presented-frame counter (the SOA_PAD_SCRIPT
 *                           one) reaches f1, f2, ...
 *   SOA_SNAP_DIR=DIR        output dir (default ~/Documents/soa-snapshots)
 *   SOA_SNAP_NAME=PREFIX    file name prefix (default "snap"): PREFIX-YYYYMMDD-HHMMSS.gci
 *
 * Runs from VIWaitForRetrace (soa_snapshot_poll), i.e. on the game's own thread between two
 * frames -- the same point where pad/alarms run -- never from the SDL event itself.  It calls the
 * game's saveDataPack (the payload the real save screen writes) on a scratch game-heap block that
 * it frees at once; saveDataPack only READS the live globals (gCharaWork, fldAreaCur, fldShipSave,
 * gGameFlags, the event block), so no game state, card API state or menu state is touched.  Then
 * the in-save-screen steps are reproduced in a private buffer: place id, play seconds, the file
 * stamp, SAVE_BLOB_TO_BE (port/sdk/saveblob.c, host -> GameCube big-endian image), the XOR
 * checksum (saveCardImageBuild), and the GCI wrapper (0x40 header + 0x1440 banner area + payload
 * + pad to 0x6000, like the real 24640-byte files).
 *
 * Limits (what a snapshot is NOT):
 *  - mid-battle the party's hp/exp are the battle's own copy and are written back only at the end
 *    (sbWorkWriteBack / the result screen); a snapshot in a battle shows the pre-battle party.
 *  - the place id is events[0x2C] in a field (what the in-field save screen uses) and always 60
 *    on the world map (the real screen derives it from the terrain under the ship).
 *  - on the world map the live ship position is "Pos2" (payload 0x1704), not "Ship pos" (0x16E8, the
 *    frozen last on-foot position): see report_positions, which prints both on every snapshot.
 *  - the banner / icon are left zero (the header says "no banner"). */
#include <errno.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <SDL3/SDL_scancode.h>

void* saveDataPack(void);
void memFree(void*);
int playTimeSeconds(void);
void soa_saveblob_swap(void* payload);

#define PAYLOAD 0x3200
#define GCI_HDR 0x40
#define PAYLOAD_AT (GCI_HDR + 0x1440)
#define GCI_SIZE (GCI_HDR + 0x6000)

static int s_pending;
static unsigned s_frame;

static void put_be32(uint8_t* p, uint32_t v) {
    p[0] = v >> 24;
    p[1] = v >> 16;
    p[2] = v >> 8;
    p[3] = v;
}

static void put_be16(uint8_t* p, unsigned v) {
    p[0] = v >> 8;
    p[1] = v;
}

static int mkdirs(char* path) {
    char* p;
    for (p = path + 1; *p; p++) {
        if (*p == '/') {
            *p = 0;
            if (mkdir(path, 0777) != 0 && errno != EEXIST) {
                *p = '/';
                return -1;
            }
            *p = '/';
        }
    }
    return mkdir(path, 0777) != 0 && errno != EEXIST ? -1 : 0;
}

/* Build the 24640-byte GCI in `out` (host-order payload `pl` is consumed: swapped in place). */
static void build_gci(uint8_t* out, uint8_t* pl, time_t now, const char* fname) {
    struct tm tm;
    uint32_t sum = 0;
    unsigned i;
    int secs = playTimeSeconds();
    unsigned area;
    uint16_t place;

    localtime_r(&now, &tm);
    memcpy(&area, pl + 0x16B0, 4);
    place = area == 99 ? 60 : (uint16_t)(uint8_t)pl[0x30C8 + 0x2C];
    memcpy(pl + 0x31E8, &place, 2);                    /* d->pad31E8: place id */
    memcpy(pl + 0x31EC, &secs, 4);                     /* d->unk31EC: play seconds */
    {
        uint16_t year = (uint16_t)(tm.tm_year + 1900); /* the 10-byte ResDate stamp (dateNow) */
        memcpy(pl + 0x31F2, &year, 2);
        pl[0x31F4] = (uint8_t)(tm.tm_mon + 1);
        pl[0x31F5] = (uint8_t)tm.tm_mday;
        pl[0x31F6] = (uint8_t)tm.tm_hour;
        pl[0x31F7] = (uint8_t)tm.tm_min;
        pl[0x31F8] = (uint8_t)tm.tm_sec;
        pl[0x31F9] = (uint8_t)tm.tm_wday;
        pl[0x31FA] = pl[0x31FB] = 0;
    }
    soa_saveblob_swap(pl);
    for (i = 0; i < 0x31FC / 4; i++) {                 /* XOR of native u32 words == the BE image's XOR bytes */
        uint32_t w;
        memcpy(&w, pl + 4 * i, 4);
        sum ^= w;
    }
    memcpy(pl + 0x31FC, &sum, 4);

    memset(out, 0, GCI_SIZE);
    memcpy(out + 0, SOA_VERSION, 6);
    out[6] = 0xFF;
    out[7] = 0x00;                                     /* no banner / icon */
    strncpy((char*)out + 8, fname, 31);
    put_be32(out + 0x28, (uint32_t)(now - 946684800)); /* seconds since 2000-01-01 */
    put_be32(out + 0x2C, 0);                           /* image address */
    put_be16(out + 0x30, 0);
    put_be16(out + 0x32, 0);
    out[0x34] = 0x04;                                  /* permission: public */
    out[0x35] = 0;
    put_be16(out + 0x36, 4);                           /* first block */
    put_be16(out + 0x38, 3);                           /* blocks */
    put_be16(out + 0x3A, 0xFFFF);
    put_be32(out + 0x3C, 0);                           /* comment address */
    snprintf((char*)out + GCI_HDR, 32, "Skies of Arcadia Legends");
    snprintf((char*)out + GCI_HDR + 32, 32, "SNAPSHOT %04d-%02d-%02d %02d:%02d", tm.tm_year + 1900, tm.tm_mon + 1,
             tm.tm_mday, tm.tm_hour, tm.tm_min);
    memcpy(out + PAYLOAD_AT, pl, PAYLOAD);
}

/* Which of the two saved positions is the live one.  saveDataPack copies BOTH halves of
 * fldShipSave and the real save screen refreshes neither (no code writes them at save time):
 *   +0x38 "pos"  (payload 0x16E8) = the field player (fldAct_objPlayerAct,
 *                 fld_player_main.c): on the world map it is the LAST ON-FOOT position, frozen;
 *   +0x54 "pos2" (payload 0x1704) = the sailing ship (fldShipStepBody /
 *                 fldShipStep write it every frame, fld_ship_main.c).
 * This line states which pair to read. */
static void report_positions(const uint8_t* pl) {
    float p[3], p2[3];
    int area;
    memcpy(&area, pl + 0x16B0, 4);
    memcpy(p, pl + 0x16E8, 12);
    memcpy(p2, pl + 0x1704, 12);
    fprintf(stderr, "soa: snapshot area %d: %s pos2 (%.1f %.1f %.1f)  other pos (%.1f %.1f %.1f) = %s\n", area,
            area == 99 ? "SHIP" : "last ship", p2[0], p2[1], p2[2], p[0], p[1], p[2],
            area == 99 ? "last on-foot, frozen" : "the field player (live)");
}

static int take_snapshot(void) {
    static uint8_t gci[GCI_SIZE];
    uint8_t pl[PAYLOAD];
    char dir[512], path[640], fname[48];
    const char* d = getenv("SOA_SNAP_DIR");
    const char* pfx = getenv("SOA_SNAP_NAME");
    const char* home = getenv("HOME");
    time_t now = time(NULL);
    struct tm tm;
    void* g;
    FILE* fh;
    int n;

    g = saveDataPack();
    if (g == NULL) {
        fprintf(stderr, "soa: snapshot failed: saveDataPack returned NULL (game heap full?)\n");
        return -1;
    }
    memcpy(pl, g, PAYLOAD);
    memFree(g);
    report_positions(pl);

    if (d == NULL || d[0] == 0) {
        snprintf(dir, sizeof dir, "%s/Documents/soa-snapshots", home ? home : ".");
    } else {
        snprintf(dir, sizeof dir, "%s", d);
    }
    if (mkdirs(dir) != 0) {
        fprintf(stderr, "soa: snapshot failed: cannot create %s: %s\n", dir, strerror(errno));
        return -1;
    }
    localtime_r(&now, &tm);
    if (pfx == NULL || pfx[0] == 0) pfx = "snap";
    for (n = 0;; n++) {
        char stamp[24];
        strftime(stamp, sizeof stamp, "%Y%m%d-%H%M%S", &tm);
        if (n == 0) {
            snprintf(path, sizeof path, "%s/%s-%s.gci", dir, pfx, stamp);
        } else {
            snprintf(path, sizeof path, "%s/%s-%s-%d.gci", dir, pfx, stamp, n);
        }
        if (access(path, F_OK) != 0) break;
    }
    snprintf(fname, sizeof fname, SOA_VERSION_JP ? "EA_LEGEND.SNAP" : "SA_LEGENDS.SNAP");
    build_gci(gci, pl, now, fname);
    fh = fopen(path, "wb");
    if (fh == NULL || fwrite(gci, 1, GCI_SIZE, fh) != GCI_SIZE) {
        fprintf(stderr, "soa: snapshot failed: cannot write %s: %s\n", path, strerror(errno));
        if (fh) fclose(fh);
        return -1;
    }
    fclose(fh);
    fprintf(stderr, "soa: snapshot -> %s\n", path);
    fflush(stderr);
    return 0;
}

/* from pump_events: F1 key-down */
void soa_snapshot_key(int sdl_scancode) {
    if (sdl_scancode == SDL_SCANCODE_F1) s_pending = 1;
}

/* from VIWaitForRetrace, after the events and the pad tick: the safe point */
void soa_snapshot_poll(void) {
    static const char* list;
    static int init;
    const char* s;
    s_frame++;
    if (!init) {
        init = 1;
        list = getenv("SOA_SNAP_AT");
    }
    for (s = list; s && *s;) {
        char* end;
        unsigned long f = strtoul(s, &end, 10);
        if (end == s) break;
        if (f == s_frame) s_pending = 1;
        s = end;
        if (*s == ',') s++;
    }
    if (s_pending) {
        s_pending = 0;
        take_snapshot();
    }
}
