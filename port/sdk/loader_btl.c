/* Battle tables to host order (port/notes/port_loaders.md row 10).
 *
 * Reached through port/include/hooks/btl_load.h (identity on the GameCube): each hook sits right after the fioReadFile that produced the
 * buffer, so every buffer is converted exactly once, in place.
 *
 * Enemy record (include/game/battle/btl_unit.h
 * BtlEnemyRec), 0x20C bytes:
 *   0x00..0x19 bytes (name, kind, element), 0x1A..0x23 s16 x 5, 0x24 u32 maxHp,
 *   0x28 f32, 0x2C..0x20B s16 (resistances, stats, drop table, AI script) EXCEPT 0x58..0x5B = s8 status/elem/thr + pad.
 * .enp party table: `pairs` x {u32 id; u32 offset} (0x54 for an area, 0xC8 for the
 * event table), unused pairs 0xFFFFFFFF; then byte formation rows; the records live at
 * base + offset.  .ect: 8 blocks x 66 u16 (set, rate, 32 x {slot, weight}).
 *
 * /battle/first.lmt: s32[6][99] + s16[6][6][6] + bytes.
 *
 * The world-map (area 0x63) .enp/.ect are archives (soa_btl_wmap_enc_to_host).
 * The .tec tables are converted in gameview/sbai.c. */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define REC_SIZE 0x20C

static uint32_t rd32(const uint8_t* p) { uint32_t v; memcpy(&v, p, 4); return v; }
static void wr32(uint8_t* p, uint32_t v) { memcpy(p, &v, 4); }
static void sw16(uint8_t* p) { uint16_t v; memcpy(&v, p, 2); v = __builtin_bswap16(v); memcpy(p, &v, 2); }
static void sw32(uint8_t* p) { wr32(p, __builtin_bswap32(rd32(p))); }

static int s_log = -1;
static int logon(void) {
    if (s_log < 0) s_log = getenv("SOA_BTL_LOG") != NULL;
    return s_log;
}

static void enemy_rec(uint8_t* r) {
    uint32_t o;
    for (o = 0x1A; o < 0x24; o += 2) sw16(r + o);
    sw32(r + 0x24);
    sw32(r + 0x28);
    /* 0x58..0x5B is NOT s16 data: it is the status effect of the enemy's attacks, {s8 status, s8 resistance, s8 percent} + a pad
     * byte (btlRollAttackStatus).  Swapped as two halfwords, "inflicts nothing" would become status 0, and every hit of an
     * enemy would do damage twice. */
    for (o = 0x2C; o < REC_SIZE; o += 2) {
        if (o == 0x58 || o == 0x5A) continue;
        sw16(r + o);
    }
}


void* soa_btl_enemy_to_host(void* rec) {
    if (rec != NULL) {
        enemy_rec(rec);
        if (logon()) fprintf(stderr, "soa: btl enemy record %p '%.8s' to host\n", rec, (char*)rec);
    }
    return rec;
}

void* soa_btl_enp_to_host(void* enp, int pairs) {
    uint8_t* b = enp;
    uint32_t done[0x100];
    int nd = 0, i, j;
    if (b == NULL) return enp;
    for (i = 0; i < pairs; i++) {
        uint8_t* p = b + i * 8;
        uint32_t id = __builtin_bswap32(rd32(p)), off = __builtin_bswap32(rd32(p + 4));
        wr32(p, id);
        wr32(p + 4, off);
        if (id == 0xFFFFFFFFu || off == 0xFFFFFFFFu || off == 0 || off < (uint32_t)pairs * 8) continue;
        for (j = 0; j < nd && done[j] != off; j++) {
        }
        if (j < nd) continue;
        if (nd < 0x100) done[nd++] = off;
        enemy_rec(b + off);
        if (logon()) fprintf(stderr, "soa: btl enp %p: id %u record +0x%X '%.8s'\n", enp, id, off, (char*)(b + off));
    }
    if (logon()) fprintf(stderr, "soa: btl enp %p: %d pairs, %d records to host\n", enp, pairs, nd);
    /* SOA_BTL_ENEMIES=id,id,... rewrites the enemy slots of story group SOA_BTL_STORY's formation row in the event party
     * file (battle/epevent.evp, the one 0xC8-pair table; the row is 0x25 bytes at 0x640 + group * 0x25, enemy slot s at byte
     * 1 + 3 * s, s = 4..11, each {id, x, y}), so any enemy can be put in a test battle: the party slots and the {x, y} bytes of the first
     * enemy come from the template row.  Only used with SOA_BTL_STORY (encounter.c, which then also leaves the party row index at -1 so the
     * records load from battle/e?init*.dat by id). */
    if (pairs == 0xC8 && getenv("SOA_BTL_ENEMIES") != NULL && getenv("SOA_BTL_STORY") != NULL) {
        int group = atoi(getenv("SOA_BTL_STORY"));
        uint8_t* row = b + 0x640 + group * 0x25;
        const char* e = getenv("SOA_BTL_ENEMIES");
        uint8_t xy[2] = {row[1 + 3 * 4 + 1], row[1 + 3 * 4 + 2]};
        int slot = 4;
        if (xy[0] == 0xFF) { xy[0] = 4; xy[1] = 2; }
        for (int k = 4; k < 12; k++) memset(row + 1 + 3 * k, 0xFF, 3);
        while (*e != '\0' && slot < 12) {
            char* end;
            long id = strtol(e, &end, 0);
            if (end == e) break;
            row[1 + 3 * slot] = (uint8_t)id;
            row[1 + 3 * slot + 1] = xy[0];
            row[1 + 3 * slot + 2] = xy[1];
            slot++;
            e = (*end == ',') ? end + 1 : end;
        }
        fprintf(stderr, "soa: btl enemies patched into story group %d: %d slot(s)\n", group, slot - 4);
    }
    return enp;
}

void* soa_btl_ect_to_host(void* ect) {
    uint8_t* b = ect;
    int i;
    if (b == NULL || (b[0] == 'D' && b[1] == 'M')) return ect; /* "DM": no encounters (byte check) */
    for (i = 0; i < 8 * 66; i++) sw16(b + i * 2);
    return ect;
}

/* /battle/first.lmt (include/game/party/party_work.h PartyTables, 0xB70): s32 expThr[6][99],
 * s16 magicThr[6][6][6], then 60 byte pairs */
void* soa_btl_lmt_to_host(void* lmt) {
    uint8_t* b = lmt;
    int i;
    if (b == NULL) return lmt;
    for (i = 0; i < 6 * 99; i++) sw32(b + i * 4);
    for (i = 0; i < 6 * 6 * 6; i++) sw16(b + 0x948 + i * 2);
    return lmt;
}

/* .STD action lists (include/game/battle/model/btl_char.h BtlActionEnt, 0x18): s16 code, kind, taskId, motionId;
 * u32 flags; s16 sub, face; f32 speed, frameSpeed.  The 0x10 header's count is fixed by
 * BE_FIX32 at the read site. */
void soa_btl_std_to_host(void* ents, int n) {
    uint8_t* b = ents;
    int i;
    if (b == NULL || n <= 0 || n > 0x10000) return;
    for (i = 0; i < n; i++, b += 0x18) {
        sw16(b); sw16(b + 2); sw16(b + 4); sw16(b + 6);
        sw32(b + 8); sw16(b + 0xC); sw16(b + 0xE);
        sw32(b + 0x10); sw32(b + 0x14);
    }
}

/* Battle stage archives: s%03d.sml (the stage models) and s%03d.sst (the
 * stage command blocks), read by btlStageResLoad and walked by
 * btlStageLoad / btlStageCmdBlockLoad (btl_stage_model.c).  Header {u16 id, u16 -1,
 * u16 count, u16 -1}, then count x {u32 index, u32 offset, u32 size, u32 -1}.
 * .sml sub-files are MLD images (mldLoadFromMem converts those); every .sst sub-file
 * is a command block: u32 n, (n + 1) x 0x10 headers {s16 type, s16 sub, u32, u32,
 * u32 data}, then the payloads back to back (sizes by type, btlStageCmdBlockLoad),
 * then a byte trailer (sub-file 0: the 9x9 grid template, bytes).
 * Payload layouts, from their readers (btlStageRunCmds and the tasks it starts, src/game/battle/stage/) and a scan of
 * all .sst files (types 0,1,2,3,4,8,9,10,11 occur):
 *   0 (0x4C) stage object record: u32 x5 (runtime slots), s16 x4 (node at 0x16, kind
 *            at 0x18), u32/f32 0x1C..0x44, bytes 0x44..0x48 (mode), u32 0x48
 *   1 (0xD0) 2 x BtlLightDef 0x68: s8, u8, s16, u32, s16, s16, then u32/f32 to 0x68
 *   2 (0x44) s16 x2, then 0x40 bytes copied whole into a vertex-cache work (btlPieceWaveTask): f32 / slots,
 *            BYTES at +0x28..0x2F of the record (axis at +0x29), f32 again
 *   3 (0x08) s16 x4          4 (0x18) s16 x2, u32 x5
 *   6 (0x10) s16 x2, f32, s16 x2, u32   7 (0x14) s16 x2, f32 x4
 *   8 (0x14) s16 x10         9 (0x0C) s16 x6
 *  10 (0x18) s16 x2, u32, f32 x3, s16 x2
 *  11 (0x18) s16 x4, f32/u32 x4 */
static int stg_count_be(const uint8_t* h) {
    /* the count (u16 at +4) is < 0x100 on the disc, so big-endian has byte 4 == 0 */
    return h[4] == 0 && h[5] != 0;
}

static void sw16n(uint8_t* p, int n) { while (n-- > 0) { sw16(p); p += 2; } }
static void sw32n(uint8_t* p, int n) { while (n-- > 0) { sw32(p); p += 4; } }

static uint32_t stg_archive_hdr(uint8_t* b) {
    uint32_t n, i;
    sw16n(b, 4);
    n = (uint32_t)(b[4] | (b[5] << 8));
    for (i = 0; i < n; i++) sw32n(b + 8 + i * 16, 4);
    return n;
}

static int stg_payload(uint8_t* d, int type) {
    int k;
    switch (type) {
    case 0:
        sw32n(d, 5); sw16n(d + 0x14, 4); sw32n(d + 0x1C, 10); sw32(d + 0x48);
        return 0x4C;
    case 1:
        for (k = 0; k < 2; k++) {
            uint8_t* e = d + k * 0x68;
            sw16(e + 2); sw32(e + 4); sw16n(e + 8, 2);
            sw32n(e + 0xC, (0x68 - 0xC) / 4);
        }
        return 0xD0;
    case 2:
        /* the 0x40-byte block is a CnkWave (include/game/model/nj_chunk_edit.h), copied whole into the btlPieceWaveTask work:
         * f32 centre / freq / amp, runtime slots dist (+0x14) and base (+0x20), f32 window, then BYTES at +0x24..0x2B
         * (axis at +0x25: 0 = y, 1 = x, 2 = z), then f32.  The bytes must not be swapped, or the wave gets another axis. */
        sw16n(d, 2); sw32n(d + 4, 9); sw32n(d + 0x30, 5); return 0x44;
    case 3: sw16n(d, 4); return 0x8;
    case 4: sw16n(d, 2); sw32n(d + 4, 5); return 0x18;
    case 6: sw16n(d, 2); sw32(d + 4); sw16n(d + 8, 2); sw32(d + 0xC); return 0x10;
    case 7: sw16n(d, 2); sw32n(d + 4, 4); return 0x14;
    case 8: sw16n(d, 10); return 0x14;
    case 9: sw16n(d, 6); return 0xC;
    case 10: sw16n(d, 2); sw32n(d + 4, 4); sw16n(d + 0x14, 2); return 0x18;
    case 11: sw16n(d, 4); sw32n(d + 8, 4); return 0x18;
    }
    return 0;
}

static void stg_cmd_block(uint8_t* blk, uint32_t size, int idx) {
    uint32_t n, i, p;
    int len;
    int16_t type;
    sw32(blk);
    n = rd32(blk);
    if (n > 0x100 || 4 + (n + 1) * 0x10 > size) {
        fprintf(stderr, "soa: btl stage .sst sub %d: bad command count %u (size 0x%x)\n", idx, n, size);
        return;
    }
    p = 4 + (n + 1) * 0x10;
    for (i = 0; i <= n; i++) {
        uint8_t* h = blk + 4 + i * 0x10;
        sw16n(h, 2); sw32n(h + 4, 3);
        if (i == n) break;
        memcpy(&type, h, 2);
        if (p >= size) {
            fprintf(stderr, "soa: btl stage .sst sub %d: cmd %u (type %d) past the end\n", idx, i, type);
            return;
        }
        len = stg_payload(blk + p, type);
        if (len == 0) {
            fprintf(stderr, "soa: btl stage .sst sub %d: cmd %u unknown type %d -- rest left big-endian\n", idx, i, type);
            return;
        }
        p += len;
    }
    if (logon()) fprintf(stderr, "soa: btl stage .sst sub %d: %u commands, payloads end 0x%x of 0x%x\n", idx, n, p, size);
}

void soa_btl_stage_to_host(void* sml, void* sst) {
    uint32_t n, i;
    if (sml != NULL) {
        if (stg_count_be(sml)) {
            n = stg_archive_hdr(sml);
            if (logon()) fprintf(stderr, "soa: btl stage .sml %p: %u models to host\n", sml, n);
        } else {
            fprintf(stderr, "soa: btl stage .sml %p: header not big-endian? left alone\n", sml);
        }
    }
    if (sst != NULL) {
        uint8_t* b = sst;
        if (!stg_count_be(b)) {
            fprintf(stderr, "soa: btl stage .sst %p: header not big-endian? left alone\n", sst);
            return;
        }
        n = stg_archive_hdr(b);
        for (i = 0; i < n; i++) {
            uint8_t* r = b + 8 + i * 16;
            stg_cmd_block(b + rd32(r + 4), rd32(r + 8), (int)i);
        }
        if (logon()) fprintf(stderr, "soa: btl stage .sst %p: %u command blocks to host\n", sst, n);
    }
}

/* Battle command record archives: /bchara/damage.std, common.std (ARAM
   entries 5/6, btlRecReloadArchives) and the per-character "<name>0.STD" archives
   (btlLoadRecordArchive / btlLoadRecordFile / btlRecListUnpack).  Optional 0x10 header
   {u16 count, u16, u32, u32, u32 size}, then BtlRec {s16 id, s16 kind, u32, u32 size,
   u32 offset} x n terminated by id < 0, then the payloads at table + offset.  The
   tables stay GC-shaped on the PC (include/game/battle/model/btl_res_record.h); every payload is swapped
   by its command's field widths (btlcmd_layout.inc, GENERATED by
   port/tools/cmdlayout.py from the readers).  Idempotent: a table whose first record's
   kind already reads 3/5 natively is left alone, so hooking a buffer twice is safe. */
typedef struct { short kind, id, size; const char* code; } CmdLayout;
static const CmdLayout s_cmd[] = {
#include "btlcmd_layout.inc"
};

static const CmdLayout* cmd_layout(int kind, int id) {
    unsigned i;
    for (i = 0; i < sizeof(s_cmd) / sizeof(s_cmd[0]); i++)
        if (s_cmd[i].kind == kind && s_cmd[i].id == id) return &s_cmd[i];
    return NULL;
}

static void cmd_payload(uint8_t* d, uint32_t size, int kind, int id) {
    const CmdLayout* l = cmd_layout(kind, id);
    uint32_t h, n = size / 2;
    if (l == NULL) {
        static int warned;
        if (warned++ < 16) fprintf(stderr, "soa: btl recs: no layout for command %d:%d (0x%x bytes) -- swapped as words\n", kind, id, size);
        sw32n(d, (int)(size / 4));
        return;
    }
    for (h = 0; h < n && l->code[h]; h++) {
        switch (l->code[h]) {
        case 'W': if (h + 1 < n) sw32(d + h * 2); h++; break;
        case 'H': sw16(d + h * 2); break;
        default: break; /* 'B': bytes */
        }
    }
}

void* soa_btl_recs_to_host(void* buf, int has_hdr) {
    uint8_t* b = buf;
    uint8_t* t;
    uint32_t n = 0;
    if (b == NULL) return buf;
    t = b + (has_hdr ? 0x10 : 0);
    /* kind (+2) of the first record: BE 00 03 / 00 05; already host: 03 00 / 05 00 */
    if (t[0] != 0xFF || t[1] != 0xFF) {
        if ((t[2] == 3 || t[2] == 5) && t[3] == 0) return buf;
        if (!(t[2] == 0 && (t[3] == 3 || t[3] == 5))) {
            fprintf(stderr, "soa: btl recs %p: not a command archive (first kind %02x%02x) -- left alone\n", buf, t[2], t[3]);
            return buf;
        }
    }
    if (has_hdr) { sw16(b); sw16(b + 2); sw32n(b + 4, 3); }
    {
        /* SOA_BTL_LOG: which commands this archive carries */
        uint8_t seen[2][0x100];
        memset(seen, 0, sizeof seen);
        for (;;) {
            uint8_t* r = t + n * 0x10;
            int16_t id, kind;
            sw16(r); sw16(r + 2); sw32n(r + 4, 3);
            memcpy(&id, r, 2);
            if (id < 0) break;
            memcpy(&kind, r + 2, 2);
            if ((kind == 3 || kind == 5) && id < 0x100) seen[kind == 5][id] = 1;
            cmd_payload(t + rd32(r + 0xC), rd32(r + 8), kind, id);
            n++;
        }
        if (logon()) {
            int k, i;
            fprintf(stderr, "soa: btl recs %p ops:", buf);
            for (k = 0; k < 2; k++)
                for (i = 0; i < 0x100; i++)
                    if (seen[k][i]) fprintf(stderr, " %d:%X", k ? 5 : 3, i);
            fprintf(stderr, "\n");
        }
    }
    if (logon()) fprintf(stderr, "soa: btl recs %p: %u commands to host\n", buf, n);
    return buf;
}

/* Battle model packs (.mlk): the archive header of the stage archives
   {u16 id, u16 -1, u16 count, u16 -1} + count x {u32 key, u32 offset, u32 size, u32 kind},
   then MLD images (mldLoadFromMem converts those when they are registered).  Read by
   btlFileListLoadTask (btl_res.c) and btlLoadQueueJouchuMlk (jouchu.mlk via
   ARAM); the directory entries are relocated in place (offset += pack) and read as
   BtlResReq.  Idempotent: the first entry's offset is 8 + count * 16 in one byte order
   only. */
void* soa_btl_mlk_to_host(void* pack) {
    uint8_t* b = pack;
    uint32_t cbe, che, obe, ohe;
    if (b == NULL) return pack;
    cbe = (uint32_t)((b[4] << 8) | b[5]);
    che = (uint32_t)(b[4] | (b[5] << 8));
    obe = __builtin_bswap32(rd32(b + 0xC));
    ohe = rd32(b + 0xC);
    if (che && ohe == 8 + che * 16) return pack; /* already host */
    if (!(cbe && obe == 8 + cbe * 16)) {
        fprintf(stderr, "soa: btl mlk %p: not a model pack (count %u, first offset 0x%x) -- left alone\n", pack, cbe, obe);
        return pack;
    }
    stg_archive_hdr(b);
    if (logon()) fprintf(stderr, "soa: btl mlk %p: %u models to host\n", pack, cbe);
    return pack;
}

/* A battle load-queue buffer that is either a model pack or a command archive
   (btl_res.c: the queue btlLoadQFind serves; names come from both kinds). */
void* soa_btl_pack_to_host(void* p) {
    uint8_t* b = p;
    uint32_t cbe, obe;
    if (b == NULL) return p;
    cbe = (uint32_t)((b[4] << 8) | b[5]);
    obe = __builtin_bswap32(rd32(b + 0xC));
    if ((cbe && obe == 8 + cbe * 16) || (b[4] | (b[5] << 8)) * 16 + 8 == rd32(b + 0xC))
        return soa_btl_mlk_to_host(p);
    return soa_btl_recs_to_host(p, 1);
}

/* The world map's encounter archives: a099a.ect (135 entries, each an .ect) and
   a099a_ep.enp (13 entries, each an .enp with 0x54 pairs).  Header {u16 id, u16 -1, u16 count,
   u16 -1} (big-endian, count < 0x100 so the low byte of the BE u16 is the count when the high
   byte is 0), entries of 0x20 at +8: {char name[0x14]; u32 offset; u32 size; u32 -1}.  The
   directory is left big-endian: fldEncountSelect reads it with BE32 (dir[-1], dir2[7]).  Only
   the payloads are converted, each once (offsets deduped), by the same routines the per-area
   tables use.  An .ect payload is 0x420 bytes (a "DM" dummy is left alone by the routine). */
static void wmap_arc(void* arc, int is_enp) {
    uint8_t* b = arc;
    uint32_t done[0x100];
    int nd = 0, i, j, n;
    if (b == NULL) return;
    n = (b[4] << 8) | b[5];
    if (n > 0x100) {
        fprintf(stderr, "soa: btl wmap archive %p: count %d? left alone\n", arc, n);
        return;
    }
    for (i = 0; i < n; i++) {
        uint8_t* e = b + 8 + i * 0x20;
        uint32_t off = __builtin_bswap32(rd32(e + 0x14)), size = __builtin_bswap32(rd32(e + 0x18));
        for (j = 0; j < nd && done[j] != off; j++) {
        }
        if (j < nd) continue;
        done[nd++] = off;
        if (is_enp) {
            if (size >= 0x2A0) soa_btl_enp_to_host(b + off, 0x54);
        } else {
            if (size >= 0x420) soa_btl_ect_to_host(b + off);
        }
    }
    if (logon()) fprintf(stderr, "soa: btl wmap %s archive %p: %d payloads to host\n", is_enp ? "enp" : "ect", arc, nd);
}

void soa_btl_wmap_enc_to_host(void* ect, void* enp) {
    wmap_arc(ect, 0);
    wmap_arc(enp, 1);
}
